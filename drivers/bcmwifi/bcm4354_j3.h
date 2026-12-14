/** @file
  SDPCM, BCDC, FWIL & E-Scan wire constants and structures for BCM4354 Milestone J3.

  References:
    - Linux mainline drivers/net/wireless/broadcom/brcm80211/brcmfmac/
      {sdio.h, sdio.c, bcdc.c, fwil.h, fwil_types.h, fweh.h, cfg80211.h}

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef __BCM4354_J3_H__
#define __BCM4354_J3_H__

#include <ntddk.h>

//
// SDIO Device Core interrupts & frame control (brcmfmac/sdio.c)
//
#define SDIO_REG_HOSTINTMASK         0x0024u
#define I_HMB_FC_STATE               (1u << 4)
#define I_HMB_FC_CHANGE              (1u << 5)
#define I_HMB_FRAME_IND              (1u << 6)
#define I_HMB_HOST_INT               (1u << 7)
#define I_HMB_SW_MASK                (I_HMB_FC_STATE | I_HMB_FC_CHANGE | I_HMB_FRAME_IND | I_HMB_HOST_INT)

#define SFC_RF_TERM                  (1u << 0)  // SBSDIO_FUNC1_FRAMECTRL RX frame terminate

//
// SDPCM framing (4B HW tag + 8B SW header)
//
#define SDPCM_HWHDR_LEN              4u
#define SDPCM_SWHDR_LEN              8u
#define SDPCM_HDRLEN                 (SDPCM_HWHDR_LEN + SDPCM_SWHDR_LEN)
#define BRCMF_FIRSTREAD              64u

#define SDPCM_CONTROL_CHANNEL        0u
#define SDPCM_EVENT_CHANNEL          1u
#define SDPCM_DATA_CHANNEL           2u
#define SDPCM_GLOM_CHANNEL           3u

#define SDPCM_CHANNEL_MASK           0x0Fu
#define SDPCM_GLOM_DESC_LEN          4u

//
// BCDC protocol headers (brcmfmac/bcdc.c)
//
#define BCDC_DCMD_ERROR              0x01u
#define BCDC_DCMD_SET                0x02u
#define BCDC_DCMD_IF_MASK            0xF000u
#define BCDC_DCMD_IF_SHIFT           12u
#define BCDC_DCMD_ID_MASK            0xFFFF0000u
#define BCDC_DCMD_ID_SHIFT           16u

#pragma pack(push, 1)
typedef struct _BCMF_BCDC_DCMD {
  ULONG  Cmd;
  ULONG  Len;
  ULONG  Flags;
  ULONG  Status;
} BCMF_BCDC_DCMD;

typedef struct _BCMF_BCDC_HEADER {
  UCHAR  Flags;
  UCHAR  Priority;
  UCHAR  Flags2;
  UCHAR  DataOffset;  // in 32-bit words following this 4B header
} BCMF_BCDC_HEADER;
#pragma pack(pop)

C_ASSERT (sizeof (BCMF_BCDC_DCMD) == 16u);
C_ASSERT (sizeof (BCMF_BCDC_HEADER) == 4u);

//
// FWIL command numbers & firmware events (fwil.h, fweh.h, wlioctl_defs.h)
//
#define BRCMF_C_GET_VERSION          1u
#define BRCMF_C_UP                   2u
#define BRCMF_C_DOWN                 3u
#define BRCMF_C_GET_RATE             12u
#define BRCMF_C_SET_INFRA            20u
#define BRCMF_C_SET_AUTH             22u
#define BRCMF_C_GET_BSSID            23u
#define BRCMF_C_SET_SSID             26u
#define BRCMF_C_DISASSOC             52u
#define BRCMF_C_SET_KEY              45u
#define BRCMF_C_SET_PM               86u
#define BRCMF_C_GET_RSSI             127u
#define BRCMF_C_SET_WSEC             134u
#define BRCMF_C_SET_WPA_AUTH         165u
#define BRCMF_C_GET_VAR              262u
#define BRCMF_C_SET_VAR              263u
#define BRCMF_C_SET_WSEC_PMK         268u

//
// BCDC data-channel flags (bcmcdc.h)
//
#define BCDC_PROTO_VER               2u
#define BCDC_FLAG_VER_SHIFT          4u
#define BCDC_FLAG_VER_MASK           0xF0u
#define BCDC_FLAG_SUM_GOOD           0x04u
#define BCDC_FLAG_EVENT_MSG          0x08u
#define BCDC_FLAG2_IF_MASK           0x0Fu

//
// WPA2-PSK security constants (wlioctl_defs.h, wlioctl.h)
//
#define AES_ENABLED                  0x0004u
#define TKIP_ENABLED                 0x0002u
#define WEP_ENABLED                  0x0001u
#define WPA_AUTH_DISABLED            0x0000u
#define WPA_AUTH_UNSPECIFIED         0x0002u
#define WPA_AUTH_PSK                 0x0004u
#define WPA2_AUTH_UNSPECIFIED        0x0040u
#define WPA2_AUTH_PSK                0x0080u
#define WSEC_MIN_PSK_LEN             8u
#define WSEC_MAX_PSK_LEN             64u
#define WSEC_PASSPHRASE              0x0001u

#pragma pack(push, 1)
typedef struct _BCMF_WSEC_PMK {
  USHORT  KeyLen;
  USHORT  Flags;
  UCHAR   Key[WSEC_MAX_PSK_LEN];
} BCMF_WSEC_PMK;
#pragma pack(pop)

C_ASSERT (sizeof (BCMF_WSEC_PMK) == 68u);

#define CRYPTO_ALGO_OFF              0u
#define CRYPTO_ALGO_WEP1             1u
#define CRYPTO_ALGO_TKIP             2u
#define CRYPTO_ALGO_WEP128           3u
#define CRYPTO_ALGO_AES_CCM          4u
#define WL_PRIMARY_KEY               (1u << 1)
#define DOT11_MAX_KEY_SIZE           32u
#define WLC_ASSOC_REQ_IS_REASSOC     0x01u

typedef struct _BCMF_WSEC_KEY {
  ULONG  Index;
  ULONG  Len;
  UCHAR  Data[DOT11_MAX_KEY_SIZE];
  ULONG  Pad1[18];
  ULONG  Algo;
  ULONG  Flags;
  ULONG  Pad2[2];
  LONG   Pad3;
  LONG   IvInitialized;
  LONG   Pad4;
  struct {
    ULONG   Hi;
    USHORT  Lo;
  } RxIv;
  ULONG  Pad5[2];
  UCHAR  Ea[6];
} BCMF_WSEC_KEY;

C_ASSERT (FIELD_OFFSET (BCMF_WSEC_KEY, Algo) == 112u);
C_ASSERT (FIELD_OFFSET (BCMF_WSEC_KEY, IvInitialized) == 132u);
C_ASSERT (FIELD_OFFSET (BCMF_WSEC_KEY, RxIv) == 140u);
C_ASSERT (FIELD_OFFSET (BCMF_WSEC_KEY, Ea) == 156u);
C_ASSERT (sizeof (BCMF_WSEC_KEY) == 164u);

typedef struct _BCMF_ASSOC_INFO_HDR {
  ULONG  ReqLen;
  ULONG  RespLen;
  ULONG  Flags;
} BCMF_ASSOC_INFO_HDR;

C_ASSERT (sizeof (BCMF_ASSOC_INFO_HDR) == 12u);

//
// Event IDs & flags (bcmevent.h)
//
#define BRCMF_EVENTING_MASK_LEN      16u
#define BRCMF_E_SET_SSID             0u
#define BRCMF_E_AUTH                 3u
#define BRCMF_E_DEAUTH               5u
#define BRCMF_E_DEAUTH_IND           6u
#define BRCMF_E_ASSOC                7u
#define BRCMF_E_DISASSOC             11u
#define BRCMF_E_DISASSOC_IND         12u
#define BRCMF_E_LINK                 16u
#define BRCMF_E_ROAM                 19u
#define BRCMF_E_SCAN_COMPLETE        26u
#define BRCMF_E_PSK_SUP              46u
#define BRCMF_E_ESCAN_RESULT         69u
#define BRCMF_E_ASSOC_REQ_IE         87u
#define BRCMF_E_ASSOC_RESP_IE        88u

#define BRCMF_E_STATUS_SUCCESS       0u
#define BRCMF_E_STATUS_PARTIAL       8u
#define BRCMF_E_STATUS_SUP_KEYED     6u
#define WLC_EVENT_MSG_LINK           0x01u
#define WLC_E_SUP_GRP_KEY_CIPHER     10u

#define WL_ESCAN_REQ_VERSION         1u
#define WL_ESCAN_ACTION_START        1u
#define DOT11_BSSTYPE_ANY            2

#define BRCMF_COUNTRY_BUF_SZ         4u
#define BRCMF_MCSSET_LEN             16u

typedef struct _BCMF_FIL_COUNTRY_LE {
  CHAR   CountryAbbrev[BRCMF_COUNTRY_BUF_SZ];
  LONG   Rev;
  CHAR   Ccode[BRCMF_COUNTRY_BUF_SZ];
} BCMF_FIL_COUNTRY_LE;

typedef struct _BCMF_SSID_LE {
  ULONG  SsidLen;
  UCHAR  Ssid[32];
} BCMF_SSID_LE;

typedef struct _BCMF_SCAN_PARAMS_LE {
  BCMF_SSID_LE  SsidLe;
  UCHAR         Bssid[6];
  CHAR          BssType;
  UCHAR         ScanType;
  LONG          NProbes;
  LONG          ActiveTime;
  LONG          PassiveTime;
  LONG          HomeTime;
  ULONG         ChannelNum;
  USHORT        ChannelList[1];
} BCMF_SCAN_PARAMS_LE;

typedef struct _BCMF_ESCAN_PARAMS_LE {
  ULONG                Version;
  USHORT               Action;
  USHORT               SyncId;
  BCMF_SCAN_PARAMS_LE  ParamsLe;
} BCMF_ESCAN_PARAMS_LE;

C_ASSERT (sizeof (BCMF_FIL_COUNTRY_LE) == 12u);
C_ASSERT (sizeof (BCMF_SCAN_PARAMS_LE) == 68u);
C_ASSERT (sizeof (BCMF_ESCAN_PARAMS_LE) == 76u);

//
// Firmware event packet wire format (fweh.h)
//
#define BRCMF_ETH_P_LINK_CTL         0x886Cu
#define BRCMF_ETH_P_PAE              0x888Eu
#define BCMILCP_BCM_SUBTYPE_EVENT    1u

#pragma pack(push, 1)
typedef struct _BCMF_ETH_HDR {
  UCHAR   Dst[6];
  UCHAR   Src[6];
  USHORT  ProtoBe;
} BCMF_ETH_HDR;

typedef struct _BCMF_BRCM_ETHHDR {
  USHORT  SubtypeBe;
  USHORT  LengthBe;
  UCHAR   Version;
  UCHAR   Oui[3];
  USHORT  UsrSubtypeBe;
} BCMF_BRCM_ETHHDR;

typedef struct _BCMF_EVENT_MSG_BE {
  USHORT  VersionBe;
  USHORT  FlagsBe;
  ULONG   EventTypeBe;
  ULONG   StatusBe;
  ULONG   ReasonBe;
  ULONG   AuthTypeBe;
  ULONG   DatalenBe;
  UCHAR   Addr[6];
  CHAR    Ifname[16];
  UCHAR   Ifidx;
  UCHAR   Bsscfgidx;
} BCMF_EVENT_MSG_BE;

typedef struct _BCMF_EVENT_PKT {
  BCMF_ETH_HDR      Eth;
  BCMF_BRCM_ETHHDR  Hdr;
  BCMF_EVENT_MSG_BE Msg;
} BCMF_EVENT_PKT;

typedef struct _BCMF_ESCAN_RESULT_HEADER {
  ULONG   Buflen;
  ULONG   Version;
  USHORT  SyncId;
  USHORT  BssCount;
} BCMF_ESCAN_RESULT_HEADER;
#pragma pack(pop)

C_ASSERT (sizeof (BCMF_EVENT_PKT) == 72u);
C_ASSERT (sizeof (BCMF_ESCAN_RESULT_HEADER) == 12u);

//
// BSS info record inside escan results (natural ARM alignment matching fwil_types.h)
//
typedef struct _BCMF_BSS_INFO_LE {
  ULONG   Version;
  ULONG   Length;
  UCHAR   Bssid[6];
  USHORT  BeaconPeriod;
  USHORT  Capability;
  UCHAR   SsidLen;
  UCHAR   Ssid[32];
  struct {
    ULONG  Count;
    UCHAR  Rates[16];
  } Rateset;
  USHORT  Chanspec;
  USHORT  AtimWindow;
  UCHAR   DtimPeriod;
  SHORT   Rssi;
  CHAR    PhyNoise;
  UCHAR   NCap;
  ULONG   NbssCap;
  UCHAR   CtlCh;
  ULONG   Reserved32[1];
  UCHAR   Flags;
  UCHAR   Reserved[3];
  UCHAR   BasicMcs[BRCMF_MCSSET_LEN];
  USHORT  IeOffset;
  ULONG   IeLength;
  SHORT   Snr;
} BCMF_BSS_INFO_LE;

C_ASSERT (FIELD_OFFSET (BCMF_BSS_INFO_LE, IeOffset) == 0x74u);
C_ASSERT (FIELD_OFFSET (BCMF_BSS_INFO_LE, IeLength) == 0x78u);

//
// 802.11 chanspec & security IE constants
//
#define WL_CHANSPEC_CHAN_MASK        0x00FFu
#define WL_CHANSPEC_BAND_MASK        0xC000u
#define WL_CHANSPEC_BAND_5G          0xC000u

#define DOT11_CAP_PRIVACY            0x0010u
#define WLAN_EID_RSN                 48u
#define WLAN_EID_VENDOR              221u

#endif // __BCM4354_J3_H__
