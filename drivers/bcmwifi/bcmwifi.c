/** @file
  bcmwifi — Pilote miniport NDIS 6.30 pur (NdisMedium802_3) pour Broadcom
  BCM4354 FullMAC (ACPI\EXYN5009, SM-T700 / Galaxy Tab S 8.4, Windows RT 8.1).

  Architecture J4 / J4b :
    - Miniport NDIS 6.30 Class=Net (INF sans WDF) expose comme adaptateur
      Ethernet 802.3 (NdisMedium802_3, IF_TYPE_ETHERNET_CSMACD, MTU 1500) ;
      la puce BCM4354 FullMAC gere le pontage 802.11 <-> 802.3, l'hote gere le
      supplicant WPA2-PSK (PBKDF2-HMAC-SHA1 + 4-way handshake EAPOL 0x888E).
    - Thread I/O dedie (BcmIoThread) a PASSIVE_LEVEL :
        1. Lit Ssid, Psk et (optionnel) MacAddress dans
           HKLM\SYSTEM\CurrentControlSet\Services\bcmwifi\Parameters
           (ne journalise JAMAIS la cle Psk) ;
        2. Associe en WPA2-PSK (sup_wpa=0, wsec=AES, wpa_auth=WPA2_PSK,
           WLC_SET_SSID puis 4-way handshake hote + WLC_SET_KEY) ou en clair si Psk absent ;
        3. Indique MEDIA_CONNECT / MEDIA_DISCONNECT via NdisMIndicateStatusEx ;
        4. Emet les paquets TX sur SDPCM canal 2 (en-tete BCDC 4 octets) et
           draine les trames RX F2 vers NdisMIndicateReceiveNetBufferLists.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <ntddk.h>
/* WDK 10.0.19041 ndis.h:428 utilise 0x ## major (non expanse avant ## sous Clang)
   et splat ntddndis.h duplique _NDIS_UDP_RSC_OFFLOAD_NET_BUFFER_LIST_INFO si
   NDIS_WRAPPER est defini avant ntddndis.h. */
#define NDIS_MINIPORT_DRIVER                 1
#define NDIS630_MINIPORT                     1
#define NDIS_MINIPORT_MAJOR_VERSION          6
#define NDIS_MINIPORT_MINOR_VERSION          30
#define NDIS_MINIPORT_MINIMUM_MAJOR_VERSION  6
#define NDIS_MINIPORT_MINIMUM_MINOR_VERSION  30
#define NDIS_LEGACY_MINIPORT                 0
#define NDIS_LEGACY_PROTOCOL                 0
#define NDIS_LEGACY_DRIVER                   0
#include <ntddndis.h>
#define NDIS_WRAPPER                         1
#define EXPORT
#include <ndis.h>
#undef NDIS_WRAPPER
#include <ntstrsafe.h>
#include "bcmwifi_hw.h"
#include "bcmwifi_dot11.h"

#define BCM_NDIS_TAG                'NMcB'
#define BCM_MAX_MTU                 1500u
#define BCM_ETH_HDR_LEN             14u
#define BCM_MAX_FRAME_SIZE          (BCM_ETH_HDR_LEN + BCM_MAX_MTU)
#define BCM_RX_FRAME_ALLOC          2400u
#define BCM_MAX_MCAST_LIST          32u
#define BCM_MAX_OUTSTANDING_RX      128
#define BCM_LINK_DEFAULT_SPEED      54000000ULL
#define BCM_LINK_MAX_SPEED          433000000ULL

#define BCM_PARAMS_KEY_PATH \
  L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\bcmwifi\\Parameters"

typedef struct _BCM_RX_CTX {
  PMDL                       Mdl;
  PUCHAR                     Buffer;
  DOT11_EXTSTA_RECV_CONTEXT  Dot11RecvCtx;
} BCM_RX_CTX, *PBCM_RX_CTX;

typedef struct _BCM_ADAPTER {
  NDIS_HANDLE       AdapterHandle;
  PBCM_HW_CTX       Hw;

  UCHAR             PermanentMac[6];
  UCHAR             CurrentMac[6];
  UCHAR             Bssid[6];

  BOOLEAN           LinkUp;
  ULONG64           LinkSpeed;
  BOOLEAN           Paused;
  BOOLEAN           Stopping;

  ULONG             PacketFilter;
  UCHAR             MulticastList[BCM_MAX_MCAST_LIST][6];
  ULONG             MulticastCount;

  NDIS_HANDLE       RxNblPool;
  volatile LONG     OutstandingRx;
  KEVENT            RxZeroEvent;

  NDIS_SPIN_LOCK    TxLock;
  PNET_BUFFER_LIST  TxHead;
  PNET_BUFFER_LIST  TxTail;
  KEVENT            IoWakeEvent;
  KEVENT            StopEvent;
  PKTHREAD          IoThreadObj;

  NDIS_STATISTICS_INFO  Stats;
  UCHAR             TxLinearBuf[BCM_RX_FRAME_ALLOC];
  UCHAR             TxEthScratch[BCM_RX_FRAME_ALLOC];

  CHAR              ConfiguredSsid[33];
  ULONG             ConfiguredSsidLen;
  CHAR              ConfiguredPsk[65];
  ULONG             ConfiguredPskLen;
  BOOLEAN           ConnectIssued;
  BOOLEAN           TkipFallbackTried;
  ULONGLONG         LastAssocTryMs;
  ULONGLONG         LastRegCheckMs;

  BOOLEAN           NativeWifi;
  BCM_DOT11_STATE   Dot11;
} BCM_ADAPTER, *PBCM_ADAPTER;

static NDIS_HANDLE gMiniportDriverHandle = NULL;

static NDIS_OID gSupportedOids[] = {
  OID_GEN_SUPPORTED_LIST,
  OID_GEN_HARDWARE_STATUS,
  OID_GEN_MEDIA_SUPPORTED,
  OID_GEN_MEDIA_IN_USE,
  OID_GEN_MAXIMUM_LOOKAHEAD,
  OID_GEN_MAXIMUM_FRAME_SIZE,
  OID_GEN_LINK_SPEED,
  OID_GEN_TRANSMIT_BUFFER_SPACE,
  OID_GEN_RECEIVE_BUFFER_SPACE,
  OID_GEN_TRANSMIT_BLOCK_SIZE,
  OID_GEN_RECEIVE_BLOCK_SIZE,
  OID_GEN_VENDOR_ID,
  OID_GEN_VENDOR_DESCRIPTION,
  OID_GEN_VENDOR_DRIVER_VERSION,
  OID_GEN_CURRENT_PACKET_FILTER,
  OID_GEN_CURRENT_LOOKAHEAD,
  OID_GEN_DRIVER_VERSION,
  OID_GEN_MAXIMUM_TOTAL_SIZE,
  OID_GEN_MAC_OPTIONS,
  OID_GEN_MEDIA_CONNECT_STATUS,
  OID_GEN_MAXIMUM_SEND_PACKETS,
  OID_GEN_LINK_STATE,
  OID_GEN_STATISTICS,
  OID_GEN_INTERRUPT_MODERATION,
  OID_GEN_XMIT_OK,
  OID_GEN_RCV_OK,
  OID_GEN_XMIT_ERROR,
  OID_GEN_RCV_ERROR,
  OID_GEN_RCV_NO_BUFFER,
  OID_802_3_PERMANENT_ADDRESS,
  OID_802_3_CURRENT_ADDRESS,
  OID_802_3_MULTICAST_LIST,
  OID_802_3_MAXIMUM_LIST_SIZE,
  OID_802_3_RCV_ERROR_ALIGNMENT,
  OID_802_3_XMIT_ONE_COLLISION,
  OID_802_3_XMIT_MORE_COLLISIONS,
  OID_PNP_CAPABILITIES,
  OID_PNP_QUERY_POWER,
  OID_PNP_SET_POWER
};

DRIVER_INITIALIZE                       DriverEntry;
MINIPORT_SET_OPTIONS                    BcmMiniportSetOptions;
MINIPORT_INITIALIZE                     BcmMiniportInitializeEx;
MINIPORT_HALT                           BcmMiniportHaltEx;
MINIPORT_UNLOAD                         BcmMiniportUnload;
MINIPORT_PAUSE                          BcmMiniportPause;
MINIPORT_RESTART                        BcmMiniportRestart;
MINIPORT_OID_REQUEST                    BcmMiniportOidRequest;
MINIPORT_CANCEL_OID_REQUEST             BcmMiniportCancelOidRequest;
MINIPORT_SEND_NET_BUFFER_LISTS          BcmMiniportSendNetBufferLists;
MINIPORT_RETURN_NET_BUFFER_LISTS        BcmMiniportReturnNetBufferLists;
MINIPORT_CANCEL_SEND                    BcmMiniportCancelSend;
MINIPORT_CHECK_FOR_HANG                 BcmMiniportCheckForHangEx;
MINIPORT_RESET                          BcmMiniportResetEx;
MINIPORT_DEVICE_PNP_EVENT_NOTIFY        BcmMiniportPnPEventNotify;
MINIPORT_SHUTDOWN                       BcmMiniportShutdownEx;
KSTART_ROUTINE                          BcmIoThread;

static ULONGLONG
NowMs (VOID)
{
  return KeQueryInterruptTime () / 10000ULL;
}

static __inline BOOLEAN
IsBroadcastMac (const UCHAR *Mac)
{
  return (Mac[0] == 0xFFu) && (Mac[1] == 0xFFu) && (Mac[2] == 0xFFu) &&
         (Mac[3] == 0xFFu) && (Mac[4] == 0xFFu) && (Mac[5] == 0xFFu);
}

static __inline BOOLEAN
IsMulticastMac (const UCHAR *Mac)
{
  return (Mac[0] & 0x01u) != 0u;
}

static UCHAR
SnapDot11DataRate (ULONG LinkSpeedBps, BOOLEAN Is5G)
{
  static const UCHAR ErpRates[]  = { 2u, 4u, 11u, 12u, 18u, 22u, 24u, 36u, 48u, 72u, 96u, 108u };
  static const UCHAR OfdmRates[] = { 12u, 18u, 24u, 36u, 48u, 72u, 96u, 108u };
  const UCHAR *Table = Is5G ? OfdmRates : ErpRates;
  ULONG        Count = Is5G ? RTL_NUMBER_OF (OfdmRates) : RTL_NUMBER_OF (ErpRates);
  ULONG        Target = LinkSpeedBps / 500000u;
  UCHAR        Best = 108u;
  ULONG        BestDiff = 0xFFFFFFFFu;

  if (Target == 0u) {
    return 108u;
  }
  for (ULONG i = 0u; i < Count; i++) {
    ULONG R = Table[i];
    ULONG Diff = (Target >= R) ? (Target - R) : (R - Target);
    if (Diff < BestDiff) {
      BestDiff = Diff;
      Best = (UCHAR)R;
    }
  }
  return Best;
}

static BOOLEAN
IsWpaFamilyAuth (DOT11_AUTH_ALGORITHM Auth)
{
  return (Auth == DOT11_AUTH_ALGO_RSNA_PSK) ||
         (Auth == DOT11_AUTH_ALGO_RSNA) ||
         (Auth == DOT11_AUTH_ALGO_WPA_PSK) ||
         (Auth == DOT11_AUTH_ALGO_WPA);
}

//
// ---------------------------------------------------------------------------
// Lecture registre HKLM\...\Services\bcmwifi\Parameters (Ssid & Psk)
// Ne journalise JAMAIS le contenu de Psk.
// ---------------------------------------------------------------------------
//

static BOOLEAN
ReadRegStringUtf8 (
  HANDLE  Key,
  PCWSTR  ValueName,
  CHAR    *OutBuf,
  ULONG   OutCap,
  PULONG  OutLen
  )
{
  UNICODE_STRING                 ValName;
  UCHAR                          Raw[256];
  PKEY_VALUE_PARTIAL_INFORMATION Info = (PKEY_VALUE_PARTIAL_INFORMATION)Raw;
  ULONG                          ResultLen = 0;
  NTSTATUS                       Status;
  ULONG                          Utf8Len = 0;
  NTSTATUS                       ConvSt;

  *OutLen = 0;
  if ((OutBuf == NULL) || (OutCap == 0u)) {
    return FALSE;
  }
  RtlZeroMemory (OutBuf, OutCap);
  RtlInitUnicodeString (&ValName, ValueName);
  Status = ZwQueryValueKey (Key, &ValName, KeyValuePartialInformation, Raw, sizeof (Raw), &ResultLen);
  if (!NT_SUCCESS (Status) || ((Info->Type != REG_SZ) && (Info->Type != REG_EXPAND_SZ)) || (Info->DataLength < 2u)) {
    return FALSE;
  }

  ConvSt = RtlUnicodeToUTF8N (OutBuf, OutCap - 1u, &Utf8Len, (PCWCH)Info->Data, Info->DataLength);
  RtlSecureZeroMemory (Raw, sizeof (Raw));
  if (!NT_SUCCESS (ConvSt) && (ConvSt != STATUS_SOME_NOT_MAPPED)) {
    RtlZeroMemory (OutBuf, OutCap);
    return FALSE;
  }

  while ((Utf8Len > 0u) && (OutBuf[Utf8Len - 1u] == '\0')) {
    Utf8Len--;
  }
  OutBuf[Utf8Len] = '\0';
  *OutLen = Utf8Len;
  return (Utf8Len > 0u);
}

