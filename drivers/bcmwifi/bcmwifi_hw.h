/** @file
  Interface materielle interne BCM4354 (SDIO dw_mmc1 + SDPCM/BCDC + WPA2)
  entre la couche bus (bcmwifi_hw.c, ntddk.h) et le miniport NDIS 6.30
  (bcmwifi.c, ndis.h) afin d'eviter tout conflit d'en-tetes ntddk.h / ndis.h.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef BCMWIFI_HW_H_
#define BCMWIFI_HW_H_

typedef struct _BCM_HW_CTX *PBCM_HW_CTX;

#define BCM_BSS_MAX_IES      512u
#define BCM_BSS_MAX_ENTRIES  32u
#define BCM_ASSOC_MAX_IES    512u

typedef struct _BCM_BSS_ENTRY {
  UCHAR      Bssid[6];
  UCHAR      Ssid[32];
  ULONG      SsidLen;
  ULONG      Channel;
  BOOLEAN    Is5G;
  ULONG      FreqMhz;
  LONG       Rssi;
  ULONG      LinkQuality;
  USHORT     BeaconPeriod;
  USHORT     Capability;
  ULONGLONG  HostTimestamp;
  ULONG      IeLen;
  UCHAR      Ies[BCM_BSS_MAX_IES];
} BCM_BSS_ENTRY, *PBCM_BSS_ENTRY;

typedef enum _BCM_HW_NATIVE_EV_TYPE {
  BcmHwEvNone      = 0,
  BcmHwEvAssocOk   = 1,
  BcmHwEvAssocFail = 2,
  BcmHwEvDisassoc  = 3,
  BcmHwEvRoam      = 4
} BCM_HW_NATIVE_EV_TYPE;

typedef struct _BCM_HW_NATIVE_EVENT {
  BCM_HW_NATIVE_EV_TYPE  Type;
  UCHAR                  Bssid[6];
  ULONG                  Status;
  ULONG                  Reason;
} BCM_HW_NATIVE_EVENT;

typedef struct _BCM_HW_ASSOC_INFO {
  UCHAR      Bssid[6];
  ULONG      LinkSpeedBps;
  LONG       Rssi;
  ULONG      LinkQuality;
  ULONG      Channel;
  BOOLEAN    Is5G;
  ULONG      FreqMhz;
  USHORT     BeaconPeriod;
  USHORT     Capability;
  ULONGLONG  HostTimestamp;
  BOOLEAN    IsReassoc;
  ULONG      ReqIeLen;
  UCHAR      ReqIes[BCM_ASSOC_MAX_IES];
  ULONG      RespIeLen;
  UCHAR      RespIes[BCM_ASSOC_MAX_IES];
  ULONG      BeaconIeLen;
  UCHAR      BeaconIes[BCM_BSS_MAX_IES];
} BCM_HW_ASSOC_INFO, *PBCM_HW_ASSOC_INFO;

typedef VOID (*PFN_BCM_RX_ETH) (
  PVOID        MiniportCtx,
  const UCHAR  *EthFrame,
  ULONG        EthLen
  );

typedef VOID (*PFN_BCM_LINK_EVENT) (
  PVOID        MiniportCtx,
  BOOLEAN      LinkUp,
  ULONG        LinkSpeedBps,
  const UCHAR  *Bssid
  );

typedef VOID (*PFN_BCM_SCAN_COMPLETE) (
  PVOID        MiniportCtx,
  NTSTATUS     ScanStatus
  );

typedef VOID (*PFN_BCM_NATIVE_EVENT) (
  PVOID                      MiniportCtx,
  const BCM_HW_NATIVE_EVENT  *Ev
  );

typedef struct _BCM_HW_CALLBACKS {
  PFN_BCM_RX_ETH         OnRxEthFrame;
  PFN_BCM_LINK_EVENT     OnLinkEvent;
  PFN_BCM_SCAN_COMPLETE  OnScanComplete;
  PFN_BCM_NATIVE_EVENT   OnNativeEvent;
} BCM_HW_CALLBACKS, *PBCM_HW_CALLBACKS;

//
// Demarrage complet J1c + J2c + J3 init (WLC_UP, country FR, cur_etheraddr).
// OverrideMac est optionnel (NULL si lecture NVRAM par defaut).
// Applique si besoin le delai de 20 s post-boot (partage HSI2C3 avec rmi4hid).
//
NTSTATUS
BcmHwCreateAndStart (
  PHYSICAL_ADDRESS       DwmciPhys,
  ULONG                  DwmciSize,
  const UCHAR            *OverrideMac,
  PVOID                  MiniportCtx,
  const BCM_HW_CALLBACKS *Callbacks,
  PBCM_HW_CTX            *OutHw,
  UCHAR                  OutMac[6]
  );

VOID
BcmHwDestroy (
  PBCM_HW_CTX  Hw
  );

//
// Association WPA2-PSK (PskLen > 0, supplicant hote) ou reseau ouvert (PskLen == 0).
//
NTSTATUS
BcmHwConnect (
  PBCM_HW_CTX  Hw,
  const CHAR   *Ssid,
  ULONG        SsidLen,
  const CHAR   *Psk,
  ULONG        PskLen,
  BOOLEAN      AllowTkipGroup
  );

NTSTATUS
BcmHwDisconnect (
  PBCM_HW_CTX  Hw
  );

//
// Emission d'une trame Ethernet 802.3 sur le canal SDPCM 2 (en-tete BCDC 4 B).
//
NTSTATUS
BcmHwTxEthFrame (
  PBCM_HW_CTX  Hw,
  const UCHAR  *EthFrame,
  ULONG        EthLen
  );

//
// Drainage des trames RX F2 (canal 2 data 802.3 + canal 1 evenements LINK/PSK_SUP).
//
ULONG
BcmHwPollRx (
  PBCM_HW_CTX  Hw,
  ULONG        MaxFrames
  );

VOID
BcmHwGetAssocState (
  PBCM_HW_CTX  Hw,
  PBOOLEAN     OutLinkUp,
  PBOOLEAN     OutNeedTkipRetry,
  PULONG       OutLinkSpeedBps
  );

//
// Scan actif J5a (iovar "escan") + cache BSS thread-safe pour OID_DOT11_ENUM_BSS_LIST.
//
NTSTATUS
BcmHwStartScan (
  PBCM_HW_CTX  Hw,
  const UCHAR  *OptSsid,
  ULONG        OptSsidLen
  );

VOID
BcmHwFlushBssList (
  PBCM_HW_CTX  Hw
  );

ULONG
BcmHwSnapshotBssList (
  PBCM_HW_CTX    Hw,
  BCM_BSS_ENTRY  *OutEntries,
  ULONG          MaxEntries
  );

//
// Connexion & cles J5b (mode Native 802.11 ExtSTA, sans supplicant hote J4b).
//
VOID
BcmHwSetNativeMode (
  PBCM_HW_CTX  Hw,
  BOOLEAN      NativeMode
  );

VOID
BcmHwDrainNativeEvents (
  PBCM_HW_CTX  Hw
  );

BOOLEAN
BcmHwFindBestBss (
  PBCM_HW_CTX    Hw,
  const UCHAR    *Ssid,
  ULONG          SsidLen,
  const UCHAR    *OptBssid,
  BCM_BSS_ENTRY  *OutEntry
  );

NTSTATUS
BcmHwNativeConnect (
  PBCM_HW_CTX  Hw,
  const UCHAR  *Ssid,
  ULONG        SsidLen,
  ULONG        Wsec,
  ULONG        WpaAuth,
  const UCHAR  *WpaIe,
  ULONG        WpaIeLen
  );

NTSTATUS
BcmHwNativeDisconnect (
  PBCM_HW_CTX  Hw
  );

NTSTATUS
BcmHwNativeSetKey (
  PBCM_HW_CTX  Hw,
  ULONG        Index,
  ULONG        Algo,
  ULONG        Flags,
  BOOLEAN      IsDelete,
  const UCHAR  *KeyBytes,
  ULONG        KeyLen,
  const UCHAR  *EaOpt,
  const UCHAR  *RxIv6Opt
  );

NTSTATUS
BcmHwNativeQueryAssocInfo (
  PBCM_HW_CTX        Hw,
  BCM_HW_ASSOC_INFO  *OutInfo
  );

NTSTATUS
BcmHwQueryRssi (
  PBCM_HW_CTX  Hw,
  PLONG        OutRssi,
  PULONG       OutLinkQuality
  );

//
// Log partage vers 0x9E090000 (defini dans bcmwifi_hw.c).
//
VOID
BcmOsLogInit (
  VOID
  );

VOID
BcmOsLogPrint (
  const CHAR  *Fmt,
  ...
  );

#endif // BCMWIFI_HW_H_
