/** @file
  bcmwifi_dot11 — Couche Native 802.11 ExtSTA (NDIS 6.30, NdisMediumNative802_11)
  pour Broadcom BCM4354 (Windows RT 8.1 / nwifi.sys / wlansvc).

  Jalon J5a : attributs Native 802.11 + ExtSTA, MIB station minimale,
  OID_DOT11_SCAN_REQUEST -> escan, OID_DOT11_ENUM_BSS_LIST, NDIS_STATUS_DOT11_SCAN_CONFIRM.

  Doit etre inclus APRES <ndis.h> (qui fournit <windot11.h>).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef BCMWIFI_DOT11_H_
#define BCMWIFI_DOT11_H_

#include "bcmwifi_hw.h"

#ifndef IF_TYPE_IEEE80211
#define IF_TYPE_IEEE80211  71u
#endif

#define BCM_DOT11_NUM_PHYS         2u
#define BCM_DOT11_MAX_TX_BUFFERS   64u
#define BCM_DOT11_MAX_RX_BUFFERS   64u
#define BCM_DOT11_MAX_KEY_OPS      8u
#define BCM_DOT11_MAX_MCAST_ALGOS  4u
#define BCM_DOT11_MAX_EXEMPTIONS   8u
#define BCM_DOT11_MAX_EXTRA_IES    256u
#define BCM_DOT11_MAX_PENDING_EAPOL 4u
#define BCM_DOT11_MAX_EAPOL_BYTES   512u

typedef struct _BCM_DOT11_KEY_OP {
  ULONG              Index;
  ULONG              BcmAlgo;     // CRYPTO_ALGO_* (bcm4354_j3.h)
  ULONG              BcmFlags;    // 0 ou WL_PRIMARY_KEY
  BOOLEAN            IsDelete;
  BOOLEAN            HasPeerMac;
  UCHAR              PeerMac[6];
  ULONG              KeyLen;
  UCHAR              KeyData[32];
  BOOLEAN            HasRxIv;
  UCHAR              RxIv[6];
  PNDIS_OID_REQUEST  PendingReq;  // complete sur BcmIoThread via NdisMOidRequestComplete
} BCM_DOT11_KEY_OP, *PBCM_DOT11_KEY_OP;

typedef struct _BCM_DOT11_STATE {
  ULONG                   CurrentOpMode;
  ULONG                   CurrentPhyId;
  ULONG                   DesiredPhyIds[4];
  ULONG                   DesiredPhyCount;
  BOOLEAN                 NicPowerState;
  BOOLEAN                 HardwarePhyState;

  ULONG                   AutoConfigEnabled;
  DOT11_BSS_TYPE          DesiredBssType;
  DOT11_SSID              DesiredSsid;
  UCHAR                   DesiredBssid[6];
  BOOLEAN                 HasDesiredBssid;

  DOT11_AUTH_ALGORITHM    EnabledAuth;
  DOT11_CIPHER_ALGORITHM  EnabledUnicastCipher;
  DOT11_CIPHER_ALGORITHM  EnabledMulticastCipher;
  DOT11_CIPHER_ALGORITHM  EnabledMulticastCiphers[BCM_DOT11_MAX_MCAST_ALGOS];
  ULONG                   EnabledMulticastCount;
  DOT11_PRIVACY_EXEMPTION PrivacyExemptions[BCM_DOT11_MAX_EXEMPTIONS];
  ULONG                   PrivacyExemptionCount;
  UCHAR                   ExtraAssocIes[BCM_DOT11_MAX_EXTRA_IES];
  ULONG                   ExtraAssocIesLen;

  BOOLEAN                 ExcludeUnencrypted;
  BOOLEAN                 UnicastUseGroup;
  BOOLEAN                 HiddenNetwork;
  BOOLEAN                 SafeMode;
  BOOLEAN                 SafeModeHt;
  BOOLEAN                 MediaStreaming;

  ULONG                   PowerMgmtLevel;
  ULONG                   UnreachableThreshold;
  ULONG                   DefaultKeyId;
  ULONG                   CurrentChannel;
  ULONG                   RtsThreshold;
  ULONG                   FragThreshold;
  ULONG                   Dot11PacketFilter;

  volatile LONG           ScanRequested;
  UCHAR                   ScanSsid[32];
  ULONG                   ScanSsidLen;
  PVOID                   ScanRequestId;

  volatile LONG           ConnectRequested;
  volatile LONG           DisconnectRequested;
  volatile LONG           ResetHwRequested;

  BOOLEAN                 Connecting;
  BOOLEAN                 AssocStartIndicated;
  BOOLEAN                 Associated;
  BOOLEAN                 PortAuthorized;
  ULONGLONG               ConnectStartMs;
  ULONGLONG               LastRssiPollMs;

  UCHAR                   ActiveBssid[6];
  ULONG                   CurrentFreqMhz;
  LONG                    CurrentRssi;
  ULONG                   CurrentLinkQuality;
  UCHAR                   CurrentDataRate;
  USHORT                  AssocCapability;
  LARGE_INTEGER           AssocUpTime;
  DOT11_CIPHER_ALGORITHM  ActiveMulticastCipher;
  USHORT                  RxSeqNum;
  UCHAR                   LastWpaIe[280];
  ULONG                   LastWpaIeLen;

  KSPIN_LOCK              KeyOpLock;
  BCM_DOT11_KEY_OP        KeyOps[BCM_DOT11_MAX_KEY_OPS];
  ULONG                   KeyOpHead;
  ULONG                   KeyOpTail;
  ULONG                   KeyOpCount;

  ULONG                   OidTraceCount;
  ULONG                   GenOidTraceCount;
  ULONG                   RxReturnLogCount;
  ULONG                   TxTraceCount;

  UCHAR                   PendingEapolRx[BCM_DOT11_MAX_PENDING_EAPOL][BCM_DOT11_MAX_EAPOL_BYTES];
  ULONG                   PendingEapolLen[BCM_DOT11_MAX_PENDING_EAPOL];
  ULONG                   PendingEapolCount;

  BCM_BSS_ENTRY           *BssSnapshot;
} BCM_DOT11_STATE, *PBCM_DOT11_STATE;

extern NDIS_OID gNativeSupportedOids[];
extern ULONG    gNativeSupportedOidsSize;

BOOLEAN
BcmDot11InitState (
  PBCM_DOT11_STATE  St
  );

VOID
BcmDot11CleanupState (
  PBCM_DOT11_STATE  St
  );

NDIS_STATUS
BcmDot11SetNativeAttributes (
  NDIS_HANDLE  MiniportAdapterHandle
  );

NDIS_STATUS
BcmDot11HandleQueryOid (
  PBCM_DOT11_STATE  St,
  PBCM_HW_CTX       Hw,
  const UCHAR       CurrentMac[6],
  const UCHAR       PermanentMac[6],
  const UCHAR       McastList[][6],
  ULONG             McastCount,
  PNDIS_OID_REQUEST Req
  );

NDIS_STATUS
BcmDot11HandleSetOid (
  PBCM_DOT11_STATE  St,
  PBCM_HW_CTX       Hw,
  UCHAR             McastList[][6],
  PULONG            McastCount,
  ULONG             MaxMcastList,
  KEVENT            *IoWakeEvent,
  PNDIS_OID_REQUEST Req
  );

NDIS_STATUS
BcmDot11HandleMethodOid (
  PBCM_DOT11_STATE  St,
  PBCM_HW_CTX       Hw,
  KEVENT            *IoWakeEvent,
  PNDIS_OID_REQUEST Req
  );

BOOLEAN
BcmDot11PopKeyOp (
  PBCM_DOT11_STATE   St,
  PBCM_DOT11_KEY_OP  OutOp
  );

VOID
BcmDot11AbortAllKeyOps (
  PBCM_DOT11_STATE  St,
  NDIS_HANDLE       AdapterHandle,
  NDIS_STATUS       AbortStatus
  );

DOT11_CIPHER_ALGORITHM
BcmDot11DetectGroupCipherFromIes (
  const UCHAR  *Ies,
  ULONG        IeLen
  );

VOID
BcmDot11BuildWsecAndWpaIe (
  const BCM_DOT11_STATE   *St,
  const BCM_BSS_ENTRY     *BssOpt,
  PULONG                  OutWsec,
  PULONG                  OutWpaAuth,
  DOT11_CIPHER_ALGORITHM  *OutEffMcast,
  UCHAR                   *OutWpaIe,
  ULONG                   OutCap,
  PULONG                  OutWpaIeLen
  );

VOID
BcmDot11IndicateScanConfirm (
  NDIS_HANDLE  MiniportAdapterHandle,
  NDIS_STATUS  ScanStatus,
  PVOID        RequestId
  );

VOID
BcmDot11IndicateConnectionStart (
  NDIS_HANDLE     MiniportAdapterHandle,
  DOT11_BSS_TYPE  BssType
  );

VOID
BcmDot11IndicateAssociationStart (
  NDIS_HANDLE       MiniportAdapterHandle,
  const UCHAR       Bssid[6],
  const DOT11_SSID  *Ssid
  );

VOID
BcmDot11IndicateAssociationCompletion (
  NDIS_HANDLE              MiniportAdapterHandle,
  const BCM_DOT11_STATE    *St,
  const UCHAR              Bssid[6],
  DOT11_ASSOC_STATUS       AssocStatus,
  BOOLEAN                  IsRoam,
  const BCM_HW_ASSOC_INFO  *AssocInfoOpt,
  const UCHAR              *FallbackWpaIe,
  ULONG                    FallbackWpaIeLen
  );

VOID
BcmDot11IndicateConnectionCompletion (
  NDIS_HANDLE         MiniportAdapterHandle,
  DOT11_ASSOC_STATUS  ConnStatus
  );

VOID
BcmDot11IndicateLinkQuality (
  NDIS_HANDLE  MiniportAdapterHandle,
  const UCHAR  Bssid[6],
  UCHAR        LinkQuality
  );

VOID
BcmDot11IndicateDisassociation (
  NDIS_HANDLE         MiniportAdapterHandle,
  const UCHAR         Bssid[6],
  DOT11_ASSOC_STATUS  Reason
  );

VOID
BcmDot11IndicateRoamingStart (
  NDIS_HANDLE         MiniportAdapterHandle,
  DOT11_ASSOC_STATUS  Reason
  );

VOID
BcmDot11IndicateRoamingCompletion (
  NDIS_HANDLE         MiniportAdapterHandle,
  DOT11_ASSOC_STATUS  Status
  );

#endif // BCMWIFI_DOT11_H_