static VOID
LoadWifiCredentials (PBCM_ADAPTER Adapter)
{
  UNICODE_STRING    KeyPath;
  OBJECT_ATTRIBUTES Oa;
  HANDLE            Key = NULL;
  NTSTATUS          Status;
  CHAR              Ssid[33];
  CHAR              Psk[65];
  ULONG             SsidLen = 0;
  ULONG             PskLen = 0;

  RtlZeroMemory (Ssid, sizeof (Ssid));
  RtlZeroMemory (Psk, sizeof (Psk));

  RtlInitUnicodeString (&KeyPath, BCM_PARAMS_KEY_PATH);
  InitializeObjectAttributes (&Oa, &KeyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  Status = ZwOpenKey (&Key, KEY_READ, &Oa);
  if (!NT_SUCCESS (Status)) {
    return;
  }

  (void)ReadRegStringUtf8 (Key, L"Ssid", Ssid, sizeof (Ssid), &SsidLen);
  (void)ReadRegStringUtf8 (Key, L"Psk",  Psk,  sizeof (Psk),  &PskLen);
  ZwClose (Key);

  if (SsidLen > 0u) {
    BOOLEAN Changed = (SsidLen != Adapter->ConfiguredSsidLen) ||
                      (PskLen  != Adapter->ConfiguredPskLen) ||
                      (RtlCompareMemory (Ssid, Adapter->ConfiguredSsid, SsidLen) != SsidLen) ||
                      (RtlCompareMemory (Psk,  Adapter->ConfiguredPsk,  PskLen)  != PskLen);

    RtlZeroMemory (Adapter->ConfiguredSsid, sizeof (Adapter->ConfiguredSsid));
    RtlCopyMemory (Adapter->ConfiguredSsid, Ssid, SsidLen);
    Adapter->ConfiguredSsidLen = SsidLen;

    RtlSecureZeroMemory (Adapter->ConfiguredPsk, sizeof (Adapter->ConfiguredPsk));
    if (PskLen > 0u) {
      RtlCopyMemory (Adapter->ConfiguredPsk, Psk, PskLen);
    }
    Adapter->ConfiguredPskLen = PskLen;

    if (Changed) {
      Adapter->ConnectIssued     = FALSE;
      Adapter->TkipFallbackTried = FALSE;
      BcmOsLogPrint ("bcmwifi: config Parameters chargee ssid=\"%s\" psk_len=%lu",
                     Adapter->ConfiguredSsid, Adapter->ConfiguredPskLen);
    }
  }

  RtlSecureZeroMemory (Psk, sizeof (Psk));
}

static int
HexDigitVal (CHAR Ch)
{
  if ((Ch >= '0') && (Ch <= '9')) { return Ch - '0'; }
  if ((Ch >= 'a') && (Ch <= 'f')) { return 10 + (Ch - 'a'); }
  if ((Ch >= 'A') && (Ch <= 'F')) { return 10 + (Ch - 'A'); }
  return -1;
}

static BOOLEAN
ParseMacAddressString (const CHAR *Str, UCHAR OutMac[6])
{
  ULONG Pos = 0u;
  BOOLEAN AnyNonZero = FALSE;

  if (Str == NULL) {
    return FALSE;
  }

  for (ULONG Oct = 0u; Oct < 6u; Oct++) {
    int Hi, Lo;
    if ((Oct > 0u) && ((Str[Pos] == ':') || (Str[Pos] == '-'))) {
      Pos++;
    }
    Hi = HexDigitVal (Str[Pos]);
    Lo = (Hi >= 0) ? HexDigitVal (Str[Pos + 1u]) : -1;
    if ((Hi < 0) || (Lo < 0)) {
      return FALSE;
    }
    OutMac[Oct] = (UCHAR)((Hi << 4) | Lo);
    if (OutMac[Oct] != 0u) {
      AnyNonZero = TRUE;
    }
    Pos += 2u;
  }

  while ((Str[Pos] == ' ') || (Str[Pos] == '\t')) {
    Pos++;
  }
  if ((Str[Pos] != '\0') || !AnyNonZero || ((OutMac[0] & 0x01u) != 0u)) {
    return FALSE;
  }
  return TRUE;
}

static BOOLEAN
LoadOverrideMac (UCHAR OutMac[6])
{
  UNICODE_STRING    KeyPath;
  OBJECT_ATTRIBUTES Oa;
  HANDLE            Key = NULL;
  NTSTATUS          Status;
  CHAR              MacStr[32];
  ULONG             MacLen = 0u;
  BOOLEAN           Ok = FALSE;

  RtlZeroMemory (MacStr, sizeof (MacStr));
  RtlInitUnicodeString (&KeyPath, BCM_PARAMS_KEY_PATH);
  InitializeObjectAttributes (&Oa, &KeyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  Status = ZwOpenKey (&Key, KEY_READ, &Oa);
  if (!NT_SUCCESS (Status)) {
    return FALSE;
  }

  if (ReadRegStringUtf8 (Key, L"MacAddress", MacStr, sizeof (MacStr), &MacLen)) {
    Ok = ParseMacAddressString (MacStr, OutMac);
    if (!Ok) {
      BcmOsLogPrint ("bcmwifi: MacAddress invalide ignoree (%s)", MacStr);
    }
  }
  ZwClose (Key);
  return Ok;
}

static BOOLEAN
LoadNativeWifiFlag (VOID)
{
  UNICODE_STRING                 KeyPath, ValName;
  OBJECT_ATTRIBUTES              Oa;
  HANDLE                         Key = NULL;
  UCHAR                          Raw[32];
  PKEY_VALUE_PARTIAL_INFORMATION Info = (PKEY_VALUE_PARTIAL_INFORMATION)Raw;
  ULONG                          ResultLen = 0u;
  BOOLEAN                        Enabled = FALSE;

  RtlInitUnicodeString (&KeyPath, BCM_PARAMS_KEY_PATH);
  InitializeObjectAttributes (&Oa, &KeyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (!NT_SUCCESS (ZwOpenKey (&Key, KEY_READ, &Oa))) {
    return FALSE;
  }

  RtlInitUnicodeString (&ValName, L"NativeWifi");
  if (NT_SUCCESS (ZwQueryValueKey (Key, &ValName, KeyValuePartialInformation, Raw, sizeof (Raw), &ResultLen)) &&
      (Info->Type == REG_DWORD) && (Info->DataLength == sizeof (ULONG))) {
    ULONG Val = *(const ULONG *)Info->Data;
    Enabled = (Val != 0u);
  }
  ZwClose (Key);
  return Enabled;
}

//
// ---------------------------------------------------------------------------
// Callbacks RX & Lien depuis bcmwifi_hw.c (executes dans BcmIoThread)
// ---------------------------------------------------------------------------
//

static BOOLEAN
ShouldAcceptRxFrame (PBCM_ADAPTER Adapter, const UCHAR *DstMac)
{
  ULONG Filter = Adapter->PacketFilter;

  if (Filter == 0u) {
    return FALSE;
  }
  if ((Filter & NDIS_PACKET_TYPE_PROMISCUOUS) != 0u) {
    return TRUE;
  }
  if (IsBroadcastMac (DstMac)) {
    return (Filter & NDIS_PACKET_TYPE_BROADCAST) != 0u;
  }
  if (IsMulticastMac (DstMac)) {
    if ((Filter & NDIS_PACKET_TYPE_ALL_MULTICAST) != 0u) {
      return TRUE;
    }
    if ((Filter & NDIS_PACKET_TYPE_MULTICAST) != 0u) {
      for (ULONG Idx = 0; Idx < Adapter->MulticastCount; Idx++) {
        if (RtlCompareMemory (Adapter->MulticastList[Idx], DstMac, 6u) == 6u) {
          return TRUE;
        }
      }
    }
    return FALSE;
  }
  if ((Filter & NDIS_PACKET_TYPE_DIRECTED) != 0u) {
    return (RtlCompareMemory (Adapter->CurrentMac, DstMac, 6u) == 6u);
  }
  return FALSE;
}

static BOOLEAN
ShouldAcceptNativeRx (PBCM_ADAPTER Adapter, const UCHAR *DstMac, BOOLEAN IsEapol)
{
  ULONG F = Adapter->Dot11.Dot11PacketFilter;

  if (IsEapol) {
    return TRUE;
  }
  if (F == 0u) {
    return FALSE;
  }
  if ((F & (DOT11_PACKET_TYPE_PROMISCUOUS_DATA | NDIS_PACKET_TYPE_PROMISCUOUS)) != 0u) {
    return TRUE;
  }
  if (IsBroadcastMac (DstMac)) {
    return (F & (DOT11_PACKET_TYPE_BROADCAST_DATA | NDIS_PACKET_TYPE_BROADCAST)) != 0u;
  }
  if (IsMulticastMac (DstMac)) {
    if ((F & (DOT11_PACKET_TYPE_ALL_MULTICAST_DATA | NDIS_PACKET_TYPE_ALL_MULTICAST)) != 0u) {
      return TRUE;
    }
    if ((F & (DOT11_PACKET_TYPE_MULTICAST_DATA | NDIS_PACKET_TYPE_MULTICAST)) != 0u) {
      for (ULONG Idx = 0u; Idx < Adapter->MulticastCount; Idx++) {
        if (RtlCompareMemory (Adapter->MulticastList[Idx], DstMac, 6u) == 6u) {
          return TRUE;
        }
      }
    }
    return FALSE;
  }
  if ((F & (DOT11_PACKET_TYPE_DIRECTED_DATA | NDIS_PACKET_TYPE_DIRECTED)) != 0u) {
    return (RtlCompareMemory (Adapter->CurrentMac, DstMac, 6u) == 6u);
  }
  return FALSE;
}

static VOID
BcmOnRxEthFrame (PVOID MiniportCtx, const UCHAR *EthFrame, ULONG EthLen)
{
  PBCM_ADAPTER      Adapter = (PBCM_ADAPTER)MiniportCtx;
  PUCHAR            Buf;
  PMDL              Mdl;
  PNET_BUFFER_LIST  Nbl;
  PBCM_RX_CTX       RxCtx;
  LONG              Pending;
  ULONG             AllocLen;
  BOOLEAN           IsEapol;

  if (Adapter == NULL) {
    return;
  }
  if ((EthLen < BCM_ETH_HDR_LEN) || (EthLen > BCM_MAX_FRAME_SIZE)) {
    Adapter->Stats.ifInErrors++;
    return;
  }

  IsEapol = (EthFrame[12] == 0x88u) && (EthFrame[13] == 0x8Eu);

  Pending = InterlockedIncrement (&Adapter->OutstandingRx);
  KeClearEvent (&Adapter->RxZeroEvent);

  if (Adapter->NativeWifi) {
    if (IsEapol && Adapter->Dot11.Connecting && !Adapter->Dot11.Associated &&
        !Adapter->Paused && !Adapter->Stopping) {
      if ((Adapter->Dot11.PendingEapolCount < BCM_DOT11_MAX_PENDING_EAPOL) &&
          (EthLen <= BCM_DOT11_MAX_EAPOL_BYTES)) {
        ULONG Slot = Adapter->Dot11.PendingEapolCount++;
        RtlCopyMemory (Adapter->Dot11.PendingEapolRx[Slot], EthFrame, EthLen);
        Adapter->Dot11.PendingEapolLen[Slot] = EthLen;
        BcmOsLogPrint ("bcmwifi: NATIVE EAPOL RX QUEUED #%lu len=%lu",
                       Adapter->Dot11.PendingEapolCount, EthLen);
      } else {
        BcmOsLogPrint ("bcmwifi: NATIVE EAPOL RX QUEUE DROP cnt=%lu len=%lu",
                       Adapter->Dot11.PendingEapolCount, EthLen);
      }
      if (InterlockedDecrement (&Adapter->OutstandingRx) == 0) {
        KeSetEvent (&Adapter->RxZeroEvent, 0, FALSE);
      }
      return;
    }

    if (Adapter->Paused || Adapter->Stopping || !Adapter->Dot11.Associated ||
        (Pending > BCM_MAX_OUTSTANDING_RX) || ((EthLen + 18u) > BCM_RX_FRAME_ALLOC) ||
        !ShouldAcceptNativeRx (Adapter, EthFrame, IsEapol)) {
      if (IsEapol) {
        BcmOsLogPrint ("bcmwifi: NATIVE EAPOL RX DROP paused=%u stop=%u assoc=%u conn=%u pend=%ld flt=0x%lx len=%lu",
                       Adapter->Paused ? 1u : 0u,
                       Adapter->Stopping ? 1u : 0u,
                       Adapter->Dot11.Associated ? 1u : 0u,
                       Adapter->Dot11.Connecting ? 1u : 0u,
                       Pending,
                       Adapter->Dot11.Dot11PacketFilter,
                       EthLen);
      }
      if (Pending > BCM_MAX_OUTSTANDING_RX) {
        Adapter->Stats.ifInDiscards++;
      }
      if (InterlockedDecrement (&Adapter->OutstandingRx) == 0) {
        KeSetEvent (&Adapter->RxZeroEvent, 0, FALSE);
      }
      return;
    }
    AllocLen = EthLen + 18u; // 24B 802.11 MAC hdr + 8B SNAP + payload (vs 14B 802.3 hdr)
  } else {
    if (Adapter->Paused || Adapter->Stopping || !Adapter->LinkUp ||
        (Pending > BCM_MAX_OUTSTANDING_RX) || !ShouldAcceptRxFrame (Adapter, EthFrame)) {
      if (Pending > BCM_MAX_OUTSTANDING_RX) {
        Adapter->Stats.ifInDiscards++;
      }
      if (InterlockedDecrement (&Adapter->OutstandingRx) == 0) {
        KeSetEvent (&Adapter->RxZeroEvent, 0, FALSE);
      }
      return;
    }
    AllocLen = EthLen;
  }

  Buf = (PUCHAR)NdisAllocateMemoryWithTagPriority (Adapter->AdapterHandle, AllocLen, BCM_NDIS_TAG, NormalPoolPriority);
  if (Buf == NULL) {
    if (Adapter->NativeWifi && IsEapol) {
      BcmOsLogPrint ("bcmwifi: NATIVE EAPOL RX ALLOC FAIL step=1 len=%lu", AllocLen);
    }
    Adapter->Stats.ifInDiscards++;
    if (InterlockedDecrement (&Adapter->OutstandingRx) == 0) {
      KeSetEvent (&Adapter->RxZeroEvent, 0, FALSE);
    }
    return;
  }

  if (Adapter->NativeWifi) {
    USHORT SeqCtrl = (USHORT)((Adapter->Dot11.RxSeqNum++ & 0x0FFFu) << 4);
    // Trame Data 802.11 FromDS=1, ToDS=0, Protected=0 (dechiffree par BCM4354)
    Buf[0] = 0x08u;
    Buf[1] = 0x02u;
    Buf[2] = 0x00u;
    Buf[3] = 0x00u;
    RtlCopyMemory (Buf + 4u,  EthFrame + 0u, 6u);                  // Addr1 = DA
    RtlCopyMemory (Buf + 10u, Adapter->Dot11.ActiveBssid, 6u);     // Addr2 = BSSID
    RtlCopyMemory (Buf + 16u, EthFrame + 6u, 6u);                  // Addr3 = SA
    Buf[22] = (UCHAR)(SeqCtrl & 0xFFu);
    Buf[23] = (UCHAR)(SeqCtrl >> 8);
    // En-tete LLC / SNAP RFC 1042
    Buf[24] = 0xAAu;
    Buf[25] = 0xAAu;
    Buf[26] = 0x03u;
    Buf[27] = 0x00u;
    Buf[28] = 0x00u;
    Buf[29] = 0x00u;
    Buf[30] = EthFrame[12];
    Buf[31] = EthFrame[13];
    if (EthLen > BCM_ETH_HDR_LEN) {
      RtlCopyMemory (Buf + 32u, EthFrame + BCM_ETH_HDR_LEN, EthLen - BCM_ETH_HDR_LEN);
    }
  } else {
    RtlCopyMemory (Buf, EthFrame, EthLen);
  }

  Mdl = NdisAllocateMdl (Adapter->AdapterHandle, Buf, AllocLen);
  if (Mdl == NULL) {
    if (Adapter->NativeWifi && IsEapol) {
      BcmOsLogPrint ("bcmwifi: NATIVE EAPOL RX ALLOC FAIL step=2 len=%lu", AllocLen);
    }
    NdisFreeMemoryWithTagPriority (Adapter->AdapterHandle, Buf, BCM_NDIS_TAG);
    Adapter->Stats.ifInDiscards++;
    if (InterlockedDecrement (&Adapter->OutstandingRx) == 0) {
      KeSetEvent (&Adapter->RxZeroEvent, 0, FALSE);
    }
    return;
  }

  Nbl = NdisAllocateNetBufferAndNetBufferList (Adapter->RxNblPool, sizeof (BCM_RX_CTX), 0, Mdl, 0, AllocLen);
  if (Nbl == NULL) {
    if (Adapter->NativeWifi && IsEapol) {
      BcmOsLogPrint ("bcmwifi: NATIVE EAPOL RX ALLOC FAIL step=3 len=%lu", AllocLen);
    }
    NdisFreeMdl (Mdl);
    NdisFreeMemoryWithTagPriority (Adapter->AdapterHandle, Buf, BCM_NDIS_TAG);
    Adapter->Stats.ifInDiscards++;
    if (InterlockedDecrement (&Adapter->OutstandingRx) == 0) {
      KeSetEvent (&Adapter->RxZeroEvent, 0, FALSE);
    }
    return;
  }

  Nbl->SourceHandle = Adapter->AdapterHandle;
  NET_BUFFER_LIST_STATUS (Nbl) = NDIS_STATUS_SUCCESS;
  RxCtx = (PBCM_RX_CTX)NET_BUFFER_LIST_CONTEXT_DATA_START (Nbl);
  RxCtx->Mdl    = Mdl;
  RxCtx->Buffer = Buf;
  if (Adapter->NativeWifi) {
    RtlZeroMemory (&RxCtx->Dot11RecvCtx, sizeof (RxCtx->Dot11RecvCtx));
    RxCtx->Dot11RecvCtx.Header.Type             = NDIS_OBJECT_TYPE_DEFAULT;
    RxCtx->Dot11RecvCtx.Header.Revision         = DOT11_EXTSTA_RECV_CONTEXT_REVISION_1;
    RxCtx->Dot11RecvCtx.Header.Size             = sizeof (RxCtx->Dot11RecvCtx);
    RxCtx->Dot11RecvCtx.uReceiveFlags           = 0u;
    RxCtx->Dot11RecvCtx.uPhyId                  = Adapter->Dot11.CurrentPhyId;
    RxCtx->Dot11RecvCtx.uChCenterFrequency      = Adapter->Dot11.CurrentFreqMhz;
    RxCtx->Dot11RecvCtx.usNumberOfMPDUsReceived = 1u;
    RxCtx->Dot11RecvCtx.lRSSI                   = Adapter->Dot11.CurrentRssi;
    RxCtx->Dot11RecvCtx.ucDataRate              = Adapter->Dot11.CurrentDataRate;
    RxCtx->Dot11RecvCtx.ullTimestamp            = (ULONGLONG)KeQueryInterruptTime ();
    NET_BUFFER_LIST_INFO (Nbl, MediaSpecificInformation) = &RxCtx->Dot11RecvCtx;

    if (IsEapol) {
      BcmOsLogPrint ("bcmwifi: NATIVE EAPOL RX -> NDIS len=%lu a1=%02x:%02x:%02x:%02x:%02x:%02x a2=%02x:%02x:%02x:%02x:%02x:%02x a3=%02x:%02x:%02x:%02x:%02x:%02x phy=%lu freq=%lu rate=%u",
                     AllocLen,
                     Buf[4],  Buf[5],  Buf[6],  Buf[7],  Buf[8],  Buf[9],
                     Buf[10], Buf[11], Buf[12], Buf[13], Buf[14], Buf[15],
                     Buf[16], Buf[17], Buf[18], Buf[19], Buf[20], Buf[21],
                     RxCtx->Dot11RecvCtx.uPhyId,
                     RxCtx->Dot11RecvCtx.uChCenterFrequency,
                     (ULONG)RxCtx->Dot11RecvCtx.ucDataRate);
    }
  }

  Adapter->Stats.ifHCInOctets += EthLen;
  if (IsBroadcastMac (EthFrame)) {
    Adapter->Stats.ifHCInBroadcastPkts++;
    Adapter->Stats.ifHCInBroadcastOctets += EthLen;
  } else if (IsMulticastMac (EthFrame)) {
    Adapter->Stats.ifHCInMulticastPkts++;
    Adapter->Stats.ifHCInMulticastOctets += EthLen;
  } else {
    Adapter->Stats.ifHCInUcastPkts++;
    Adapter->Stats.ifHCInUcastOctets += EthLen;
  }

  NdisMIndicateReceiveNetBufferLists (Adapter->AdapterHandle, Nbl, NDIS_DEFAULT_PORT_NUMBER, 1, 0);
}

static VOID
IndicateNativeLinkState (PBCM_ADAPTER Adapter, BOOLEAN Connected, ULONG LinkSpeedBps)
{
  NDIS_LINK_STATE        LinkState;
  NDIS_STATUS_INDICATION Ind;

  Adapter->LinkUp    = Connected;
  Adapter->LinkSpeed = (Connected && (LinkSpeedBps > 0u)) ? (ULONG64)LinkSpeedBps : 0ULL;

  RtlZeroMemory (&LinkState, sizeof (LinkState));
  LinkState.Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
  LinkState.Header.Revision = NDIS_LINK_STATE_REVISION_1;
  LinkState.Header.Size     = NDIS_SIZEOF_LINK_STATE_REVISION_1;
  if (Connected) {
    LinkState.MediaConnectState = MediaConnectStateConnected;
    LinkState.MediaDuplexState  = MediaDuplexStateFull;
    LinkState.XmitLinkSpeed     = Adapter->LinkSpeed;
    LinkState.RcvLinkSpeed      = Adapter->LinkSpeed;
  } else {
    LinkState.MediaConnectState = MediaConnectStateDisconnected;
    LinkState.MediaDuplexState  = MediaDuplexStateUnknown;
    LinkState.XmitLinkSpeed     = NDIS_LINK_SPEED_UNKNOWN;
    LinkState.RcvLinkSpeed      = NDIS_LINK_SPEED_UNKNOWN;
  }
  LinkState.PauseFunctions      = NdisPauseFunctionsUnsupported;

  RtlZeroMemory (&Ind, sizeof (Ind));
  Ind.Header.Type      = NDIS_OBJECT_TYPE_STATUS_INDICATION;
  Ind.Header.Revision  = NDIS_STATUS_INDICATION_REVISION_1;
  Ind.Header.Size      = NDIS_SIZEOF_STATUS_INDICATION_REVISION_1;
  Ind.SourceHandle     = Adapter->AdapterHandle;
  Ind.PortNumber       = NDIS_DEFAULT_PORT_NUMBER;
  Ind.StatusCode       = NDIS_STATUS_LINK_STATE;
  Ind.StatusBuffer     = &LinkState;
  Ind.StatusBufferSize = sizeof (LinkState);

  BcmOsLogPrint ("bcmwifi: DOT11 IND LINK_STATE up=%u speed=%lu",
                 Connected ? 1u : 0u, (ULONG)Adapter->LinkSpeed);
  NdisMIndicateStatusEx (Adapter->AdapterHandle, &Ind);
}

static VOID
UpdateDot11RadioState (PBCM_ADAPTER Adapter, const BCM_HW_ASSOC_INFO *Info)
{
  RtlCopyMemory (Adapter->Dot11.ActiveBssid, Info->Bssid, 6u);
  RtlCopyMemory (Adapter->Bssid,             Info->Bssid, 6u);
  Adapter->Dot11.CurrentPhyId       = Info->Is5G ? 1u : 0u;
  Adapter->Dot11.CurrentChannel     = (Info->Channel != 0u) ? Info->Channel : 1u;
  Adapter->Dot11.CurrentFreqMhz     = (Info->FreqMhz != 0u) ? Info->FreqMhz : 2412u;
  Adapter->Dot11.CurrentRssi        = Info->Rssi;
  Adapter->Dot11.CurrentLinkQuality = Info->LinkQuality;
  Adapter->Dot11.AssocCapability    = (Info->Capability != 0u) ? Info->Capability : 0x0431u;
  KeQuerySystemTime (&Adapter->Dot11.AssocUpTime);

  Adapter->Dot11.CurrentDataRate = SnapDot11DataRate (Info->LinkSpeedBps, Info->Is5G);
}

static VOID
EnsureNativeMulticastCipher (PBCM_DOT11_STATE Dot11, const BCM_HW_ASSOC_INFO *Info)
{
  DOT11_CIPHER_ALGORITHM Det;

  if (!IsWpaFamilyAuth (Dot11->EnabledAuth)) {
    return;
  }
  if ((Info != NULL) && (Info->BeaconIeLen > 0u)) {
    Det = BcmDot11DetectGroupCipherFromIes (Info->BeaconIes, Info->BeaconIeLen);
    if ((Det == DOT11_CIPHER_ALGO_CCMP) || (Det == DOT11_CIPHER_ALGO_TKIP)) {
      Dot11->ActiveMulticastCipher = Det;
      return;
    }
  }
  if ((Dot11->ActiveMulticastCipher != DOT11_CIPHER_ALGO_CCMP) &&
      (Dot11->ActiveMulticastCipher != DOT11_CIPHER_ALGO_TKIP)) {
    Dot11->ActiveMulticastCipher = ((Dot11->EnabledUnicastCipher == DOT11_CIPHER_ALGO_CCMP) ||
                                    (Dot11->EnabledUnicastCipher == DOT11_CIPHER_ALGO_TKIP))
                                   ? Dot11->EnabledUnicastCipher
                                   : DOT11_CIPHER_ALGO_CCMP;
  }
}

static VOID
BcmOnNativeEvent (PVOID MiniportCtx, const BCM_HW_NATIVE_EVENT *Ev)
{
  PBCM_ADAPTER      Adapter = (PBCM_ADAPTER)MiniportCtx;
  BCM_HW_ASSOC_INFO Info;

  if ((Adapter == NULL) || (Ev == NULL) || !Adapter->NativeWifi || Adapter->Stopping) {
    return;
  }

  switch (Ev->Type) {
    case BcmHwEvAssocOk: {
      static const UCHAR ZeroMac[6] = { 0 };
      BOOLEAN            NeedAssocStart;

      (void)BcmHwNativeQueryAssocInfo (Adapter->Hw, &Info);
      if (RtlCompareMemory (Info.Bssid, ZeroMac, 6u) == 6u) {
        if (RtlCompareMemory (Ev->Bssid, ZeroMac, 6u) != 6u) {
          RtlCopyMemory (Info.Bssid, Ev->Bssid, 6u);
        } else {
          RtlCopyMemory (Info.Bssid, Adapter->Dot11.ActiveBssid, 6u);
        }
      }

      EnsureNativeMulticastCipher (&Adapter->Dot11, &Info);

      NeedAssocStart = !Adapter->Dot11.AssocStartIndicated ||
                       (RtlCompareMemory (Adapter->Dot11.ActiveBssid, Info.Bssid, 6u) != 6u);
      UpdateDot11RadioState (Adapter, &Info);
      if (NeedAssocStart) {
        Adapter->Dot11.AssocStartIndicated = TRUE;
        BcmDot11IndicateAssociationStart (Adapter->AdapterHandle, Info.Bssid, &Adapter->Dot11.DesiredSsid);
      }

      Adapter->Dot11.Connecting     = FALSE;
      Adapter->Dot11.Associated     = TRUE;
      Adapter->Dot11.LastRssiPollMs = NowMs ();
      Adapter->Dot11.PortAuthorized = ((Adapter->Dot11.EnabledAuth == DOT11_AUTH_ALGO_80211_OPEN) &&
                                       (Adapter->Dot11.EnabledUnicastCipher == DOT11_CIPHER_ALGO_NONE)) ||
                                      (Adapter->Dot11.EnabledAuth == DOT11_AUTH_ALGO_80211_SHARED_KEY);

      BcmDot11IndicateAssociationCompletion (Adapter->AdapterHandle,
                                             &Adapter->Dot11,
                                             Info.Bssid,
                                             DOT11_ASSOC_STATUS_SUCCESS,
                                             FALSE,
                                             &Info,
                                             Adapter->Dot11.LastWpaIe,
                                             Adapter->Dot11.LastWpaIeLen);
      BcmDot11IndicateConnectionCompletion (Adapter->AdapterHandle, DOT11_CONNECTION_STATUS_SUCCESS);
      BcmDot11IndicateLinkQuality (Adapter->AdapterHandle, Info.Bssid, (UCHAR)Info.LinkQuality);
      IndicateNativeLinkState (Adapter, TRUE, Info.LinkSpeedBps);
      BcmOsLogPrint ("bcmwifi: J5c ASSOC OK bssid=%02x:%02x:%02x:%02x:%02x:%02x ch=%lu rssi=%ld rate=%luM mc=0x%lx",
                     Info.Bssid[0], Info.Bssid[1], Info.Bssid[2],
                     Info.Bssid[3], Info.Bssid[4], Info.Bssid[5],
                     Adapter->Dot11.CurrentChannel, Info.Rssi, Info.LinkSpeedBps / 1000000u,
                     (ULONG)Adapter->Dot11.ActiveMulticastCipher);

      if (Adapter->Dot11.PendingEapolCount > 0u) {
        ULONG ReplayCnt = Adapter->Dot11.PendingEapolCount;
        Adapter->Dot11.PendingEapolCount = 0u;
        if (ReplayCnt > BCM_DOT11_MAX_PENDING_EAPOL) {
          ReplayCnt = BCM_DOT11_MAX_PENDING_EAPOL;
        }
        for (ULONG i = 0u; i < ReplayCnt; i++) {
          UCHAR ReplayFrame[BCM_DOT11_MAX_EAPOL_BYTES];
          ULONG ReplayLen = Adapter->Dot11.PendingEapolLen[i];
          if ((ReplayLen > 0u) && (ReplayLen <= BCM_DOT11_MAX_EAPOL_BYTES)) {
            RtlCopyMemory (ReplayFrame, Adapter->Dot11.PendingEapolRx[i], ReplayLen);
            BcmOsLogPrint ("bcmwifi: NATIVE EAPOL RX REPLAY #%lu len=%lu", i + 1u, ReplayLen);
            BcmOnRxEthFrame (Adapter, ReplayFrame, ReplayLen);
          }
        }
      }
      break;
    }

    case BcmHwEvAssocFail:
      Adapter->Dot11.PendingEapolCount = 0u;
      if (Adapter->Dot11.Connecting) {
        const UCHAR *FailBssid = Adapter->Dot11.AssocStartIndicated ? Adapter->Dot11.ActiveBssid : Ev->Bssid;
        if (!Adapter->Dot11.AssocStartIndicated) {
          Adapter->Dot11.AssocStartIndicated = TRUE;
          BcmDot11IndicateAssociationStart (Adapter->AdapterHandle, FailBssid, &Adapter->Dot11.DesiredSsid);
        }
        Adapter->Dot11.Connecting = FALSE;
        BcmDot11IndicateAssociationCompletion (Adapter->AdapterHandle,
                                               &Adapter->Dot11,
                                               FailBssid,
                                               DOT11_ASSOC_STATUS_UNREACHABLE,
                                               FALSE,
                                               NULL, NULL, 0u);
        BcmDot11IndicateConnectionCompletion (Adapter->AdapterHandle, DOT11_CONNECTION_STATUS_FAILURE);
      }
      break;

    case BcmHwEvDisassoc:
      Adapter->Dot11.PendingEapolCount = 0u;
      if (Adapter->Dot11.Associated) {
        DOT11_ASSOC_STATUS Rsn = (Ev->Reason != 0u)
                                 ? (DOT11_ASSOC_STATUS_PEER_DEAUTHENTICATED | (Ev->Reason & 0xFFFFu))
                                 : DOT11_DISASSOC_REASON_PEER_UNREACHABLE;
        const UCHAR *Peer = (RtlCompareMemory (Ev->Bssid, "\x00\x00\x00\x00\x00\x00", 6u) != 6u)
                            ? Ev->Bssid
                            : Adapter->Dot11.ActiveBssid;
        Adapter->Dot11.Associated     = FALSE;
        Adapter->Dot11.PortAuthorized = FALSE;
        IndicateNativeLinkState (Adapter, FALSE, 0u);
        BcmDot11IndicateDisassociation (Adapter->AdapterHandle, Peer, Rsn);
      } else if (Adapter->Dot11.Connecting) {
        Adapter->Dot11.Connecting = FALSE;
        BcmDot11IndicateAssociationCompletion (Adapter->AdapterHandle,
                                               &Adapter->Dot11,
                                               Adapter->Dot11.ActiveBssid,
                                               DOT11_ASSOC_STATUS_UNREACHABLE,
                                               FALSE,
                                               NULL, NULL, 0u);
        BcmDot11IndicateConnectionCompletion (Adapter->AdapterHandle, DOT11_CONNECTION_STATUS_FAILURE);
      }
      break;

    case BcmHwEvRoam:
      if (Adapter->Dot11.Associated) {
        (void)BcmHwNativeQueryAssocInfo (Adapter->Hw, &Info);
        if (RtlCompareMemory (Info.Bssid, "\x00\x00\x00\x00\x00\x00", 6u) == 6u) {
          RtlCopyMemory (Info.Bssid, Ev->Bssid, 6u);
        }
        EnsureNativeMulticastCipher (&Adapter->Dot11, &Info);
        UpdateDot11RadioState (Adapter, &Info);
        BcmDot11IndicateRoamingStart (Adapter->AdapterHandle, DOT11_ROAMING_REASON_BETTER_AP_FOUND);
        BcmDot11IndicateAssociationStart (Adapter->AdapterHandle, Info.Bssid, &Adapter->Dot11.DesiredSsid);
        BcmDot11IndicateAssociationCompletion (Adapter->AdapterHandle,
                                               &Adapter->Dot11,
                                               Info.Bssid,
                                               DOT11_ASSOC_STATUS_SUCCESS,
                                               TRUE,
                                               &Info,
                                               Adapter->Dot11.LastWpaIe,
                                               Adapter->Dot11.LastWpaIeLen);
        BcmDot11IndicateRoamingCompletion (Adapter->AdapterHandle, DOT11_CONNECTION_STATUS_SUCCESS);
        BcmDot11IndicateLinkQuality (Adapter->AdapterHandle, Info.Bssid, (UCHAR)Info.LinkQuality);
        IndicateNativeLinkState (Adapter, TRUE, Info.LinkSpeedBps);
      }
      break;

    default:
      break;
  }
}

static VOID
BcmOnLinkEvent (PVOID MiniportCtx, BOOLEAN LinkUp, ULONG LinkSpeedBps, const UCHAR *Bssid)
{
  PBCM_ADAPTER           Adapter = (PBCM_ADAPTER)MiniportCtx;
  NDIS_LINK_STATE        LinkState;
  NDIS_STATUS_INDICATION Ind;

  if (Adapter == NULL) {
    return;
  }

  Adapter->LinkUp    = LinkUp;
  Adapter->LinkSpeed = (LinkUp && (LinkSpeedBps > 0u)) ? (ULONG64)LinkSpeedBps : 0ULL;
  if (LinkUp && (Bssid != NULL)) {
    RtlCopyMemory (Adapter->Bssid, Bssid, 6u);
  } else if (!LinkUp) {
    RtlZeroMemory (Adapter->Bssid, 6u);
  }

  RtlZeroMemory (&LinkState, sizeof (LinkState));
  LinkState.Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
  LinkState.Header.Revision = NDIS_LINK_STATE_REVISION_1;
  LinkState.Header.Size     = NDIS_SIZEOF_LINK_STATE_REVISION_1;
  if (LinkUp) {
    LinkState.MediaConnectState    = MediaConnectStateConnected;
    LinkState.MediaDuplexState     = MediaDuplexStateFull;
    LinkState.XmitLinkSpeed        = Adapter->LinkSpeed;
    LinkState.RcvLinkSpeed         = Adapter->LinkSpeed;
  } else {
    LinkState.MediaConnectState    = MediaConnectStateDisconnected;
    LinkState.MediaDuplexState     = MediaDuplexStateUnknown;
    LinkState.XmitLinkSpeed        = NDIS_LINK_SPEED_UNKNOWN;
    LinkState.RcvLinkSpeed         = NDIS_LINK_SPEED_UNKNOWN;
  }
  LinkState.PauseFunctions         = NdisPauseFunctionsUnsupported;

  RtlZeroMemory (&Ind, sizeof (Ind));
  Ind.Header.Type     = NDIS_OBJECT_TYPE_STATUS_INDICATION;
  Ind.Header.Revision = NDIS_STATUS_INDICATION_REVISION_1;
  Ind.Header.Size     = NDIS_SIZEOF_STATUS_INDICATION_REVISION_1;
  Ind.SourceHandle    = Adapter->AdapterHandle;
  Ind.PortNumber      = NDIS_DEFAULT_PORT_NUMBER;
  Ind.StatusCode      = NDIS_STATUS_LINK_STATE;
  Ind.StatusBuffer    = &LinkState;
  Ind.StatusBufferSize = sizeof (LinkState);

  NdisMIndicateStatusEx (Adapter->AdapterHandle, &Ind);
}

static VOID
BcmOnScanComplete (PVOID MiniportCtx, NTSTATUS ScanStatus)
{
  PBCM_ADAPTER Adapter = (PBCM_ADAPTER)MiniportCtx;

  if ((Adapter != NULL) && Adapter->NativeWifi && !Adapter->Stopping) {
    BcmDot11IndicateScanConfirm (Adapter->AdapterHandle,
                                 NT_SUCCESS (ScanStatus) ? NDIS_STATUS_SUCCESS : NDIS_STATUS_FAILURE,
                                 Adapter->Dot11.ScanRequestId);
  }
}

//
// ---------------------------------------------------------------------------
// File TX & thread I/O principal
// ---------------------------------------------------------------------------
//

static PNET_BUFFER_LIST
PopTxNbl (PBCM_ADAPTER Adapter)
{
  PNET_BUFFER_LIST Nbl;

  NdisAcquireSpinLock (&Adapter->TxLock);
  Nbl = Adapter->TxHead;
  if (Nbl != NULL) {
    Adapter->TxHead = NET_BUFFER_LIST_NEXT_NBL (Nbl);
    if (Adapter->TxHead == NULL) {
      Adapter->TxTail = NULL;
    }
    NET_BUFFER_LIST_NEXT_NBL (Nbl) = NULL;
  }
  NdisReleaseSpinLock (&Adapter->TxLock);
  return Nbl;
}

static VOID
FlushTxQueue (PBCM_ADAPTER Adapter, NDIS_STATUS CompleteStatus)
{
  PNET_BUFFER_LIST Head;

  NdisAcquireSpinLock (&Adapter->TxLock);
  Head = Adapter->TxHead;
  Adapter->TxHead = NULL;
  Adapter->TxTail = NULL;
  NdisReleaseSpinLock (&Adapter->TxLock);

  if (Head != NULL) {
    for (PNET_BUFFER_LIST Cur = Head; Cur != NULL; Cur = NET_BUFFER_LIST_NEXT_NBL (Cur)) {
      NET_BUFFER_LIST_STATUS (Cur) = CompleteStatus;
    }
    NdisMSendNetBufferListsComplete (Adapter->AdapterHandle, Head, 0);
  }
}

static VOID
ProcessOneTxNbl (PBCM_ADAPTER Adapter, PNET_BUFFER_LIST Nbl, PBOOLEAN OutSentEapol)
{
  NDIS_STATUS  NdisSt = NDIS_STATUS_SUCCESS;
  BOOLEAN      IsReady = Adapter->NativeWifi ? Adapter->Dot11.Associated : Adapter->LinkUp;

  if (Adapter->Paused || Adapter->Stopping) {
    NdisSt = NDIS_STATUS_PAUSED;
  } else if (!IsReady) {
    NdisSt = NDIS_STATUS_MEDIA_DISCONNECTED;
  } else {
    for (PNET_BUFFER Nb = NET_BUFFER_LIST_FIRST_NB (Nbl); Nb != NULL; Nb = NET_BUFFER_NEXT_NB (Nb)) {
      ULONG       DataLen = NET_BUFFER_DATA_LENGTH (Nb);
      PUCHAR      Frame;
      const UCHAR *TxEthPtr;
      ULONG       TxEthLen;
      NTSTATUS    HwSt;

      if (Adapter->NativeWifi) {
        ULONG HdrLen;
        const UCHAR *Da, *Sa;
        const DOT11_EXTSTA_SEND_CONTEXT *SendCtx =
          (const DOT11_EXTSTA_SEND_CONTEXT *)NET_BUFFER_LIST_INFO (Nbl, MediaSpecificInformation);
        ULONG Exempt = (SendCtx != NULL) ? (ULONG)SendCtx->usExemptionActionType : 0u;

        if ((DataLen < 32u) || (DataLen > BCM_RX_FRAME_ALLOC)) {
          BcmOsLogPrint ("bcmwifi: NATIVE TX DROP reason=bad_len len=%lu", DataLen);
          Adapter->Stats.ifOutErrors++;
          NdisSt = NDIS_STATUS_INVALID_PACKET;
          break;
        }
        Frame = (PUCHAR)NdisGetDataBuffer (Nb, DataLen, Adapter->TxLinearBuf, 1u, 0);
        if (Frame == NULL) {
          BcmOsLogPrint ("bcmwifi: NATIVE TX DROP reason=linearize len=%lu", DataLen);
          Adapter->Stats.ifOutErrors++;
          NdisSt = NDIS_STATUS_RESOURCES;
          break;
        }
        if ((Frame[0] & 0x0Cu) != 0x08u) {
          BcmOsLogPrint ("bcmwifi: NATIVE TX DROP reason=not_data len=%lu fc=%02x %02x",
                         DataLen, Frame[0], Frame[1]);
          Adapter->Stats.ifOutErrors++;
          NdisSt = NDIS_STATUS_NOT_SUPPORTED;
          break;
        }
        HdrLen = ((Frame[0] & 0x80u) != 0u) ? 26u : 24u;
        if ((Frame[1] & 0x03u) == 0x03u) {
          HdrLen += 6u; // 4 adresses
        }
        if ((DataLen < (HdrLen + 8u)) ||
            (Frame[HdrLen + 0u] != 0xAAu) || (Frame[HdrLen + 1u] != 0xAAu) || (Frame[HdrLen + 2u] != 0x03u)) {
          BcmOsLogPrint ("bcmwifi: NATIVE TX DROP reason=bad_snap len=%lu fc=%02x %02x hdr=%lu",
                         DataLen, Frame[0], Frame[1], HdrLen);
          Adapter->Stats.ifOutErrors++;
          NdisSt = NDIS_STATUS_INVALID_PACKET;
          break;
        }
        if ((Frame[1] & 0x03u) == 0x01u) {
          // ToDS=1, FromDS=0 : Addr1=BSSID, Addr2=SA, Addr3=DA
          Da = Frame + 16u;
          Sa = Frame + 10u;
        } else if ((Frame[1] & 0x03u) == 0x03u) {
          Da = Frame + 16u;
          Sa = Frame + 24u;
        } else {
          Da = Frame + 4u;
          Sa = Frame + 10u;
        }

        TxEthLen = BCM_ETH_HDR_LEN + (DataLen - (HdrLen + 8u));
        if (TxEthLen > BCM_RX_FRAME_ALLOC) {
          BcmOsLogPrint ("bcmwifi: NATIVE TX DROP reason=eth_too_big len=%lu txlen=%lu", DataLen, TxEthLen);
          Adapter->Stats.ifOutErrors++;
          NdisSt = NDIS_STATUS_INVALID_PACKET;
          break;
        }
        RtlCopyMemory (Adapter->TxEthScratch + 0u,  Da, 6u);
        RtlCopyMemory (Adapter->TxEthScratch + 6u,  Sa, 6u);
        Adapter->TxEthScratch[12] = Frame[HdrLen + 6u];
        Adapter->TxEthScratch[13] = Frame[HdrLen + 7u];
        if (TxEthLen > BCM_ETH_HDR_LEN) {
          RtlCopyMemory (Adapter->TxEthScratch + BCM_ETH_HDR_LEN,
                         Frame + HdrLen + 8u,
                         TxEthLen - BCM_ETH_HDR_LEN);
        }
        TxEthPtr = Adapter->TxEthScratch;

        if (Adapter->Dot11.TxTraceCount < 16u) {
          Adapter->Dot11.TxTraceCount++;
          BcmOsLogPrint ("bcmwifi: NATIVE TX #%lu len=%lu eth=%lu fc=%02x %02x hdr=%lu type=%02x%02x exempt=%lu",
                         Adapter->Dot11.TxTraceCount, DataLen, TxEthLen, Frame[0], Frame[1], HdrLen,
                         TxEthPtr[12], TxEthPtr[13], Exempt);
        }
        if ((TxEthPtr[12] == 0x88u) && (TxEthPtr[13] == 0x8Eu)) {
          BcmOsLogPrint ("bcmwifi: NATIVE EAPOL TX len=%lu fc=%02x %02x hdr=%lu exempt=%lu",
                         TxEthLen, Frame[0], Frame[1], HdrLen, Exempt);
          if (OutSentEapol != NULL) {
            *OutSentEapol = TRUE;
          }
        }
      } else {
        if ((DataLen < BCM_ETH_HDR_LEN) || (DataLen > BCM_MAX_FRAME_SIZE)) {
          Adapter->Stats.ifOutErrors++;
          NdisSt = NDIS_STATUS_INVALID_PACKET;
          break;
        }
        Frame = (PUCHAR)NdisGetDataBuffer (Nb, DataLen, Adapter->TxLinearBuf, 1u, 0);
        if (Frame == NULL) {
          Adapter->Stats.ifOutErrors++;
          NdisSt = NDIS_STATUS_RESOURCES;
          break;
        }
        TxEthPtr = Frame;
        TxEthLen = DataLen;
      }

      HwSt = BcmHwTxEthFrame (Adapter->Hw, TxEthPtr, TxEthLen);
      if (!NT_SUCCESS (HwSt)) {
        Adapter->Stats.ifOutErrors++;
        NdisSt = NDIS_STATUS_FAILURE;
        break;
      }

      Adapter->Stats.ifHCOutOctets += TxEthLen;
      if (IsBroadcastMac (TxEthPtr)) {
        Adapter->Stats.ifHCOutBroadcastPkts++;
        Adapter->Stats.ifHCOutBroadcastOctets += TxEthLen;
      } else if (IsMulticastMac (TxEthPtr)) {
        Adapter->Stats.ifHCOutMulticastPkts++;
        Adapter->Stats.ifHCOutMulticastOctets += TxEthLen;
      } else {
        Adapter->Stats.ifHCOutUcastPkts++;
        Adapter->Stats.ifHCOutUcastOctets += TxEthLen;
      }
    }
  }

  NET_BUFFER_LIST_STATUS (Nbl) = NdisSt;
  NdisMSendNetBufferListsComplete (Adapter->AdapterHandle, Nbl, 0);
}

static VOID
HandleNativeIoRequests (PBCM_ADAPTER Adapter, ULONGLONG Now)
{
  if (InterlockedExchange (&Adapter->Dot11.ResetHwRequested, 0) != 0) {
    (void)BcmHwNativeDisconnect (Adapter->Hw);
    Adapter->Dot11.Connecting        = FALSE;
    Adapter->Dot11.Associated        = FALSE;
    Adapter->Dot11.PortAuthorized    = FALSE;
    Adapter->Dot11.PendingEapolCount = 0u;
    IndicateNativeLinkState (Adapter, FALSE, 0u);
  }

  if (InterlockedExchange (&Adapter->Dot11.DisconnectRequested, 0) != 0) {
    BOOLEAN WasAssoc = Adapter->Dot11.Associated;
    UCHAR   OldBssid[6];
    RtlCopyMemory (OldBssid, Adapter->Dot11.ActiveBssid, 6u);
    (void)BcmHwNativeDisconnect (Adapter->Hw);
    Adapter->Dot11.Connecting        = FALSE;
    Adapter->Dot11.Associated        = FALSE;
    Adapter->Dot11.PortAuthorized    = FALSE;
    Adapter->Dot11.PendingEapolCount = 0u;
    IndicateNativeLinkState (Adapter, FALSE, 0u);
    if (WasAssoc) {
      BcmDot11IndicateDisassociation (Adapter->AdapterHandle, OldBssid, DOT11_DISASSOC_REASON_OS);
    }
  }

  if (InterlockedExchange (&Adapter->Dot11.ConnectRequested, 0) != 0) {
    BCM_BSS_ENTRY Bss;
    BOOLEAN       HasBss = FALSE;
    ULONG         Wsec = 0u, WpaAuth = 0u;
    NTSTATUS      ConnSt;

    Adapter->Dot11.PendingEapolCount = 0u;
    if (Adapter->Dot11.Associated || Adapter->Dot11.Connecting) {
      (void)BcmHwNativeDisconnect (Adapter->Hw);
      Adapter->Dot11.Associated     = FALSE;
      Adapter->Dot11.Connecting     = FALSE;
      Adapter->Dot11.PortAuthorized = FALSE;
      IndicateNativeLinkState (Adapter, FALSE, 0u);
    }

    if (Adapter->Dot11.DesiredSsid.uSSIDLength == 0u) {
      BcmDot11IndicateConnectionStart (Adapter->AdapterHandle, Adapter->Dot11.DesiredBssType);
      BcmDot11IndicateConnectionCompletion (Adapter->AdapterHandle, DOT11_CONNECTION_STATUS_FAILURE);
    } else {
      HasBss = BcmHwFindBestBss (Adapter->Hw,
                                 Adapter->Dot11.DesiredSsid.ucSSID,
                                 Adapter->Dot11.DesiredSsid.uSSIDLength,
                                 Adapter->Dot11.HasDesiredBssid ? Adapter->Dot11.DesiredBssid : NULL,
                                 &Bss);
      BcmDot11BuildWsecAndWpaIe (&Adapter->Dot11,
                                 HasBss ? &Bss : NULL,
                                 &Wsec,
                                 &WpaAuth,
                                 &Adapter->Dot11.ActiveMulticastCipher,
                                 Adapter->Dot11.LastWpaIe,
                                 sizeof (Adapter->Dot11.LastWpaIe),
                                 &Adapter->Dot11.LastWpaIeLen);

      BcmOsLogPrint ("bcmwifi: J5c CONNECT hasBss=%u bssid=%02x:%02x:%02x:%02x:%02x:%02x wsec=0x%lx wpa_auth=0x%lx mc=0x%lx wpaie=%lu",
                     HasBss ? 1u : 0u,
                     HasBss ? Bss.Bssid[0] : (Adapter->Dot11.HasDesiredBssid ? Adapter->Dot11.DesiredBssid[0] : 0u),
                     HasBss ? Bss.Bssid[1] : (Adapter->Dot11.HasDesiredBssid ? Adapter->Dot11.DesiredBssid[1] : 0u),
                     HasBss ? Bss.Bssid[2] : (Adapter->Dot11.HasDesiredBssid ? Adapter->Dot11.DesiredBssid[2] : 0u),
                     HasBss ? Bss.Bssid[3] : (Adapter->Dot11.HasDesiredBssid ? Adapter->Dot11.DesiredBssid[3] : 0u),
                     HasBss ? Bss.Bssid[4] : (Adapter->Dot11.HasDesiredBssid ? Adapter->Dot11.DesiredBssid[4] : 0u),
                     HasBss ? Bss.Bssid[5] : (Adapter->Dot11.HasDesiredBssid ? Adapter->Dot11.DesiredBssid[5] : 0u),
                     Wsec, WpaAuth, (ULONG)Adapter->Dot11.ActiveMulticastCipher, Adapter->Dot11.LastWpaIeLen);

      BcmDot11IndicateConnectionStart (Adapter->AdapterHandle, Adapter->Dot11.DesiredBssType);
      if (HasBss) {
        RtlCopyMemory (Adapter->Dot11.ActiveBssid, Bss.Bssid, 6u);
        Adapter->Dot11.AssocStartIndicated = TRUE;
        BcmDot11IndicateAssociationStart (Adapter->AdapterHandle, Bss.Bssid, &Adapter->Dot11.DesiredSsid);
      } else if (Adapter->Dot11.HasDesiredBssid) {
        RtlCopyMemory (Adapter->Dot11.ActiveBssid, Adapter->Dot11.DesiredBssid, 6u);
        Adapter->Dot11.AssocStartIndicated = TRUE;
        BcmDot11IndicateAssociationStart (Adapter->AdapterHandle, Adapter->Dot11.DesiredBssid, &Adapter->Dot11.DesiredSsid);
      } else {
        RtlZeroMemory (Adapter->Dot11.ActiveBssid, 6u);
        Adapter->Dot11.AssocStartIndicated = FALSE;
      }

      Adapter->Dot11.Connecting     = TRUE;
      Adapter->Dot11.ConnectStartMs = Now;
      ConnSt = BcmHwNativeConnect (Adapter->Hw,
                                   Adapter->Dot11.DesiredSsid.ucSSID,
                                   Adapter->Dot11.DesiredSsid.uSSIDLength,
                                   Wsec,
                                   WpaAuth,
                                   Adapter->Dot11.LastWpaIe,
                                   Adapter->Dot11.LastWpaIeLen);
      if (!NT_SUCCESS (ConnSt)) {
        if (!Adapter->Dot11.AssocStartIndicated) {
          Adapter->Dot11.AssocStartIndicated = TRUE;
          BcmDot11IndicateAssociationStart (Adapter->AdapterHandle,
                                            Adapter->Dot11.ActiveBssid,
                                            &Adapter->Dot11.DesiredSsid);
        }
        Adapter->Dot11.Connecting        = FALSE;
        Adapter->Dot11.PendingEapolCount = 0u;
        BcmDot11IndicateAssociationCompletion (Adapter->AdapterHandle,
                                               &Adapter->Dot11,
                                               Adapter->Dot11.ActiveBssid,
                                               DOT11_ASSOC_STATUS_FAILURE,
                                               FALSE,
                                               NULL, NULL, 0u);
        BcmDot11IndicateConnectionCompletion (Adapter->AdapterHandle, DOT11_CONNECTION_STATUS_FAILURE);
      } else {
        // Traiter sans delai tout EV 0 / EV 16 deja mis en file pendant l'IOCTL WLC_SET_SSID.
        BcmHwDrainNativeEvents (Adapter->Hw);
      }
    }
  }

  if (Adapter->Dot11.Connecting && ((Now - Adapter->Dot11.ConnectStartMs) >= 10000ULL)) {
    BcmOsLogPrint ("bcmwifi: J5c connect timeout 10s");
    (void)BcmHwNativeDisconnect (Adapter->Hw);
    if (!Adapter->Dot11.AssocStartIndicated) {
      Adapter->Dot11.AssocStartIndicated = TRUE;
      BcmDot11IndicateAssociationStart (Adapter->AdapterHandle,
                                        Adapter->Dot11.ActiveBssid,
                                        &Adapter->Dot11.DesiredSsid);
    }
    Adapter->Dot11.Connecting        = FALSE;
    Adapter->Dot11.PendingEapolCount = 0u;
    BcmDot11IndicateAssociationCompletion (Adapter->AdapterHandle,
                                           &Adapter->Dot11,
                                           Adapter->Dot11.ActiveBssid,
                                           DOT11_ASSOC_STATUS_UNREACHABLE,
                                           FALSE,
                                           NULL, NULL, 0u);
    BcmDot11IndicateConnectionCompletion (Adapter->AdapterHandle, DOT11_CONNECTION_STATUS_CANDIDATE_LIST_EXHAUSTED);
  }

  if (InterlockedExchange (&Adapter->Dot11.ScanRequested, 0) != 0) {
    NTSTATUS ScanSt = BcmHwStartScan (Adapter->Hw,
                                      Adapter->Dot11.ScanSsid,
                                      Adapter->Dot11.ScanSsidLen);
    if (!NT_SUCCESS (ScanSt)) {
      BcmDot11IndicateScanConfirm (Adapter->AdapterHandle,
                                   NDIS_STATUS_FAILURE,
                                   Adapter->Dot11.ScanRequestId);
    }
  }
}

VOID
BcmIoThread (PVOID Context)
{
  PBCM_ADAPTER Adapter = (PBCM_ADAPTER)Context;
  PVOID        WaitObjs[2];
  LARGE_INTEGER Timeout;

  WaitObjs[0] = &Adapter->StopEvent;
  WaitObjs[1] = &Adapter->IoWakeEvent;
  BcmOsLogPrint ("bcmwifi: IO thread demarre (%s)", Adapter->NativeWifi ? "J5c Native" : "J4b Eth");

  if (!Adapter->NativeWifi) {
    LoadWifiCredentials (Adapter);
  }
  Adapter->LastRegCheckMs = NowMs ();

  for (;;) {
    ULONGLONG        Now = NowMs ();
    PNET_BUFFER_LIST Nbl;
    ULONG            RxCnt;
    BOOLEAN          SentEapol = FALSE;
    BOOLEAN          HwUp = FALSE, NeedTkipRetry = FALSE;
    ULONG            HwRate = 0;

    if (KeReadStateEvent (&Adapter->StopEvent) != 0) {
      break;
    }

    if (Adapter->NativeWifi) {
      HandleNativeIoRequests (Adapter, Now);
    } else {
      // 1. Verifier/relire les parametres registre tant que le SSID manque ou toutes les 10 s si deconnecte.
      if (!Adapter->LinkUp && ((Now - Adapter->LastRegCheckMs) >= 10000ULL)) {
        Adapter->LastRegCheckMs = Now;
        LoadWifiCredentials (Adapter);
      }

      // 2. Associer si configure et pas encore connecte (reessai toutes les 15 s en cas d'echec).
      BcmHwGetAssocState (Adapter->Hw, &HwUp, &NeedTkipRetry, &HwRate);
      if (NeedTkipRetry && !Adapter->TkipFallbackTried && (Adapter->ConfiguredSsidLen > 0u)) {
        Adapter->TkipFallbackTried = TRUE;
        Adapter->LastAssocTryMs    = Now;
        BcmOsLogPrint ("bcmwifi: groupe GTK TKIP detecte, reessai AES+TKIP");
        (void)BcmHwConnect (Adapter->Hw,
                            Adapter->ConfiguredSsid, Adapter->ConfiguredSsidLen,
                            Adapter->ConfiguredPsk,  Adapter->ConfiguredPskLen,
                            TRUE);
      } else if ((Adapter->ConfiguredSsidLen > 0u) && !HwUp &&
                 (!Adapter->ConnectIssued || ((Now - Adapter->LastAssocTryMs) >= 15000ULL))) {
        Adapter->ConnectIssued  = TRUE;
        Adapter->LastAssocTryMs = Now;
        (void)BcmHwConnect (Adapter->Hw,
                            Adapter->ConfiguredSsid, Adapter->ConfiguredSsidLen,
                            Adapter->ConfiguredPsk,  Adapter->ConfiguredPskLen,
                            Adapter->TkipFallbackTried);
      }
    }

    // 3. Drainer RX & evenements F2
    RxCnt = BcmHwPollRx (Adapter->Hw, 32u);

    // 4. Envoyer les NBL TX en attente (EAPOL M4 doit sortir AVANT l'installation des cles)
    while ((Nbl = PopTxNbl (Adapter)) != NULL) {
      ProcessOneTxNbl (Adapter, Nbl, &SentEapol);
      if (KeReadStateEvent (&Adapter->StopEvent) != 0) {
        break;
      }
    }

    // 5. Installer les cles OID poussees par le supplicant Windows (mode natif uniquement)
    if (Adapter->NativeWifi && (Adapter->Dot11.KeyOpCount > 0u)) {
      BCM_DOT11_KEY_OP KeyOp;
      if (SentEapol) {
        LARGE_INTEGER Delay;
        Delay.QuadPart = -200000LL; // 20 ms pour laisser M4 partir en clair
        (void)KeDelayExecutionThread (KernelMode, FALSE, &Delay);
      }
      while (BcmDot11PopKeyOp (&Adapter->Dot11, &KeyOp)) {
        NTSTATUS KeyHwSt = BcmHwNativeSetKey (Adapter->Hw,
                                              KeyOp.Index,
                                              KeyOp.BcmAlgo,
                                              KeyOp.BcmFlags,
                                              KeyOp.IsDelete,
                                              KeyOp.KeyData,
                                              KeyOp.KeyLen,
                                              KeyOp.HasPeerMac ? KeyOp.PeerMac : NULL,
                                              KeyOp.HasRxIv ? KeyOp.RxIv : NULL);
        PNDIS_OID_REQUEST Pending = KeyOp.PendingReq;
        RtlSecureZeroMemory (&KeyOp, sizeof (KeyOp));
        if (Pending != NULL) {
          NdisMOidRequestComplete (Adapter->AdapterHandle,
                                   Pending,
                                   NT_SUCCESS (KeyHwSt) ? NDIS_STATUS_SUCCESS : NDIS_STATUS_FAILURE);
        }
      }
    }

    // 6. Rafraichir la qualite de lien toutes les 10 s si associe
    if (Adapter->NativeWifi && Adapter->Dot11.Associated &&
        ((Now - Adapter->Dot11.LastRssiPollMs) >= 10000ULL)) {
      LONG  NewRssi = 0;
      ULONG NewQual = 0u;
      Adapter->Dot11.LastRssiPollMs = Now;
      if (NT_SUCCESS (BcmHwQueryRssi (Adapter->Hw, &NewRssi, &NewQual))) {
        LONG Diff = (LONG)NewQual - (LONG)Adapter->Dot11.CurrentLinkQuality;
        Adapter->Dot11.CurrentRssi = NewRssi;
        if ((Diff >= 10) || (Diff <= -10)) {
          Adapter->Dot11.CurrentLinkQuality = NewQual;
          BcmDot11IndicateLinkQuality (Adapter->AdapterHandle, Adapter->Dot11.ActiveBssid, (UCHAR)NewQual);
        }
      }
    }

    if (KeReadStateEvent (&Adapter->StopEvent) != 0) {
      break;
    }

    // S'il y a eu du trafic RX, enchainer sans dormir pour reduire la latence TCP/DHCP.
    if (RxCnt > 0u) {
      continue;
    }

    Timeout.QuadPart = -100000LL; // 10 ms de polling F2 (ou reveil immediat sur TX / Stop)
    (void)KeWaitForMultipleObjects (2, WaitObjs, WaitAny, Executive, KernelMode, FALSE, &Timeout, NULL);
  }

  FlushTxQueue (Adapter, NDIS_STATUS_CLOSING);
  BcmOsLogPrint ("bcmwifi: IO thread arrete");
  PsTerminateSystemThread (STATUS_SUCCESS);
}

//
// ---------------------------------------------------------------------------
// Gestionnaires NDIS 6.30 obligatoires
// ---------------------------------------------------------------------------
//

NDIS_STATUS
BcmMiniportInitializeEx (
  NDIS_HANDLE                     MiniportAdapterHandle,
  NDIS_HANDLE                     MiniportDriverContext,
  PNDIS_MINIPORT_INIT_PARAMETERS  InitParameters
  )
{
  PBCM_ADAPTER  Adapter;
  PHYSICAL_ADDRESS DwmciPhys = { 0 };
  ULONG         DwmciSize = 0x1000u;
  BCM_HW_CALLBACKS Cbs;
  NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES RegAttr;
  NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES      GenAttr;
  NDIS_PM_CAPABILITIES                          PmCaps;
  NET_BUFFER_LIST_POOL_PARAMETERS               PoolParams;
  NDIS_STATUS   NdisSt;
  NTSTATUS      NtSt;
  HANDLE        ThreadHandle = NULL;

  UNREFERENCED_PARAMETER (MiniportDriverContext);

  BcmOsLogPrint ("bcmwifi: MiniportInitializeEx ENTER (IfIdx=%lu LuidIfType=%lu)",
                 (ULONG)InitParameters->IfIndex,
                 (ULONG)InitParameters->NetLuid.Info.IfType);

  Adapter = (PBCM_ADAPTER)NdisAllocateMemoryWithTagPriority (MiniportAdapterHandle,
                                                               sizeof (BCM_ADAPTER),
                                                               BCM_NDIS_TAG,
                                                               NormalPoolPriority);
  if (Adapter == NULL) {
    BcmOsLogPrint ("bcmwifi: Init FAIL alloc Adapter");
    return NDIS_STATUS_RESOURCES;
  }
  RtlZeroMemory (Adapter, sizeof (*Adapter));
  Adapter->AdapterHandle = MiniportAdapterHandle;
  NdisAllocateSpinLock (&Adapter->TxLock);
  KeInitializeEvent (&Adapter->IoWakeEvent, SynchronizationEvent, FALSE);
  KeInitializeEvent (&Adapter->StopEvent, NotificationEvent, FALSE);
  KeInitializeEvent (&Adapter->RxZeroEvent, NotificationEvent, TRUE);

  DwmciPhys.QuadPart = 0x12210000ULL;
  if (InitParameters->AllocatedResources != NULL) {
    PNDIS_RESOURCE_LIST ResList = InitParameters->AllocatedResources;
    for (ULONG Idx = 0; Idx < ResList->Count; Idx++) {
      PCM_PARTIAL_RESOURCE_DESCRIPTOR Desc = &ResList->PartialDescriptors[Idx];
      if (Desc->Type == CmResourceTypeMemory) {
        DwmciPhys = Desc->u.Memory.Start;
        DwmciSize = Desc->u.Memory.Length;
        break;
      }
    }
  }

  Adapter->NativeWifi = LoadNativeWifiFlag ();
  BcmOsLogPrint ("bcmwifi: mode=%s", Adapter->NativeWifi ? "Native802.11-ExtSTA(J5c)" : "Ethernet-802.3(J4b)");
  if (Adapter->NativeWifi && !BcmDot11InitState (&Adapter->Dot11)) {
    BcmOsLogPrint ("bcmwifi: Init FAIL BcmDot11InitState");
    NdisFreeSpinLock (&Adapter->TxLock);
    NdisFreeMemoryWithTagPriority (MiniportAdapterHandle, Adapter, BCM_NDIS_TAG);
    return NDIS_STATUS_RESOURCES;
  }

  Cbs.OnRxEthFrame   = BcmOnRxEthFrame;
  Cbs.OnLinkEvent    = BcmOnLinkEvent;
  Cbs.OnScanComplete = BcmOnScanComplete;
  Cbs.OnNativeEvent  = BcmOnNativeEvent;
  {
    UCHAR   OverrideMac[6];
    BOOLEAN HasOverrideMac = LoadOverrideMac (OverrideMac);
    if (HasOverrideMac) {
      BcmOsLogPrint ("bcmwifi: MacAddress registre %02x:%02x:%02x:%02x:%02x:%02x",
                     OverrideMac[0], OverrideMac[1], OverrideMac[2],
                     OverrideMac[3], OverrideMac[4], OverrideMac[5]);
    }
    NtSt = BcmHwCreateAndStart (DwmciPhys, DwmciSize,
                                HasOverrideMac ? OverrideMac : NULL,
                                Adapter, &Cbs, &Adapter->Hw, Adapter->PermanentMac);
  }
  if (!NT_SUCCESS (NtSt)) {
    BcmOsLogPrint ("bcmwifi: MiniportInitializeEx HW echec 0x%08lx", NtSt);
    BcmDot11CleanupState (&Adapter->Dot11);
    NdisFreeSpinLock (&Adapter->TxLock);
    NdisFreeMemoryWithTagPriority (MiniportAdapterHandle, Adapter, BCM_NDIS_TAG);
    return NDIS_STATUS_ADAPTER_NOT_FOUND;
  }
  BcmHwSetNativeMode (Adapter->Hw, Adapter->NativeWifi);
  RtlCopyMemory (Adapter->CurrentMac, Adapter->PermanentMac, 6u);

  RtlZeroMemory (&RegAttr, sizeof (RegAttr));
  RegAttr.Header.Type               = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES;
  RegAttr.Header.Revision           = NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_1;
  RegAttr.Header.Size               = NDIS_SIZEOF_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_1;
  RegAttr.MiniportAdapterContext    = (NDIS_HANDLE)Adapter;
  RegAttr.AttributeFlags            = NDIS_MINIPORT_ATTRIBUTES_NO_HALT_ON_SUSPEND;
  RegAttr.CheckForHangTimeInSeconds = 4u;
  RegAttr.InterfaceType             = NdisInterfaceInternal;

  NdisSt = NdisMSetMiniportAttributes (MiniportAdapterHandle,
                                       (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&RegAttr);
  if (NdisSt != NDIS_STATUS_SUCCESS) {
    BcmOsLogPrint ("bcmwifi: Init FAIL RegAttr 0x%08lx", NdisSt);
    goto Fail;
  }

  RtlZeroMemory (&PmCaps, sizeof (PmCaps));
  PmCaps.Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
  PmCaps.Header.Revision = NDIS_PM_CAPABILITIES_REVISION_1;
  PmCaps.Header.Size     = NDIS_SIZEOF_NDIS_PM_CAPABILITIES_REVISION_1;

  RtlZeroMemory (&GenAttr, sizeof (GenAttr));
  GenAttr.Header.Type               = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES;
  GenAttr.Header.Revision           = NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES_REVISION_2;
  GenAttr.Header.Size               = NDIS_SIZEOF_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES_REVISION_2;
  GenAttr.MediaType                 = Adapter->NativeWifi ? NdisMediumNative802_11 : NdisMedium802_3;
  GenAttr.PhysicalMediumType        = Adapter->NativeWifi ? NdisPhysicalMediumNative802_11 : NdisPhysicalMedium802_3;
  GenAttr.MtuSize                   = Adapter->NativeWifi ? 2304u : BCM_MAX_MTU;
  GenAttr.MaxXmitLinkSpeed          = BCM_LINK_MAX_SPEED;
  GenAttr.MaxRcvLinkSpeed           = BCM_LINK_MAX_SPEED;
  GenAttr.XmitLinkSpeed             = NDIS_LINK_SPEED_UNKNOWN;
  GenAttr.RcvLinkSpeed              = NDIS_LINK_SPEED_UNKNOWN;
  GenAttr.MediaConnectState         = MediaConnectStateDisconnected;
  GenAttr.MediaDuplexState          = MediaDuplexStateFull;
  GenAttr.LookaheadSize             = Adapter->NativeWifi ? 2304u : BCM_MAX_MTU;
  GenAttr.MacOptions                = NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA |
                                      NDIS_MAC_OPTION_TRANSFERS_NOT_PEND |
                                      NDIS_MAC_OPTION_NO_LOOPBACK;
  GenAttr.SupportedPacketFilters    = Adapter->NativeWifi
                                      ? NDIS_PACKET_TYPE_ALL_802_11_FILTERS
                                      : (NDIS_PACKET_TYPE_DIRECTED |
                                         NDIS_PACKET_TYPE_MULTICAST |
                                         NDIS_PACKET_TYPE_ALL_MULTICAST |
                                         NDIS_PACKET_TYPE_BROADCAST |
                                         NDIS_PACKET_TYPE_PROMISCUOUS);
  GenAttr.MaxMulticastListSize      = BCM_MAX_MCAST_LIST;
  GenAttr.MacAddressLength          = 6u;
  RtlCopyMemory (GenAttr.PermanentMacAddress, Adapter->PermanentMac, 6u);
  RtlCopyMemory (GenAttr.CurrentMacAddress,   Adapter->CurrentMac,   6u);
  GenAttr.AccessType                = NET_IF_ACCESS_BROADCAST;
  GenAttr.DirectionType             = NET_IF_DIRECTION_SENDRECEIVE;
  GenAttr.ConnectionType            = NET_IF_CONNECTION_DEDICATED;
  GenAttr.IfType                    = Adapter->NativeWifi ? IF_TYPE_IEEE80211 : IF_TYPE_ETHERNET_CSMACD;
  GenAttr.IfConnectorPresent        = TRUE;
  GenAttr.SupportedStatistics       = NDIS_STATISTICS_XMIT_OK_SUPPORTED |
                                      NDIS_STATISTICS_RCV_OK_SUPPORTED |
                                      NDIS_STATISTICS_XMIT_ERROR_SUPPORTED |
                                      NDIS_STATISTICS_RCV_ERROR_SUPPORTED |
                                      NDIS_STATISTICS_RCV_NO_BUFFER_SUPPORTED |
                                      NDIS_STATISTICS_DIRECTED_BYTES_XMIT_SUPPORTED |
                                      NDIS_STATISTICS_DIRECTED_FRAMES_XMIT_SUPPORTED |
                                      NDIS_STATISTICS_MULTICAST_BYTES_XMIT_SUPPORTED |
                                      NDIS_STATISTICS_MULTICAST_FRAMES_XMIT_SUPPORTED |
                                      NDIS_STATISTICS_BROADCAST_BYTES_XMIT_SUPPORTED |
                                      NDIS_STATISTICS_BROADCAST_FRAMES_XMIT_SUPPORTED |
                                      NDIS_STATISTICS_DIRECTED_BYTES_RCV_SUPPORTED |
                                      NDIS_STATISTICS_DIRECTED_FRAMES_RCV_SUPPORTED |
                                      NDIS_STATISTICS_MULTICAST_BYTES_RCV_SUPPORTED |
                                      NDIS_STATISTICS_MULTICAST_FRAMES_RCV_SUPPORTED |
                                      NDIS_STATISTICS_BROADCAST_BYTES_RCV_SUPPORTED |
                                      NDIS_STATISTICS_BROADCAST_FRAMES_RCV_SUPPORTED |
                                      NDIS_STATISTICS_RCV_DISCARDS_SUPPORTED |
                                      NDIS_STATISTICS_BYTES_RCV_SUPPORTED |
                                      NDIS_STATISTICS_BYTES_XMIT_SUPPORTED |
                                      NDIS_STATISTICS_GEN_STATISTICS_SUPPORTED;
  GenAttr.SupportedPauseFunctions   = NdisPauseFunctionsUnsupported;
  GenAttr.SupportedOidList          = Adapter->NativeWifi ? gNativeSupportedOids : gSupportedOids;
  GenAttr.SupportedOidListLength    = Adapter->NativeWifi ? gNativeSupportedOidsSize : sizeof (gSupportedOids);
  GenAttr.PowerManagementCapabilitiesEx = &PmCaps;

  NdisSt = NdisMSetMiniportAttributes (MiniportAdapterHandle,
                                       (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&GenAttr);
  BcmOsLogPrint ("bcmwifi: Init GenAttr -> 0x%08lx (media=%lu iftype=%lu)",
                 NdisSt, (ULONG)GenAttr.MediaType, (ULONG)GenAttr.IfType);
  if (NdisSt != NDIS_STATUS_SUCCESS) {
    goto Fail;
  }

  if (Adapter->NativeWifi) {
    NdisSt = BcmDot11SetNativeAttributes (MiniportAdapterHandle);
    BcmOsLogPrint ("bcmwifi: Init NatAttr -> 0x%08lx", NdisSt);
    if (NdisSt != NDIS_STATUS_SUCCESS) {
      goto Fail;
    }
  }

  RtlZeroMemory (&PoolParams, sizeof (PoolParams));
  PoolParams.Header.Type        = NDIS_OBJECT_TYPE_DEFAULT;
  PoolParams.Header.Revision    = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
  PoolParams.Header.Size        = NDIS_SIZEOF_NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
  PoolParams.ProtocolId         = NDIS_PROTOCOL_ID_DEFAULT;
  PoolParams.fAllocateNetBuffer = TRUE;
  PoolParams.ContextSize        = sizeof (BCM_RX_CTX);
  PoolParams.PoolTag            = BCM_NDIS_TAG;
  Adapter->RxNblPool = NdisAllocateNetBufferListPool (MiniportAdapterHandle, &PoolParams);
  if (Adapter->RxNblPool == NULL) {
    BcmOsLogPrint ("bcmwifi: Init FAIL RxNblPool");
    NdisSt = NDIS_STATUS_RESOURCES;
    goto Fail;
  }

  NtSt = PsCreateSystemThread (&ThreadHandle, THREAD_ALL_ACCESS, NULL, NULL, NULL, BcmIoThread, Adapter);
  if (!NT_SUCCESS (NtSt)) {
    BcmOsLogPrint ("bcmwifi: Init FAIL PsCreateSystemThread 0x%08lx", NtSt);
    NdisSt = NDIS_STATUS_FAILURE;
    goto Fail;
  }
  (void)ObReferenceObjectByHandle (ThreadHandle, SYNCHRONIZE, *PsThreadType, KernelMode,
                                   (PVOID *)&Adapter->IoThreadObj, NULL);
  ZwClose (ThreadHandle);

  BcmOsLogPrint ("bcmwifi: NDIS 6.30 MiniportInitializeEx OK");
  return NDIS_STATUS_SUCCESS;

Fail:
  if (Adapter->RxNblPool != NULL) {
    NdisFreeNetBufferListPool (Adapter->RxNblPool);
  }
  if (Adapter->Hw != NULL) {
    BcmHwDestroy (Adapter->Hw);
  }
  BcmDot11CleanupState (&Adapter->Dot11);
  NdisFreeSpinLock (&Adapter->TxLock);
  NdisFreeMemoryWithTagPriority (MiniportAdapterHandle, Adapter, BCM_NDIS_TAG);
  return NdisSt;
}

VOID
BcmMiniportHaltEx (NDIS_HANDLE MiniportAdapterContext, NDIS_HALT_ACTION HaltAction)
{
  PBCM_ADAPTER Adapter = (PBCM_ADAPTER)MiniportAdapterContext;

  BcmOsLogPrint ("bcmwifi: MiniportHaltEx action=%u", (ULONG)HaltAction);
  if (Adapter == NULL) { return; }

  Adapter->Stopping = TRUE;
  KeSetEvent (&Adapter->StopEvent, 0, FALSE);
  KeSetEvent (&Adapter->IoWakeEvent, 0, FALSE);
  if (Adapter->IoThreadObj != NULL) {
    KeWaitForSingleObject (Adapter->IoThreadObj, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject (Adapter->IoThreadObj);
    Adapter->IoThreadObj = NULL;
  }

  KeWaitForSingleObject (&Adapter->RxZeroEvent, Executive, KernelMode, FALSE, NULL);
  FlushTxQueue (Adapter, NDIS_STATUS_CLOSING);
  if (Adapter->NativeWifi) {
    BcmDot11AbortAllKeyOps (&Adapter->Dot11, Adapter->AdapterHandle, NDIS_STATUS_CLOSING);
  }

  if (Adapter->RxNblPool != NULL) {
    NdisFreeNetBufferListPool (Adapter->RxNblPool);
    Adapter->RxNblPool = NULL;
  }
  if (Adapter->Hw != NULL) {
    BcmHwDestroy (Adapter->Hw);
    Adapter->Hw = NULL;
  }
  BcmDot11CleanupState (&Adapter->Dot11);
  RtlSecureZeroMemory (Adapter->ConfiguredPsk, sizeof (Adapter->ConfiguredPsk));
  NdisFreeSpinLock (&Adapter->TxLock);
  NdisFreeMemoryWithTagPriority (Adapter->AdapterHandle, Adapter, BCM_NDIS_TAG);
}

NDIS_STATUS
BcmMiniportPause (NDIS_HANDLE MiniportAdapterContext, PNDIS_MINIPORT_PAUSE_PARAMETERS PauseParams)
{
  PBCM_ADAPTER Adapter = (PBCM_ADAPTER)MiniportAdapterContext;
  UNREFERENCED_PARAMETER (PauseParams);

  if (Adapter->NativeWifi) { BcmOsLogPrint ("bcmwifi: MiniportPause"); }
  Adapter->Paused = TRUE;
  FlushTxQueue (Adapter, NDIS_STATUS_PAUSED);
  KeWaitForSingleObject (&Adapter->RxZeroEvent, Executive, KernelMode, FALSE, NULL);
  return NDIS_STATUS_SUCCESS;
}

NDIS_STATUS
BcmMiniportRestart (NDIS_HANDLE MiniportAdapterContext, PNDIS_MINIPORT_RESTART_PARAMETERS RestartParams)
{
  PBCM_ADAPTER Adapter = (PBCM_ADAPTER)MiniportAdapterContext;
  UNREFERENCED_PARAMETER (RestartParams);

  if (Adapter->NativeWifi) { BcmOsLogPrint ("bcmwifi: MiniportRestart"); }
  Adapter->Paused = FALSE;
  KeSetEvent (&Adapter->IoWakeEvent, 0, FALSE);
  return NDIS_STATUS_SUCCESS;
}

VOID
BcmMiniportSendNetBufferLists (
  NDIS_HANDLE       MiniportAdapterContext,
  PNET_BUFFER_LIST  NetBufferLists,
  NDIS_PORT_NUMBER  PortNumber,
  ULONG             SendFlags
  )
{
  PBCM_ADAPTER     Adapter = (PBCM_ADAPTER)MiniportAdapterContext;
  PNET_BUFFER_LIST Cur, Next;

  UNREFERENCED_PARAMETER (PortNumber);

  if (Adapter->Paused || Adapter->Stopping ||
      (Adapter->NativeWifi ? !Adapter->Dot11.Associated : !Adapter->LinkUp)) {
    NDIS_STATUS FailSt = Adapter->Paused ? NDIS_STATUS_PAUSED : NDIS_STATUS_MEDIA_DISCONNECTED;
    if (Adapter->NativeWifi) {
      BcmOsLogPrint ("bcmwifi: NATIVE TX REJECT paused=%u stop=%u assoc=%u",
                     Adapter->Paused ? 1u : 0u,
                     Adapter->Stopping ? 1u : 0u,
                     Adapter->Dot11.Associated ? 1u : 0u);
    }
    for (Cur = NetBufferLists; Cur != NULL; Cur = NET_BUFFER_LIST_NEXT_NBL (Cur)) {
      NET_BUFFER_LIST_STATUS (Cur) = FailSt;
    }
    NdisMSendNetBufferListsComplete (Adapter->AdapterHandle,
                                     NetBufferLists,
                                     NDIS_TEST_SEND_AT_DISPATCH_LEVEL (SendFlags) ? NDIS_SEND_COMPLETE_FLAGS_DISPATCH_LEVEL : 0);
    return;
  }

  NdisAcquireSpinLock (&Adapter->TxLock);
  Cur = NetBufferLists;
  while (Cur != NULL) {
    Next = NET_BUFFER_LIST_NEXT_NBL (Cur);
    NET_BUFFER_LIST_NEXT_NBL (Cur) = NULL;
    if (Adapter->TxTail != NULL) {
      NET_BUFFER_LIST_NEXT_NBL (Adapter->TxTail) = Cur;
    } else {
      Adapter->TxHead = Cur;
    }
    Adapter->TxTail = Cur;
    Cur = Next;
  }
  NdisReleaseSpinLock (&Adapter->TxLock);
  KeSetEvent (&Adapter->IoWakeEvent, 0, FALSE);
}

VOID
BcmMiniportReturnNetBufferLists (
  NDIS_HANDLE       MiniportAdapterContext,
  PNET_BUFFER_LIST  NetBufferLists,
  ULONG             ReturnFlags
  )
{
  PBCM_ADAPTER     Adapter = (PBCM_ADAPTER)MiniportAdapterContext;
  PNET_BUFFER_LIST Cur = NetBufferLists;

  UNREFERENCED_PARAMETER (ReturnFlags);

  while (Cur != NULL) {
    PNET_BUFFER_LIST Next = NET_BUFFER_LIST_NEXT_NBL (Cur);
    PBCM_RX_CTX      RxCtx = (PBCM_RX_CTX)NET_BUFFER_LIST_CONTEXT_DATA_START (Cur);
    PMDL             Mdl = RxCtx->Mdl;
    PUCHAR           Buf = RxCtx->Buffer;

    if (Adapter->NativeWifi && (Adapter->Dot11.RxReturnLogCount < 8u)) {
      Adapter->Dot11.RxReturnLogCount++;
      BcmOsLogPrint ("bcmwifi: NATIVE RX RETURN #%lu", Adapter->Dot11.RxReturnLogCount);
    }

    NET_BUFFER_LIST_NEXT_NBL (Cur) = NULL;
    NdisFreeNetBufferList (Cur);
    if (Mdl != NULL) { NdisFreeMdl (Mdl); }
    if (Buf != NULL) { NdisFreeMemoryWithTagPriority (Adapter->AdapterHandle, Buf, BCM_NDIS_TAG); }

    if (InterlockedDecrement (&Adapter->OutstandingRx) == 0) {
      KeSetEvent (&Adapter->RxZeroEvent, 0, FALSE);
    }
    Cur = Next;
  }
}

VOID
BcmMiniportCancelSend (NDIS_HANDLE MiniportAdapterContext, PVOID CancelId)
{
  UNREFERENCED_PARAMETER (MiniportAdapterContext);
  UNREFERENCED_PARAMETER (CancelId);
}

BOOLEAN
BcmMiniportCheckForHangEx (NDIS_HANDLE MiniportAdapterContext)
{
  UNREFERENCED_PARAMETER (MiniportAdapterContext);
  return FALSE;
}

NDIS_STATUS
BcmMiniportResetEx (NDIS_HANDLE MiniportAdapterContext, PBOOLEAN AddressingReset)
{
  UNREFERENCED_PARAMETER (MiniportAdapterContext);
  *AddressingReset = FALSE;
  return NDIS_STATUS_SUCCESS;
}

VOID
BcmMiniportPnPEventNotify (NDIS_HANDLE MiniportAdapterContext, PNET_DEVICE_PNP_EVENT NetDevicePnPEvent)
{
  UNREFERENCED_PARAMETER (MiniportAdapterContext);
  UNREFERENCED_PARAMETER (NetDevicePnPEvent);
}

VOID
BcmMiniportShutdownEx (NDIS_HANDLE MiniportAdapterContext, NDIS_SHUTDOWN_ACTION ShutdownAction)
{
  PBCM_ADAPTER Adapter = (PBCM_ADAPTER)MiniportAdapterContext;
  UNREFERENCED_PARAMETER (ShutdownAction);
  if (Adapter != NULL) {
    Adapter->Stopping = TRUE;
    KeSetEvent (&Adapter->StopEvent, 0, FALSE);
  }
}

VOID
BcmMiniportCancelOidRequest (NDIS_HANDLE MiniportAdapterContext, PVOID RequestId)
{
  UNREFERENCED_PARAMETER (MiniportAdapterContext);
  UNREFERENCED_PARAMETER (RequestId);
}

//
// ---------------------------------------------------------------------------
// OID Request Handler
// ---------------------------------------------------------------------------
//

static NDIS_STATUS
HandleQueryOid (PBCM_ADAPTER Adapter, PNDIS_OID_REQUEST Req)
{
  NDIS_OID Oid      = Req->DATA.QUERY_INFORMATION.Oid;
  PVOID    InfoBuf  = Req->DATA.QUERY_INFORMATION.InformationBuffer;
  ULONG    InfoLen  = Req->DATA.QUERY_INFORMATION.InformationBufferLength;
  PUINT    Written  = &Req->DATA.QUERY_INFORMATION.BytesWritten;
  PUINT    Needed   = &Req->DATA.QUERY_INFORMATION.BytesNeeded;

  ULONG    Val32;
  ULONG64  Val64;
  NDIS_MEDIUM Medium = Adapter->NativeWifi ? NdisMediumNative802_11 : NdisMedium802_3;
  static const CHAR VendorDesc[] = "Broadcom BCM4354 SDIO Wireless Adapter";

  *Written = 0u;
  *Needed  = 0u;

  if (Adapter->NativeWifi &&
      (((Oid & 0xFF000000u) == 0x0D000000u) || ((Oid & 0xFF000000u) == 0x0E000000u))) {
    return BcmDot11HandleQueryOid (&Adapter->Dot11,
                                   Adapter->Hw,
                                   Adapter->CurrentMac,
                                   Adapter->PermanentMac,
                                   Adapter->MulticastList,
                                   Adapter->MulticastCount,
                                   Req);
  }

  switch (Oid) {
    case OID_GEN_SUPPORTED_LIST: {
      const NDIS_OID *List = Adapter->NativeWifi ? gNativeSupportedOids : gSupportedOids;
      ULONG ListSz = Adapter->NativeWifi ? gNativeSupportedOidsSize : sizeof (gSupportedOids);
      *Needed = ListSz;
      if (InfoLen < ListSz) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      RtlCopyMemory (InfoBuf, List, ListSz);
      *Written = ListSz;
      return NDIS_STATUS_SUCCESS;
    }

    case OID_GEN_HARDWARE_STATUS:
      Val32 = NdisHardwareStatusReady;
      break;

    case OID_GEN_MEDIA_SUPPORTED:
    case OID_GEN_MEDIA_IN_USE:
      *Needed = sizeof (Medium);
      if (InfoLen < sizeof (Medium)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      RtlCopyMemory (InfoBuf, &Medium, sizeof (Medium));
      *Written = sizeof (Medium);
      return NDIS_STATUS_SUCCESS;

    case OID_GEN_MAXIMUM_LOOKAHEAD:
    case OID_GEN_CURRENT_LOOKAHEAD:
    case OID_GEN_MAXIMUM_FRAME_SIZE:
      Val32 = Adapter->NativeWifi ? DOT11_MAX_PDU_SIZE : BCM_MAX_MTU;
      break;

    case OID_GEN_MAXIMUM_TOTAL_SIZE:
    case OID_GEN_TRANSMIT_BLOCK_SIZE:
    case OID_GEN_RECEIVE_BLOCK_SIZE:
      Val32 = Adapter->NativeWifi ? DOT11_MAX_PDU_SIZE : BCM_MAX_FRAME_SIZE;
      break;

    case OID_GEN_TRANSMIT_BUFFER_SPACE:
    case OID_GEN_RECEIVE_BUFFER_SPACE:
      Val32 = BCM_MAX_FRAME_SIZE * 16u;
      break;

    case OID_GEN_LINK_SPEED: {
      ULONG64 Spd = Adapter->LinkUp ? (Adapter->LinkSpeed / 100ULL) : (BCM_LINK_DEFAULT_SPEED / 100ULL);
      Val32 = (ULONG)Spd;
      break;
    }

    case OID_GEN_VENDOR_ID:
      Val32 = 0x0014E4u;
      break;

    case OID_GEN_VENDOR_DESCRIPTION:
      *Needed = sizeof (VendorDesc);
      if (InfoLen < sizeof (VendorDesc)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      RtlCopyMemory (InfoBuf, VendorDesc, sizeof (VendorDesc));
      *Written = sizeof (VendorDesc);
      return NDIS_STATUS_SUCCESS;

    case OID_GEN_VENDOR_DRIVER_VERSION:
      Val32 = 0x00010000u;
      break;

    case OID_GEN_DRIVER_VERSION: {
      USHORT Ver16 = ((6u << 8) | 30u); // NDIS 6.30 (0x061E)
      *Needed = sizeof (Ver16);
      if (InfoLen < sizeof (Ver16)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      RtlCopyMemory (InfoBuf, &Ver16, sizeof (Ver16));
      *Written = sizeof (Ver16);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_GEN_CURRENT_PACKET_FILTER:
      Val32 = Adapter->NativeWifi ? Adapter->Dot11.Dot11PacketFilter : Adapter->PacketFilter;
      break;

    case OID_GEN_MAC_OPTIONS:
      Val32 = NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA |
              NDIS_MAC_OPTION_TRANSFERS_NOT_PEND |
              NDIS_MAC_OPTION_NO_LOOPBACK;
      break;

    case OID_GEN_MEDIA_CONNECT_STATUS:
      Val32 = Adapter->LinkUp ? NdisMediaStateConnected : NdisMediaStateDisconnected;
      break;

    case OID_GEN_MAXIMUM_SEND_PACKETS:
      Val32 = 16u;
      break;

    case OID_GEN_LINK_STATE: {
      PNDIS_LINK_STATE Ls = (PNDIS_LINK_STATE)InfoBuf;
      *Needed = sizeof (NDIS_LINK_STATE);
      if (InfoLen < sizeof (NDIS_LINK_STATE)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      RtlZeroMemory (Ls, sizeof (NDIS_LINK_STATE));
      Ls->Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
      Ls->Header.Revision = NDIS_LINK_STATE_REVISION_1;
      Ls->Header.Size     = NDIS_SIZEOF_LINK_STATE_REVISION_1;
      if (Adapter->LinkUp) {
        Ls->MediaConnectState = MediaConnectStateConnected;
        Ls->MediaDuplexState  = MediaDuplexStateFull;
        Ls->XmitLinkSpeed     = Adapter->LinkSpeed;
        Ls->RcvLinkSpeed      = Adapter->LinkSpeed;
      } else {
        Ls->MediaConnectState = MediaConnectStateDisconnected;
        Ls->MediaDuplexState  = MediaDuplexStateUnknown;
        Ls->XmitLinkSpeed     = NDIS_LINK_SPEED_UNKNOWN;
        Ls->RcvLinkSpeed      = NDIS_LINK_SPEED_UNKNOWN;
      }
      Ls->PauseFunctions = NdisPauseFunctionsUnsupported;
      *Written = sizeof (NDIS_LINK_STATE);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_GEN_STATISTICS: {
      PNDIS_STATISTICS_INFO St = (PNDIS_STATISTICS_INFO)InfoBuf;
      *Needed = sizeof (NDIS_STATISTICS_INFO);
      if (InfoLen < sizeof (NDIS_STATISTICS_INFO)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      RtlCopyMemory (St, &Adapter->Stats, sizeof (NDIS_STATISTICS_INFO));
      St->Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
      St->Header.Revision = NDIS_STATISTICS_INFO_REVISION_1;
      St->Header.Size     = NDIS_SIZEOF_STATISTICS_INFO_REVISION_1;
      St->SupportedStatistics = NDIS_STATISTICS_XMIT_OK_SUPPORTED |
                                NDIS_STATISTICS_RCV_OK_SUPPORTED |
                                NDIS_STATISTICS_XMIT_ERROR_SUPPORTED |
                                NDIS_STATISTICS_RCV_ERROR_SUPPORTED |
                                NDIS_STATISTICS_RCV_NO_BUFFER_SUPPORTED |
                                NDIS_STATISTICS_BYTES_RCV_SUPPORTED |
                                NDIS_STATISTICS_BYTES_XMIT_SUPPORTED |
                                NDIS_STATISTICS_GEN_STATISTICS_SUPPORTED;
      *Written = sizeof (NDIS_STATISTICS_INFO);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_GEN_INTERRUPT_MODERATION: {
      PNDIS_INTERRUPT_MODERATION_PARAMETERS Im = (PNDIS_INTERRUPT_MODERATION_PARAMETERS)InfoBuf;
      *Needed = sizeof (NDIS_INTERRUPT_MODERATION_PARAMETERS);
      if (InfoLen < sizeof (NDIS_INTERRUPT_MODERATION_PARAMETERS)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      Im->Header.Type         = NDIS_OBJECT_TYPE_DEFAULT;
      Im->Header.Revision     = NDIS_INTERRUPT_MODERATION_PARAMETERS_REVISION_1;
      Im->Header.Size         = NDIS_SIZEOF_INTERRUPT_MODERATION_PARAMETERS_REVISION_1;
      Im->Flags               = 0u;
      Im->InterruptModeration = NdisInterruptModerationNotSupported;
      *Written = sizeof (NDIS_INTERRUPT_MODERATION_PARAMETERS);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_GEN_XMIT_OK:
      Val64 = Adapter->Stats.ifHCOutUcastPkts + Adapter->Stats.ifHCOutMulticastPkts + Adapter->Stats.ifHCOutBroadcastPkts;
      goto Return64;
    case OID_GEN_RCV_OK:
      Val64 = Adapter->Stats.ifHCInUcastPkts + Adapter->Stats.ifHCInMulticastPkts + Adapter->Stats.ifHCInBroadcastPkts;
      goto Return64;
    case OID_GEN_XMIT_ERROR:
      Val64 = Adapter->Stats.ifOutErrors;
      goto Return64;
    case OID_GEN_RCV_ERROR:
      Val64 = Adapter->Stats.ifInErrors;
      goto Return64;
    case OID_GEN_RCV_NO_BUFFER:
      Val64 = Adapter->Stats.ifInDiscards;
      goto Return64;

    case OID_802_3_PERMANENT_ADDRESS:
      *Needed = 6u;
      if (InfoLen < 6u) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      RtlCopyMemory (InfoBuf, Adapter->PermanentMac, 6u);
      *Written = 6u;
      return NDIS_STATUS_SUCCESS;

    case OID_802_3_CURRENT_ADDRESS:
      *Needed = 6u;
      if (InfoLen < 6u) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      RtlCopyMemory (InfoBuf, Adapter->CurrentMac, 6u);
      *Written = 6u;
      return NDIS_STATUS_SUCCESS;

    case OID_802_3_MAXIMUM_LIST_SIZE:
      Val32 = BCM_MAX_MCAST_LIST;
      break;

    case OID_802_3_RCV_ERROR_ALIGNMENT:
    case OID_802_3_XMIT_ONE_COLLISION:
    case OID_802_3_XMIT_MORE_COLLISIONS:
      Val32 = 0u;
      break;

    case OID_PNP_CAPABILITIES:
    case OID_PNP_QUERY_POWER:
      return NDIS_STATUS_SUCCESS;

    default:
      return NDIS_STATUS_NOT_SUPPORTED;
  }

  *Needed = sizeof (Val32);
  if (InfoLen < sizeof (Val32)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
  RtlCopyMemory (InfoBuf, &Val32, sizeof (Val32));
  *Written = sizeof (Val32);
  return NDIS_STATUS_SUCCESS;

Return64:
  if (InfoLen >= sizeof (Val64)) {
    RtlCopyMemory (InfoBuf, &Val64, sizeof (Val64));
    *Written = sizeof (Val64);
    *Needed  = sizeof (Val64);
    return NDIS_STATUS_SUCCESS;
  }
  if (InfoLen >= sizeof (ULONG)) {
    Val32 = (ULONG)Val64;
    RtlCopyMemory (InfoBuf, &Val32, sizeof (Val32));
    *Written = sizeof (Val32);
    *Needed  = sizeof (Val64);
    return NDIS_STATUS_SUCCESS;
  }
  *Needed = sizeof (Val64);
  return NDIS_STATUS_BUFFER_TOO_SHORT;
}

static NDIS_STATUS
HandleSetOid (PBCM_ADAPTER Adapter, PNDIS_OID_REQUEST Req)
{
  NDIS_OID Oid     = Req->DATA.SET_INFORMATION.Oid;
  PVOID    InfoBuf = Req->DATA.SET_INFORMATION.InformationBuffer;
  ULONG    InfoLen = Req->DATA.SET_INFORMATION.InformationBufferLength;
  PUINT    Read    = &Req->DATA.SET_INFORMATION.BytesRead;
  PUINT    Needed  = &Req->DATA.SET_INFORMATION.BytesNeeded;

  *Read   = 0u;
  *Needed = 0u;

  if (Adapter->NativeWifi &&
      (((Oid & 0xFF000000u) == 0x0D000000u) || ((Oid & 0xFF000000u) == 0x0E000000u))) {
    return BcmDot11HandleSetOid (&Adapter->Dot11,
                                 Adapter->Hw,
                                 Adapter->MulticastList,
                                 &Adapter->MulticastCount,
                                 BCM_MAX_MCAST_LIST,
                                 &Adapter->IoWakeEvent,
                                 Req);
  }

  switch (Oid) {
    case OID_GEN_CURRENT_PACKET_FILTER:
      *Needed = sizeof (ULONG);
      if (InfoLen < sizeof (ULONG)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      if (Adapter->NativeWifi) {
        Adapter->Dot11.Dot11PacketFilter = *(const ULONG *)InfoBuf;
        BcmOsLogPrint ("bcmwifi: GEN PACKET_FILTER=0x%08lx", Adapter->Dot11.Dot11PacketFilter);
      } else {
        Adapter->PacketFilter = *(const ULONG *)InfoBuf;
      }
      *Read = sizeof (ULONG);
      return NDIS_STATUS_SUCCESS;

    case OID_GEN_CURRENT_LOOKAHEAD:
      *Needed = sizeof (ULONG);
      if (InfoLen < sizeof (ULONG)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      *Read = sizeof (ULONG);
      return NDIS_STATUS_SUCCESS;

    case OID_802_3_MULTICAST_LIST: {
      ULONG Count;
      if ((InfoLen % 6u) != 0u) { return NDIS_STATUS_INVALID_LENGTH; }
      Count = InfoLen / 6u;
      if (Count > BCM_MAX_MCAST_LIST) { return NDIS_STATUS_MULTICAST_FULL; }
      if (Count > 0u) {
        RtlCopyMemory (Adapter->MulticastList, InfoBuf, Count * 6u);
      }
      Adapter->MulticastCount = Count;
      *Read = InfoLen;
      return NDIS_STATUS_SUCCESS;
    }

    case OID_PNP_SET_POWER:
      *Read = InfoLen;
      return NDIS_STATUS_SUCCESS;

    default:
      return NDIS_STATUS_NOT_SUPPORTED;
  }
}

NDIS_STATUS
BcmMiniportOidRequest (NDIS_HANDLE MiniportAdapterContext, PNDIS_OID_REQUEST OidRequest)
{
  PBCM_ADAPTER Adapter = (PBCM_ADAPTER)MiniportAdapterContext;
  NDIS_STATUS  St;
  NDIS_OID     Oid = 0u;
  BOOLEAN      IsSet = FALSE;

  switch (OidRequest->RequestType) {
    case NdisRequestQueryInformation:
    case NdisRequestQueryStatistics:
      Oid = OidRequest->DATA.QUERY_INFORMATION.Oid;
      St  = HandleQueryOid (Adapter, OidRequest);
      break;
    case NdisRequestSetInformation:
      Oid   = OidRequest->DATA.SET_INFORMATION.Oid;
      IsSet = TRUE;
      St    = HandleSetOid (Adapter, OidRequest);
      break;
    case NdisRequestMethod:
      if (Adapter->NativeWifi) {
        return BcmDot11HandleMethodOid (&Adapter->Dot11, Adapter->Hw, &Adapter->IoWakeEvent, OidRequest);
      }
      return NDIS_STATUS_NOT_SUPPORTED;
    default:
      return NDIS_STATUS_NOT_SUPPORTED;
  }

  if (Adapter->NativeWifi &&
      ((Oid & 0xFF000000u) != 0x0D000000u) &&
      ((Oid & 0xFF000000u) != 0x0E000000u) &&
      (Adapter->Dot11.GenOidTraceCount < 24u)) {
    Adapter->Dot11.GenOidTraceCount++;
    BcmOsLogPrint ("bcmwifi: GEN %c #%lu OID=0x%08lx -> 0x%08lx",
                   IsSet ? 'S' : 'Q',
                   Adapter->Dot11.GenOidTraceCount,
                   Oid,
                   St);
  }
  return St;
}

NDIS_STATUS
BcmMiniportSetOptions (NDIS_HANDLE NdisDriverHandle, NDIS_HANDLE DriverContext)
{
  UNREFERENCED_PARAMETER (NdisDriverHandle);
  UNREFERENCED_PARAMETER (DriverContext);
  BcmOsLogPrint ("bcmwifi: MiniportSetOptions called");
  return NDIS_STATUS_SUCCESS;
}

VOID
BcmMiniportUnload (PDRIVER_OBJECT DriverObject)
{
  UNREFERENCED_PARAMETER (DriverObject);
  BcmOsLogPrint ("bcmwifi: MiniportUnload");
  if (gMiniportDriverHandle != NULL) {
    NdisMDeregisterMiniportDriver (gMiniportDriverHandle);
    gMiniportDriverHandle = NULL;
  }
}

NTSTATUS
DriverEntry (PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
  NDIS_MINIPORT_DRIVER_CHARACTERISTICS Chars;
  NDIS_STATUS Status;

  BcmOsLogInit ();
  BcmOsLogPrint ("bcmwifi: DriverEntry (J5c NDIS 6.30)");

  RtlZeroMemory (&Chars, sizeof (Chars));
  Chars.Header.Type                  = NDIS_OBJECT_TYPE_MINIPORT_DRIVER_CHARACTERISTICS;
  Chars.Header.Revision              = NDIS_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_2;
  Chars.Header.Size                  = NDIS_SIZEOF_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_2;
  Chars.MajorNdisVersion             = 6u;
  Chars.MinorNdisVersion             = 30u;
  Chars.MajorDriverVersion           = 1u;
  Chars.MinorDriverVersion           = 1u;
  Chars.SetOptionsHandler            = BcmMiniportSetOptions;
  Chars.InitializeHandlerEx          = BcmMiniportInitializeEx;
  Chars.HaltHandlerEx                = BcmMiniportHaltEx;
  Chars.UnloadHandler                = BcmMiniportUnload;
  Chars.PauseHandler                 = BcmMiniportPause;
  Chars.RestartHandler               = BcmMiniportRestart;
  Chars.OidRequestHandler            = BcmMiniportOidRequest;
  Chars.SendNetBufferListsHandler    = BcmMiniportSendNetBufferLists;
  Chars.ReturnNetBufferListsHandler  = BcmMiniportReturnNetBufferLists;
  Chars.CancelSendHandler            = BcmMiniportCancelSend;
  Chars.CheckForHangHandlerEx        = BcmMiniportCheckForHangEx;
  Chars.ResetHandlerEx               = BcmMiniportResetEx;
  Chars.DevicePnPEventNotifyHandler  = BcmMiniportPnPEventNotify;
  Chars.ShutdownHandlerEx            = BcmMiniportShutdownEx;
  Chars.CancelOidRequestHandler      = BcmMiniportCancelOidRequest;

  Status = NdisMRegisterMiniportDriver (DriverObject, RegistryPath, NULL, &Chars, &gMiniportDriverHandle);
  BcmOsLogPrint ("bcmwifi: NdisMRegisterMiniportDriver -> 0x%08lx", Status);
  return Status;
}
