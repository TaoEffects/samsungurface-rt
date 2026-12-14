/** @file
  bcmwifi_dot11 — Implementation Native 802.11 ExtSTA (jalon J5a : attachement
  nwifi.sys + scan actif escan + enumeration BSS pour netsh/UI Windows RT 8.1).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <ntddk.h>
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
#include "bcmwifi_dot11.h"
#include "bcm4354_j3.h"

#define BCM_DOT11_TAG  '11Mc'

//
// Tables statiques de capacites PHY & ExtSTA
//
static DOT11_AUTH_CIPHER_PAIR gInfraUcastPairs[] = {
  { DOT11_AUTH_ALGO_80211_OPEN, DOT11_CIPHER_ALGO_NONE },
  { DOT11_AUTH_ALGO_RSNA_PSK,   DOT11_CIPHER_ALGO_CCMP },
  { DOT11_AUTH_ALGO_RSNA_PSK,   DOT11_CIPHER_ALGO_TKIP },
  { DOT11_AUTH_ALGO_RSNA,       DOT11_CIPHER_ALGO_CCMP },
  { DOT11_AUTH_ALGO_RSNA,       DOT11_CIPHER_ALGO_TKIP },
  { DOT11_AUTH_ALGO_WPA_PSK,    DOT11_CIPHER_ALGO_CCMP },
  { DOT11_AUTH_ALGO_WPA_PSK,    DOT11_CIPHER_ALGO_TKIP }
};

static DOT11_AUTH_CIPHER_PAIR gInfraMcastPairs[] = {
  { DOT11_AUTH_ALGO_80211_OPEN, DOT11_CIPHER_ALGO_NONE },
  { DOT11_AUTH_ALGO_RSNA_PSK,   DOT11_CIPHER_ALGO_CCMP },
  { DOT11_AUTH_ALGO_RSNA_PSK,   DOT11_CIPHER_ALGO_TKIP },
  { DOT11_AUTH_ALGO_RSNA,       DOT11_CIPHER_ALGO_CCMP },
  { DOT11_AUTH_ALGO_RSNA,       DOT11_CIPHER_ALGO_TKIP },
  { DOT11_AUTH_ALGO_WPA_PSK,    DOT11_CIPHER_ALGO_CCMP },
  { DOT11_AUTH_ALGO_WPA_PSK,    DOT11_CIPHER_ALGO_TKIP }
};

static DOT11_AUTH_CIPHER_PAIR gAdhocUcastPairs[] = {
  { DOT11_AUTH_ALGO_80211_OPEN, DOT11_CIPHER_ALGO_NONE }
};

static DOT11_AUTH_CIPHER_PAIR gAdhocMcastPairs[] = {
  { DOT11_AUTH_ALGO_80211_OPEN, DOT11_CIPHER_ALGO_NONE }
};

static const UCHAR gErpRates500K[] = { 2, 4, 11, 22, 12, 18, 24, 36, 48, 72, 96, 108 };
static const UCHAR gOfdmRates500K[] = { 12, 18, 24, 36, 48, 72, 96, 108 };

NDIS_OID gNativeSupportedOids[] = {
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
  OID_GEN_MAXIMUM_SEND_PACKETS,
  OID_GEN_LINK_STATE,
  OID_GEN_STATISTICS,
  OID_GEN_INTERRUPT_MODERATION,
  OID_PNP_CAPABILITIES,
  OID_PNP_QUERY_POWER,
  OID_PNP_SET_POWER,

  // Native 802.11 ExtSTA
  OID_DOT11_OPERATION_MODE_CAPABILITY,
  OID_DOT11_CURRENT_OPERATION_MODE,
  OID_DOT11_CURRENT_PACKET_FILTER,
  OID_DOT11_MPDU_MAX_LENGTH,
  OID_DOT11_ATIM_WINDOW,
  OID_DOT11_SCAN_REQUEST,
  OID_DOT11_CURRENT_PHY_TYPE,
  OID_DOT11_RESET_REQUEST,
  OID_DOT11_NIC_POWER_STATE,
  OID_DOT11_OPERATIONAL_RATE_SET,
  OID_DOT11_BEACON_PERIOD,
  OID_DOT11_DTIM_PERIOD,
  OID_DOT11_MAC_ADDRESS,
  OID_DOT11_RTS_THRESHOLD,
  OID_DOT11_FRAGMENTATION_THRESHOLD,
  OID_DOT11_SUPPORTED_PHY_TYPES,
  OID_DOT11_CURRENT_REG_DOMAIN,
  OID_DOT11_TEMP_TYPE,
  OID_DOT11_DIVERSITY_SUPPORT,
  OID_DOT11_SUPPORTED_POWER_LEVELS,
  OID_DOT11_CURRENT_TX_POWER_LEVEL,
  OID_DOT11_CURRENT_CHANNEL,
  OID_DOT11_CURRENT_CHANNEL_NUMBER,
  OID_DOT11_SUPPORTED_DATA_RATES_VALUE,
  OID_DOT11_AUTO_CONFIG_ENABLED,
  OID_DOT11_ENUM_BSS_LIST,
  OID_DOT11_FLUSH_BSS_LIST,
  OID_DOT11_POWER_MGMT_REQUEST,
  OID_DOT11_DESIRED_SSID_LIST,
  OID_DOT11_EXCLUDED_MAC_ADDRESS_LIST,
  OID_DOT11_DESIRED_BSSID_LIST,
  OID_DOT11_DESIRED_BSS_TYPE,
  OID_DOT11_PMKID_LIST,
  OID_DOT11_CONNECT_REQUEST,
  OID_DOT11_EXCLUDE_UNENCRYPTED,
  OID_DOT11_STATISTICS,
  OID_DOT11_PRIVACY_EXEMPTION_LIST,
  OID_DOT11_ENABLED_AUTHENTICATION_ALGORITHM,
  OID_DOT11_SUPPORTED_UNICAST_ALGORITHM_PAIR,
  OID_DOT11_ENABLED_UNICAST_CIPHER_ALGORITHM,
  OID_DOT11_SUPPORTED_MULTICAST_ALGORITHM_PAIR,
  OID_DOT11_ENABLED_MULTICAST_CIPHER_ALGORITHM,
  OID_DOT11_CIPHER_DEFAULT_KEY_ID,
  OID_DOT11_CIPHER_DEFAULT_KEY,
  OID_DOT11_CIPHER_KEY_MAPPING_KEY,
  OID_DOT11_ENUM_ASSOCIATION_INFO,
  OID_DOT11_DISCONNECT_REQUEST,
  OID_DOT11_UNICAST_USE_GROUP_ENABLED,
  OID_DOT11_HARDWARE_PHY_STATE,
  OID_DOT11_DESIRED_PHY_LIST,
  OID_DOT11_CURRENT_PHY_ID,
  OID_DOT11_MEDIA_STREAMING_ENABLED,
  OID_DOT11_UNREACHABLE_DETECTION_THRESHOLD,
  OID_DOT11_ACTIVE_PHY_LIST,
  OID_DOT11_EXTSTA_CAPABILITY,
  OID_DOT11_DATA_RATE_MAPPING_TABLE,
  OID_DOT11_SUPPORTED_COUNTRY_OR_REGION_STRING,
  OID_DOT11_DESIRED_COUNTRY_OR_REGION_STRING,
  OID_DOT11_PORT_STATE_NOTIFICATION,
  OID_DOT11_IBSS_PARAMS,
  OID_DOT11_SAFE_MODE_ENABLED,
  OID_DOT11_HIDDEN_NETWORK_ENABLED,
  OID_DOT11_ASSOCIATION_PARAMS,
  OID_DOT11_SAFE_MODE_HT_ENABLED,
  OID_DOT11_CURRENT_ADDRESS,
  OID_DOT11_PERMANENT_ADDRESS,
  OID_DOT11_MULTICAST_LIST,
  OID_DOT11_MAXIMUM_LIST_SIZE
};

ULONG gNativeSupportedOidsSize = sizeof (gNativeSupportedOids);

static VOID
ResetMibDefaults (PBCM_DOT11_STATE St)
{
  St->CurrentOpMode          = DOT11_OPERATION_MODE_EXTENSIBLE_STATION;
  St->CurrentPhyId           = 0u;
  St->DesiredPhyIds[0]       = DOT11_PHY_ID_ANY;
  St->DesiredPhyCount        = 1u;
  St->NicPowerState          = TRUE;
  St->HardwarePhyState       = TRUE;
  St->AutoConfigEnabled      = DOT11_PHY_AUTO_CONFIG_ENABLED_FLAG | DOT11_MAC_AUTO_CONFIG_ENABLED_FLAG;
  St->DesiredBssType         = dot11_BSS_type_infrastructure;
  RtlZeroMemory (&St->DesiredSsid, sizeof (St->DesiredSsid));
  RtlZeroMemory (St->DesiredBssid, sizeof (St->DesiredBssid));
  St->HasDesiredBssid        = FALSE;
  St->EnabledAuth            = DOT11_AUTH_ALGO_80211_OPEN;
  St->EnabledUnicastCipher   = DOT11_CIPHER_ALGO_NONE;
  St->EnabledMulticastCipher = DOT11_CIPHER_ALGO_NONE;
  St->EnabledMulticastCiphers[0] = DOT11_CIPHER_ALGO_NONE;
  St->EnabledMulticastCount  = 1u;
  St->PrivacyExemptionCount  = 0u;
  St->ExtraAssocIesLen       = 0u;
  St->Connecting             = FALSE;
  St->AssocStartIndicated    = FALSE;
  St->Associated             = FALSE;
  St->PortAuthorized         = FALSE;
  St->ActiveMulticastCipher  = DOT11_CIPHER_ALGO_NONE;
  St->CurrentFreqMhz         = 2412u;
  St->CurrentRssi            = -55;
  St->CurrentLinkQuality     = 90u;
  St->CurrentDataRate        = 108u;
  St->ExcludeUnencrypted     = FALSE;
  St->UnicastUseGroup        = FALSE;
  St->HiddenNetwork          = FALSE;
  St->SafeMode               = FALSE;
  St->SafeModeHt             = FALSE;
  St->MediaStreaming         = FALSE;
  St->PowerMgmtLevel         = DOT11_POWER_SAVING_NO_POWER_SAVING;
  St->UnreachableThreshold   = 2000u;
  St->DefaultKeyId           = 0u;
  St->CurrentChannel         = 1u;
  St->RtsThreshold           = 2347u;
  St->FragThreshold          = 2346u;
  St->Dot11PacketFilter      = NDIS_PACKET_TYPE_DIRECTED | NDIS_PACKET_TYPE_BROADCAST;
  St->PendingEapolCount      = 0u;
}

BOOLEAN
BcmDot11InitState (PBCM_DOT11_STATE St)
{
  if (St == NULL) {
    return FALSE;
  }
  RtlZeroMemory (St, sizeof (*St));
  St->BssSnapshot = (BCM_BSS_ENTRY *)ExAllocatePoolWithTag (NonPagedPool,
                                                            BCM_BSS_MAX_ENTRIES * sizeof (BCM_BSS_ENTRY),
                                                            BCM_DOT11_TAG);
  if (St->BssSnapshot == NULL) {
    return FALSE;
  }
  RtlZeroMemory (St->BssSnapshot, BCM_BSS_MAX_ENTRIES * sizeof (BCM_BSS_ENTRY));
  KeInitializeSpinLock (&St->KeyOpLock);
  ResetMibDefaults (St);
  return TRUE;
}

VOID
BcmDot11CleanupState (PBCM_DOT11_STATE St)
{
  if (St == NULL) {
    return;
  }
  if (St->BssSnapshot != NULL) {
    ExFreePoolWithTag (St->BssSnapshot, BCM_DOT11_TAG);
    St->BssSnapshot = NULL;
  }
}

static VOID
InitPhyAttributes (PDOT11_PHY_ATTRIBUTES Phy, BOOLEAN Is5G)
{
  const UCHAR *Rates = Is5G ? gOfdmRates500K : gErpRates500K;
  ULONG        RateCount = Is5G ? RTL_NUMBER_OF (gOfdmRates500K) : RTL_NUMBER_OF (gErpRates500K);

  RtlZeroMemory (Phy, sizeof (*Phy));
  Phy->Header.Type      = NDIS_OBJECT_TYPE_DEFAULT;
  Phy->Header.Revision  = DOT11_PHY_ATTRIBUTES_REVISION_1;
  Phy->Header.Size      = sizeof (DOT11_PHY_ATTRIBUTES);
  Phy->PhyType          = Is5G ? dot11_phy_type_ofdm : dot11_phy_type_erp;
  Phy->bHardwarePhyState = TRUE;
  Phy->bSoftwarePhyState = TRUE;
  Phy->bCFPollable      = FALSE;
  Phy->uMPDUMaxLength   = DOT11_MAX_PDU_SIZE;
  Phy->TempType         = dot11_temp_type_1;
  Phy->DiversitySupport = dot11_diversity_support_notsupported;

  if (Is5G) {
    Phy->OFDMAttributes.uFrequencyBandsSupported = DOT11_FREQUENCY_BANDS_LOWER |
                                                   DOT11_FREQUENCY_BANDS_MIDDLE |
                                                   DOT11_FREQUENCY_BANDS_UPPER;
  } else {
    Phy->ERPAttributes.bShortPreambleOptionImplemented = TRUE;
    Phy->ERPAttributes.bPBCCOptionImplemented          = FALSE;
    Phy->ERPAttributes.bChannelAgilityPresent          = FALSE;
    Phy->ERPAttributes.uHRCCAModeSupported             = DOT11_CCA_MODE_CS_ONLY;
    Phy->ERPAttributes.bERPPBCCOptionImplemented       = FALSE;
    Phy->ERPAttributes.bDSSSOFDMOptionImplemented      = FALSE;
    Phy->ERPAttributes.bShortSlotTimeOptionImplemented = TRUE;
  }

  Phy->uNumberSupportedPowerLevels = 1u;
  Phy->TxPowerLevels[0]            = 50u;
  Phy->uNumDataRateMappingEntries  = RateCount;
  for (ULONG i = 0u; i < RateCount; i++) {
    Phy->DataRateMappingEntries[i].ucDataRateIndex = Rates[i];
    Phy->DataRateMappingEntries[i].ucDataRateFlag  = 0u;
    Phy->DataRateMappingEntries[i].usDataRateValue = Rates[i];
    Phy->SupportedDataRatesValue.ucSupportedTxDataRatesValue[i] = Rates[i];
    Phy->SupportedDataRatesValue.ucSupportedRxDataRatesValue[i] = Rates[i];
  }
}

static DOT11_PHY_ATTRIBUTES gPhyAttrs[BCM_DOT11_NUM_PHYS];

NDIS_STATUS
BcmDot11SetNativeAttributes (NDIS_HANDLE MiniportAdapterHandle)
{
  NDIS_MINIPORT_ADAPTER_NATIVE_802_11_ATTRIBUTES NatAttr;
  DOT11_EXTSTA_ATTRIBUTES                        StaAttr;
  NDIS_STATUS                                    Status;

  InitPhyAttributes (&gPhyAttrs[0], FALSE);
  InitPhyAttributes (&gPhyAttrs[1], TRUE);

  RtlZeroMemory (&StaAttr, sizeof (StaAttr));
  StaAttr.Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
  StaAttr.Header.Revision = DOT11_EXTSTA_ATTRIBUTES_REVISION_2;
  StaAttr.Header.Size     = RTL_SIZEOF_THROUGH_FIELD (DOT11_EXTSTA_ATTRIBUTES, pAdhocSupportedMcastAlgoPairs);
  StaAttr.uScanSSIDListSize               = 1u;
  StaAttr.uDesiredBSSIDListSize           = 1u;
  StaAttr.uDesiredSSIDListSize            = 1u;
  StaAttr.uExcludedMacAddressListSize     = 4u;
  StaAttr.uPrivacyExemptionListSize       = 4u;
  StaAttr.uKeyMappingTableSize            = 4u;
  StaAttr.uDefaultKeyTableSize            = DOT11_MAX_NUM_DEFAULT_KEY;
  StaAttr.uWEPKeyValueMaxLength           = 13u;
  StaAttr.uPMKIDCacheSize                 = 4u;
  StaAttr.uMaxNumPerSTADefaultKeyTables   = 0u;
  StaAttr.bStrictlyOrderedServiceClassImplemented = FALSE;
  StaAttr.ucSupportedQoSProtocolFlags     = DOT11_QOS_PROTOCOL_FLAG_WMM;
  StaAttr.bSafeModeImplemented            = FALSE;
  StaAttr.uNumSupportedCountryOrRegionStrings = 0u;
  StaAttr.pSupportedCountryOrRegionStrings    = NULL;
  StaAttr.uInfraNumSupportedUcastAlgoPairs = RTL_NUMBER_OF (gInfraUcastPairs);
  StaAttr.pInfraSupportedUcastAlgoPairs    = gInfraUcastPairs;
  StaAttr.uInfraNumSupportedMcastAlgoPairs = RTL_NUMBER_OF (gInfraMcastPairs);
  StaAttr.pInfraSupportedMcastAlgoPairs    = gInfraMcastPairs;
  StaAttr.uAdhocNumSupportedUcastAlgoPairs = RTL_NUMBER_OF (gAdhocUcastPairs);
  StaAttr.pAdhocSupportedUcastAlgoPairs    = gAdhocUcastPairs;
  StaAttr.uAdhocNumSupportedMcastAlgoPairs = RTL_NUMBER_OF (gAdhocMcastPairs);
  StaAttr.pAdhocSupportedMcastAlgoPairs    = gAdhocMcastPairs;

  RtlZeroMemory (&NatAttr, sizeof (NatAttr));
  NatAttr.Header.Type                      = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_NATIVE_802_11_ATTRIBUTES;
  NatAttr.Header.Revision                  = NDIS_MINIPORT_ADAPTER_802_11_ATTRIBUTES_REVISION_1;
  NatAttr.Header.Size                      = NDIS_SIZEOF_MINIPORT_ADAPTER_NATIVE_802_11_ATTRIBUTES_REVISION_1;
  NatAttr.OpModeCapability                 = DOT11_OPERATION_MODE_EXTENSIBLE_STATION;
  NatAttr.NumOfTXBuffers                   = BCM_DOT11_MAX_TX_BUFFERS;
  NatAttr.NumOfRXBuffers                   = BCM_DOT11_MAX_RX_BUFFERS;
  NatAttr.MultiDomainCapabilityImplemented = FALSE;
  NatAttr.NumSupportedPhys                 = BCM_DOT11_NUM_PHYS;
  NatAttr.SupportedPhyAttributes           = gPhyAttrs;
  NatAttr.ExtSTAAttributes                 = &StaAttr;

  Status = NdisMSetMiniportAttributes (MiniportAdapterHandle,
                                       (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&NatAttr);
  BcmOsLogPrint ("bcmwifi: NatAttr rev1 -> 0x%08lx", Status);
  if (Status == NDIS_STATUS_SUCCESS) {
    return Status;
  }

  // Repli NDIS 6.30 rev3 (attributs etendus Windows 8/8.1).
  StaAttr.Header.Revision = DOT11_EXTSTA_ATTRIBUTES_REVISION_3;
  StaAttr.Header.Size     = RTL_SIZEOF_THROUGH_FIELD (DOT11_EXTSTA_ATTRIBUTES, uMaxNetworkOffloadListSize);
  NatAttr.Header.Revision = NDIS_MINIPORT_ADAPTER_802_11_ATTRIBUTES_REVISION_3;
  NatAttr.Header.Size     = NDIS_SIZEOF_MINIPORT_ADAPTER_NATIVE_802_11_ATTRIBUTES_REVISION_3;

  Status = NdisMSetMiniportAttributes (MiniportAdapterHandle,
                                       (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&NatAttr);
  BcmOsLogPrint ("bcmwifi: NatAttr rev3 -> 0x%08lx", Status);
  return Status;
}

static NDIS_STATUS
ReturnUlong (PVOID InfoBuf, ULONG InfoLen, PUINT Written, PUINT Needed, ULONG Val)
{
  *Needed = sizeof (ULONG);
  if (InfoLen < sizeof (ULONG)) {
    return NDIS_STATUS_BUFFER_TOO_SHORT;
  }
  RtlCopyMemory (InfoBuf, &Val, sizeof (ULONG));
  *Written = sizeof (ULONG);
  return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS
ReturnBoolean (PVOID InfoBuf, ULONG InfoLen, PUINT Written, PUINT Needed, BOOLEAN Val)
{
  *Needed = sizeof (BOOLEAN);
  if (InfoLen < sizeof (BOOLEAN)) {
    return NDIS_STATUS_BUFFER_TOO_SHORT;
  }
  RtlCopyMemory (InfoBuf, &Val, sizeof (BOOLEAN));
  *Written = sizeof (BOOLEAN);
  return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS
HandleEnumBssList (
  PBCM_DOT11_STATE  St,
  PBCM_HW_CTX       Hw,
  PVOID             InfoBuf,
  ULONG             InfoLen,
  PUINT             Written,
  PUINT             Needed
  )
{
  ULONG             Count, TotalBytes = 0u, ReqSize, FixedSz;
  PDOT11_BYTE_ARRAY Arr;
  PUCHAR            OutPtr;

  FixedSz = FIELD_OFFSET (DOT11_BSS_ENTRY, ucBuffer);
  if (St->BssSnapshot == NULL) {
    return NDIS_STATUS_RESOURCES;
  }
  Count = BcmHwSnapshotBssList (Hw, St->BssSnapshot, BCM_BSS_MAX_ENTRIES);
  for (ULONG i = 0u; i < Count; i++) {
    TotalBytes += FixedSz + St->BssSnapshot[i].IeLen;
  }
  ReqSize = FIELD_OFFSET (DOT11_BYTE_ARRAY, ucBuffer) + TotalBytes;
  *Needed = ReqSize;

  if (InfoLen < FIELD_OFFSET (DOT11_BYTE_ARRAY, ucBuffer)) {
    return NDIS_STATUS_BUFFER_TOO_SHORT;
  }

  Arr = (PDOT11_BYTE_ARRAY)InfoBuf;
  RtlZeroMemory (Arr, FIELD_OFFSET (DOT11_BYTE_ARRAY, ucBuffer));
  Arr->Header.Type      = NDIS_OBJECT_TYPE_DEFAULT;
  Arr->Header.Revision  = DOT11_BSS_ENTRY_BYTE_ARRAY_REVISION_1;
  Arr->Header.Size      = sizeof (DOT11_BYTE_ARRAY);
  Arr->uTotalNumOfBytes = TotalBytes;

  if (InfoLen < ReqSize) {
    Arr->uNumOfBytes = 0u;
    *Written = FIELD_OFFSET (DOT11_BYTE_ARRAY, ucBuffer);
    return NDIS_STATUS_BUFFER_OVERFLOW;
  }

  OutPtr = Arr->ucBuffer;
  for (ULONG i = 0u; i < Count; i++) {
    const BCM_BSS_ENTRY *Src = &St->BssSnapshot[i];
    DOT11_BSS_ENTRY      Dst;

    RtlZeroMemory (&Dst, sizeof (Dst));
    Dst.uPhyId                            = Src->Is5G ? 1u : 0u;
    Dst.PhySpecificInfo.uChCenterFrequency = Src->FreqMhz;
    RtlCopyMemory (Dst.dot11BSSID, Src->Bssid, 6u);
    Dst.dot11BSSType                      = ((Src->Capability & 0x0003u) == 0x0002u)
                                            ? dot11_BSS_type_independent
                                            : dot11_BSS_type_infrastructure;
    Dst.lRSSI                             = Src->Rssi;
    Dst.uLinkQuality                      = Src->LinkQuality;
    Dst.bInRegDomain                      = TRUE;
    Dst.usBeaconPeriod                    = Src->BeaconPeriod;
    Dst.ullTimestamp                      = Src->HostTimestamp;
    Dst.ullHostTimestamp                  = Src->HostTimestamp;
    Dst.usCapabilityInformation           = Src->Capability;
    Dst.uBufferLength                     = Src->IeLen;

    RtlCopyMemory (OutPtr, &Dst, FixedSz);
    if (Src->IeLen > 0u) {
      RtlCopyMemory (OutPtr + FixedSz, Src->Ies, Src->IeLen);
    }
    OutPtr += FixedSz + Src->IeLen;
  }

  Arr->uNumOfBytes = TotalBytes;
  *Written         = ReqSize;
  BcmOsLogPrint ("bcmwifi: DOT11 ENUM_BSS_LIST cnt=%lu bytes=%lu", Count, TotalBytes);
  return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS
HandleDot11QueryInner (
  PBCM_DOT11_STATE  St,
  PBCM_HW_CTX       Hw,
  const UCHAR       CurrentMac[6],
  const UCHAR       PermanentMac[6],
  const UCHAR       McastList[][6],
  ULONG             McastCount,
  PNDIS_OID_REQUEST Req
  )
{
  NDIS_OID Oid     = Req->DATA.QUERY_INFORMATION.Oid;
  PVOID    InfoBuf = Req->DATA.QUERY_INFORMATION.InformationBuffer;
  ULONG    InfoLen = Req->DATA.QUERY_INFORMATION.InformationBufferLength;
  PUINT    Written = &Req->DATA.QUERY_INFORMATION.BytesWritten;
  PUINT    Needed  = &Req->DATA.QUERY_INFORMATION.BytesNeeded;

  *Written = 0u;
  *Needed  = 0u;

  switch (Oid) {
    case OID_DOT11_OPERATION_MODE_CAPABILITY: {
      PDOT11_OPERATION_MODE_CAPABILITY Cap = (PDOT11_OPERATION_MODE_CAPABILITY)InfoBuf;
      *Needed = sizeof (*Cap);
      if (InfoLen < sizeof (*Cap)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      RtlZeroMemory (Cap, sizeof (*Cap));
      Cap->uMajorVersion    = 2u;
      Cap->uMinorVersion    = 0u;
      Cap->uNumOfTXBuffers  = BCM_DOT11_MAX_TX_BUFFERS;
      Cap->uNumOfRXBuffers  = BCM_DOT11_MAX_RX_BUFFERS;
      Cap->uOpModeCapability = DOT11_OPERATION_MODE_EXTENSIBLE_STATION;
      *Written = sizeof (*Cap);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_CURRENT_OPERATION_MODE: {
      PDOT11_CURRENT_OPERATION_MODE Cur = (PDOT11_CURRENT_OPERATION_MODE)InfoBuf;
      *Needed = sizeof (*Cur);
      if (InfoLen < sizeof (*Cur)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      Cur->uReserved      = 0u;
      Cur->uCurrentOpMode = St->CurrentOpMode;
      *Written = sizeof (*Cur);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_CURRENT_PACKET_FILTER:
      return ReturnUlong (InfoBuf, InfoLen, Written, Needed, St->Dot11PacketFilter);

    case OID_DOT11_MAC_ADDRESS:
    case OID_DOT11_CURRENT_ADDRESS:
      *Needed = 6u;
      if (InfoLen < 6u) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      RtlCopyMemory (InfoBuf, CurrentMac, 6u);
      *Written = 6u;
      return NDIS_STATUS_SUCCESS;

    case OID_DOT11_PERMANENT_ADDRESS:
      *Needed = 6u;
      if (InfoLen < 6u) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      RtlCopyMemory (InfoBuf, PermanentMac, 6u);
      *Written = 6u;
      return NDIS_STATUS_SUCCESS;

    case OID_DOT11_MULTICAST_LIST: {
      ULONG Bytes = McastCount * 6u;
      *Needed = Bytes;
      if (InfoLen < Bytes) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      if (Bytes > 0u) {
        RtlCopyMemory (InfoBuf, McastList, Bytes);
      }
      *Written = Bytes;
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_MAXIMUM_LIST_SIZE:
      return ReturnUlong (InfoBuf, InfoLen, Written, Needed, 32u);

    case OID_DOT11_SUPPORTED_PHY_TYPES: {
      ULONG ReqSz = FIELD_OFFSET (DOT11_SUPPORTED_PHY_TYPES, dot11PHYType) +
                    BCM_DOT11_NUM_PHYS * sizeof (DOT11_PHY_TYPE);
      PDOT11_SUPPORTED_PHY_TYPES Phys = (PDOT11_SUPPORTED_PHY_TYPES)InfoBuf;
      *Needed = ReqSz;
      if (InfoLen < FIELD_OFFSET (DOT11_SUPPORTED_PHY_TYPES, dot11PHYType)) {
        return NDIS_STATUS_BUFFER_TOO_SHORT;
      }
      Phys->uTotalNumOfEntries = BCM_DOT11_NUM_PHYS;
      if (InfoLen < ReqSz) {
        Phys->uNumOfEntries = 0u;
        *Written = FIELD_OFFSET (DOT11_SUPPORTED_PHY_TYPES, dot11PHYType);
        return NDIS_STATUS_BUFFER_OVERFLOW;
      }
      Phys->uNumOfEntries   = BCM_DOT11_NUM_PHYS;
      Phys->dot11PHYType[0] = dot11_phy_type_erp;
      Phys->dot11PHYType[1] = dot11_phy_type_ofdm;
      *Written = ReqSz;
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_CURRENT_PHY_TYPE: {
      PDOT11_PHY_TYPE_LIST List = (PDOT11_PHY_TYPE_LIST)InfoBuf;
      *Needed = sizeof (*List);
      if (InfoLen < sizeof (*List)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      List->Header.Type        = NDIS_OBJECT_TYPE_DEFAULT;
      List->Header.Revision    = DOT11_PHY_TYPE_LIST_REVISION_1;
      List->Header.Size        = sizeof (*List);
      List->uNumOfEntries      = 1u;
      List->uTotalNumOfEntries = 1u;
      List->dot11PhyType[0]    = (St->CurrentPhyId == 1u) ? dot11_phy_type_ofdm : dot11_phy_type_erp;
      *Written = sizeof (*List);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_CURRENT_PHY_ID:
      return ReturnUlong (InfoBuf, InfoLen, Written, Needed, St->CurrentPhyId);

    case OID_DOT11_DESIRED_PHY_LIST: {
      ULONG Cnt   = (St->DesiredPhyCount > 0u) ? St->DesiredPhyCount : 1u;
      ULONG ReqSz = FIELD_OFFSET (DOT11_PHY_ID_LIST, dot11PhyId) + Cnt * sizeof (ULONG);
      PDOT11_PHY_ID_LIST List = (PDOT11_PHY_ID_LIST)InfoBuf;
      *Needed = ReqSz;
      if (InfoLen < ReqSz) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      List->Header.Type        = NDIS_OBJECT_TYPE_DEFAULT;
      List->Header.Revision    = DOT11_PHY_ID_LIST_REVISION_1;
      List->Header.Size        = sizeof (*List);
      List->uNumOfEntries      = Cnt;
      List->uTotalNumOfEntries = Cnt;
      RtlCopyMemory (List->dot11PhyId, St->DesiredPhyIds, Cnt * sizeof (ULONG));
      *Written = ReqSz;
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_ACTIVE_PHY_LIST: {
      PDOT11_PHY_ID_LIST List = (PDOT11_PHY_ID_LIST)InfoBuf;
      *Needed = sizeof (*List);
      if (InfoLen < sizeof (*List)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      List->Header.Type        = NDIS_OBJECT_TYPE_DEFAULT;
      List->Header.Revision    = DOT11_PHY_ID_LIST_REVISION_1;
      List->Header.Size        = sizeof (*List);
      List->uNumOfEntries      = 1u;
      List->uTotalNumOfEntries = 1u;
      List->dot11PhyId[0]      = St->CurrentPhyId;
      *Written = sizeof (*List);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_NIC_POWER_STATE:
      return ReturnBoolean (InfoBuf, InfoLen, Written, Needed, St->NicPowerState);

    case OID_DOT11_HARDWARE_PHY_STATE:
      return ReturnBoolean (InfoBuf, InfoLen, Written, Needed, St->HardwarePhyState);

    case OID_DOT11_AUTO_CONFIG_ENABLED:
      return ReturnUlong (InfoBuf, InfoLen, Written, Needed, St->AutoConfigEnabled);

    case OID_DOT11_MPDU_MAX_LENGTH:
      return ReturnUlong (InfoBuf, InfoLen, Written, Needed, DOT11_MAX_PDU_SIZE);

    case OID_DOT11_ATIM_WINDOW:
      return ReturnUlong (InfoBuf, InfoLen, Written, Needed, 0u);

    case OID_DOT11_BEACON_PERIOD:
      return ReturnUlong (InfoBuf, InfoLen, Written, Needed, 100u);

    case OID_DOT11_DTIM_PERIOD:
      return ReturnUlong (InfoBuf, InfoLen, Written, Needed, 1u);

    case OID_DOT11_CURRENT_CHANNEL:
    case OID_DOT11_CURRENT_CHANNEL_NUMBER:
      return ReturnUlong (InfoBuf, InfoLen, Written, Needed, St->CurrentChannel);

    case OID_DOT11_RTS_THRESHOLD:
      return ReturnUlong (InfoBuf, InfoLen, Written, Needed, St->RtsThreshold);

    case OID_DOT11_FRAGMENTATION_THRESHOLD:
      return ReturnUlong (InfoBuf, InfoLen, Written, Needed, St->FragThreshold);

    case OID_DOT11_CURRENT_REG_DOMAIN:
      return ReturnUlong (InfoBuf, InfoLen, Written, Needed, DOT11_REG_DOMAIN_ETSI);

    case OID_DOT11_TEMP_TYPE:
      return ReturnUlong (InfoBuf, InfoLen, Written, Needed, (ULONG)dot11_temp_type_1);

    case OID_DOT11_DIVERSITY_SUPPORT:
      return ReturnUlong (InfoBuf, InfoLen, Written, Needed, (ULONG)dot11_diversity_support_notsupported);

    case OID_DOT11_SUPPORTED_POWER_LEVELS: {
      PDOT11_SUPPORTED_POWER_LEVELS Pwr = (PDOT11_SUPPORTED_POWER_LEVELS)InfoBuf;
      *Needed = sizeof (*Pwr);
      if (InfoLen < sizeof (*Pwr)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      RtlZeroMemory (Pwr, sizeof (*Pwr));
      Pwr->uNumOfSupportedPowerLevels = 1u;
      Pwr->uTxPowerLevelValues[0]     = 50u;
      *Written = sizeof (*Pwr);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_CURRENT_TX_POWER_LEVEL:
      return ReturnUlong (InfoBuf, InfoLen, Written, Needed, 1u);

    case OID_DOT11_OPERATIONAL_RATE_SET: {
      PDOT11_RATE_SET Rs = (PDOT11_RATE_SET)InfoBuf;
      *Needed = sizeof (*Rs);
      if (InfoLen < sizeof (*Rs)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      RtlZeroMemory (Rs, sizeof (*Rs));
      Rs->uRateSetLength = RTL_NUMBER_OF (gErpRates500K);
      RtlCopyMemory (Rs->ucRateSet, gErpRates500K, RTL_NUMBER_OF (gErpRates500K));
      *Written = sizeof (*Rs);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_SUPPORTED_DATA_RATES_VALUE: {
      PDOT11_SUPPORTED_DATA_RATES_VALUE_V2 Dr = (PDOT11_SUPPORTED_DATA_RATES_VALUE_V2)InfoBuf;
      *Needed = sizeof (*Dr);
      if (InfoLen < sizeof (*Dr)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      RtlZeroMemory (Dr, sizeof (*Dr));
      RtlCopyMemory (Dr->ucSupportedTxDataRatesValue, gErpRates500K, RTL_NUMBER_OF (gErpRates500K));
      RtlCopyMemory (Dr->ucSupportedRxDataRatesValue, gErpRates500K, RTL_NUMBER_OF (gErpRates500K));
      *Written = sizeof (*Dr);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_DATA_RATE_MAPPING_TABLE: {
      PDOT11_DATA_RATE_MAPPING_TABLE Tbl = (PDOT11_DATA_RATE_MAPPING_TABLE)InfoBuf;
      const UCHAR *Rates = (St->CurrentPhyId == 1u) ? gOfdmRates500K : gErpRates500K;
      ULONG        Cnt   = (St->CurrentPhyId == 1u) ? RTL_NUMBER_OF (gOfdmRates500K) : RTL_NUMBER_OF (gErpRates500K);
      *Needed = sizeof (*Tbl);
      if (InfoLen < sizeof (*Tbl)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      RtlZeroMemory (Tbl, sizeof (*Tbl));
      Tbl->Header.Type        = NDIS_OBJECT_TYPE_DEFAULT;
      Tbl->Header.Revision    = DOT11_DATA_RATE_MAPPING_TABLE_REVISION_1;
      Tbl->Header.Size        = sizeof (*Tbl);
      Tbl->uDataRateMappingLength = Cnt;
      for (ULONG i = 0u; i < Cnt; i++) {
        Tbl->DataRateMappingEntries[i].ucDataRateIndex = Rates[i];
        Tbl->DataRateMappingEntries[i].usDataRateValue = Rates[i];
      }
      *Written = sizeof (*Tbl);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_EXTSTA_CAPABILITY: {
      PDOT11_EXTSTA_CAPABILITY Cap = (PDOT11_EXTSTA_CAPABILITY)InfoBuf;
      *Needed = sizeof (*Cap);
      if (InfoLen < sizeof (*Cap)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      RtlZeroMemory (Cap, sizeof (*Cap));
      Cap->Header.Type                 = NDIS_OBJECT_TYPE_DEFAULT;
      Cap->Header.Revision             = DOT11_EXTSTA_CAPABILITY_REVISION_1;
      Cap->Header.Size                 = sizeof (*Cap);
      Cap->uScanSSIDListSize           = 1u;
      Cap->uDesiredBSSIDListSize       = 1u;
      Cap->uDesiredSSIDListSize        = 1u;
      Cap->uExcludedMacAddressListSize = 4u;
      Cap->uPrivacyExemptionListSize   = 4u;
      Cap->uKeyMappingTableSize        = 4u;
      Cap->uDefaultKeyTableSize        = DOT11_MAX_NUM_DEFAULT_KEY;
      Cap->uWEPKeyValueMaxLength       = 13u;
      Cap->uPMKIDCacheSize             = 4u;
      Cap->uMaxNumPerSTADefaultKeyTables = 0u;
      *Written = sizeof (*Cap);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_POWER_MGMT_REQUEST:
      return ReturnUlong (InfoBuf, InfoLen, Written, Needed, St->PowerMgmtLevel);

    case OID_DOT11_MEDIA_STREAMING_ENABLED:
      return ReturnBoolean (InfoBuf, InfoLen, Written, Needed, St->MediaStreaming);

    case OID_DOT11_UNREACHABLE_DETECTION_THRESHOLD:
      return ReturnUlong (InfoBuf, InfoLen, Written, Needed, St->UnreachableThreshold);

    case OID_DOT11_HIDDEN_NETWORK_ENABLED:
      return ReturnBoolean (InfoBuf, InfoLen, Written, Needed, St->HiddenNetwork);

    case OID_DOT11_SAFE_MODE_ENABLED:
      return ReturnBoolean (InfoBuf, InfoLen, Written, Needed, St->SafeMode);

    case OID_DOT11_SAFE_MODE_HT_ENABLED:
      return ReturnBoolean (InfoBuf, InfoLen, Written, Needed, St->SafeModeHt);

    case OID_DOT11_EXCLUDE_UNENCRYPTED:
      return ReturnBoolean (InfoBuf, InfoLen, Written, Needed, St->ExcludeUnencrypted);

    case OID_DOT11_UNICAST_USE_GROUP_ENABLED:
      return ReturnBoolean (InfoBuf, InfoLen, Written, Needed, St->UnicastUseGroup);

    case OID_DOT11_DESIRED_BSS_TYPE:
      return ReturnUlong (InfoBuf, InfoLen, Written, Needed, (ULONG)St->DesiredBssType);

    case OID_DOT11_DESIRED_SSID_LIST: {
      PDOT11_SSID_LIST List = (PDOT11_SSID_LIST)InfoBuf;
      *Needed = sizeof (*List);
      if (InfoLen < sizeof (*List)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      List->Header.Type        = NDIS_OBJECT_TYPE_DEFAULT;
      List->Header.Revision    = DOT11_SSID_LIST_REVISION_1;
      List->Header.Size        = sizeof (*List);
      List->uNumOfEntries      = 1u;
      List->uTotalNumOfEntries = 1u;
      List->SSIDs[0]           = St->DesiredSsid;
      *Written = sizeof (*List);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_DESIRED_BSSID_LIST: {
      PDOT11_BSSID_LIST List = (PDOT11_BSSID_LIST)InfoBuf;
      *Needed = sizeof (*List);
      if (InfoLen < sizeof (*List)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      List->Header.Type        = NDIS_OBJECT_TYPE_DEFAULT;
      List->Header.Revision    = DOT11_BSSID_LIST_REVISION_1;
      List->Header.Size        = sizeof (*List);
      List->uNumOfEntries      = 1u;
      List->uTotalNumOfEntries = 1u;
      if (St->HasDesiredBssid) {
        RtlCopyMemory (List->BSSIDs[0], St->DesiredBssid, 6u);
      } else {
        RtlFillMemory (List->BSSIDs[0], 6u, 0xFFu);
      }
      *Written = sizeof (*List);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_EXCLUDED_MAC_ADDRESS_LIST: {
      PDOT11_MAC_ADDRESS_LIST List = (PDOT11_MAC_ADDRESS_LIST)InfoBuf;
      *Needed = sizeof (*List);
      if (InfoLen < sizeof (*List)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      RtlZeroMemory (List, sizeof (*List));
      List->Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
      List->Header.Revision = DOT11_MAC_ADDRESS_LIST_REVISION_1;
      List->Header.Size     = sizeof (*List);
      *Written = sizeof (*List);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_PRIVACY_EXEMPTION_LIST: {
      ULONG Cnt   = St->PrivacyExemptionCount;
      ULONG ReqSz = (Cnt > 0u)
                    ? (FIELD_OFFSET (DOT11_PRIVACY_EXEMPTION_LIST, PrivacyExemptionEntries) +
                       Cnt * sizeof (DOT11_PRIVACY_EXEMPTION))
                    : sizeof (DOT11_PRIVACY_EXEMPTION_LIST);
      PDOT11_PRIVACY_EXEMPTION_LIST List = (PDOT11_PRIVACY_EXEMPTION_LIST)InfoBuf;
      *Needed = ReqSz;
      if (InfoLen < FIELD_OFFSET (DOT11_PRIVACY_EXEMPTION_LIST, PrivacyExemptionEntries)) {
        return NDIS_STATUS_BUFFER_TOO_SHORT;
      }
      RtlZeroMemory (List, FIELD_OFFSET (DOT11_PRIVACY_EXEMPTION_LIST, PrivacyExemptionEntries));
      List->Header.Type        = NDIS_OBJECT_TYPE_DEFAULT;
      List->Header.Revision    = DOT11_PRIVACY_EXEMPTION_LIST_REVISION_1;
      List->Header.Size        = sizeof (*List);
      List->uTotalNumOfEntries = Cnt;
      if (InfoLen < ReqSz) {
        List->uNumOfEntries = 0u;
        *Written = FIELD_OFFSET (DOT11_PRIVACY_EXEMPTION_LIST, PrivacyExemptionEntries);
        return NDIS_STATUS_BUFFER_OVERFLOW;
      }
      List->uNumOfEntries = Cnt;
      if (Cnt > 0u) {
        RtlCopyMemory (List->PrivacyExemptionEntries, St->PrivacyExemptions, Cnt * sizeof (DOT11_PRIVACY_EXEMPTION));
      }
      *Written = ReqSz;
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_PMKID_LIST: {
      PDOT11_PMKID_LIST List = (PDOT11_PMKID_LIST)InfoBuf;
      *Needed = sizeof (*List);
      if (InfoLen < sizeof (*List)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      RtlZeroMemory (List, sizeof (*List));
      List->Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
      List->Header.Revision = DOT11_PMKID_LIST_REVISION_1;
      List->Header.Size     = sizeof (*List);
      *Written = sizeof (*List);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_ENABLED_AUTHENTICATION_ALGORITHM: {
      PDOT11_AUTH_ALGORITHM_LIST List = (PDOT11_AUTH_ALGORITHM_LIST)InfoBuf;
      *Needed = sizeof (*List);
      if (InfoLen < sizeof (*List)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      List->Header.Type        = NDIS_OBJECT_TYPE_DEFAULT;
      List->Header.Revision    = DOT11_AUTH_ALGORITHM_LIST_REVISION_1;
      List->Header.Size        = sizeof (*List);
      List->uNumOfEntries      = 1u;
      List->uTotalNumOfEntries = 1u;
      List->AlgorithmIds[0]    = St->EnabledAuth;
      *Written = sizeof (*List);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_ENABLED_UNICAST_CIPHER_ALGORITHM: {
      PDOT11_CIPHER_ALGORITHM_LIST List = (PDOT11_CIPHER_ALGORITHM_LIST)InfoBuf;
      *Needed = sizeof (*List);
      if (InfoLen < sizeof (*List)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      List->Header.Type        = NDIS_OBJECT_TYPE_DEFAULT;
      List->Header.Revision    = DOT11_CIPHER_ALGORITHM_LIST_REVISION_1;
      List->Header.Size        = sizeof (*List);
      List->uNumOfEntries      = 1u;
      List->uTotalNumOfEntries = 1u;
      List->AlgorithmIds[0]    = St->EnabledUnicastCipher;
      *Written = sizeof (*List);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_ENABLED_MULTICAST_CIPHER_ALGORITHM: {
      ULONG Cnt   = (St->EnabledMulticastCount > 0u) ? St->EnabledMulticastCount : 1u;
      ULONG ReqSz = FIELD_OFFSET (DOT11_CIPHER_ALGORITHM_LIST, AlgorithmIds) +
                    Cnt * sizeof (DOT11_CIPHER_ALGORITHM);
      PDOT11_CIPHER_ALGORITHM_LIST List = (PDOT11_CIPHER_ALGORITHM_LIST)InfoBuf;
      *Needed = ReqSz;
      if (InfoLen < FIELD_OFFSET (DOT11_CIPHER_ALGORITHM_LIST, AlgorithmIds)) {
        return NDIS_STATUS_BUFFER_TOO_SHORT;
      }
      List->Header.Type        = NDIS_OBJECT_TYPE_DEFAULT;
      List->Header.Revision    = DOT11_CIPHER_ALGORITHM_LIST_REVISION_1;
      List->Header.Size        = sizeof (*List);
      List->uTotalNumOfEntries = Cnt;
      if (InfoLen < ReqSz) {
        List->uNumOfEntries = 0u;
        *Written = FIELD_OFFSET (DOT11_CIPHER_ALGORITHM_LIST, AlgorithmIds);
        return NDIS_STATUS_BUFFER_OVERFLOW;
      }
      List->uNumOfEntries = Cnt;
      if (St->EnabledMulticastCount > 0u) {
        RtlCopyMemory (List->AlgorithmIds, St->EnabledMulticastCiphers, Cnt * sizeof (DOT11_CIPHER_ALGORITHM));
      } else {
        List->AlgorithmIds[0] = St->EnabledMulticastCipher;
      }
      *Written = ReqSz;
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_SUPPORTED_UNICAST_ALGORITHM_PAIR: {
      ULONG Cnt   = RTL_NUMBER_OF (gInfraUcastPairs);
      ULONG ReqSz = FIELD_OFFSET (DOT11_AUTH_CIPHER_PAIR_LIST, AuthCipherPairs) +
                    Cnt * sizeof (DOT11_AUTH_CIPHER_PAIR);
      PDOT11_AUTH_CIPHER_PAIR_LIST List = (PDOT11_AUTH_CIPHER_PAIR_LIST)InfoBuf;
      *Needed = ReqSz;
      if (InfoLen < FIELD_OFFSET (DOT11_AUTH_CIPHER_PAIR_LIST, AuthCipherPairs)) {
        return NDIS_STATUS_BUFFER_TOO_SHORT;
      }
      List->Header.Type        = NDIS_OBJECT_TYPE_DEFAULT;
      List->Header.Revision    = DOT11_AUTH_CIPHER_PAIR_LIST_REVISION_1;
      List->Header.Size        = sizeof (*List);
      List->uTotalNumOfEntries = Cnt;
      if (InfoLen < ReqSz) {
        List->uNumOfEntries = 0u;
        *Written = FIELD_OFFSET (DOT11_AUTH_CIPHER_PAIR_LIST, AuthCipherPairs);
        return NDIS_STATUS_BUFFER_OVERFLOW;
      }
      List->uNumOfEntries = Cnt;
      RtlCopyMemory (List->AuthCipherPairs, gInfraUcastPairs, Cnt * sizeof (DOT11_AUTH_CIPHER_PAIR));
      *Written = ReqSz;
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_SUPPORTED_MULTICAST_ALGORITHM_PAIR: {
      ULONG Cnt   = RTL_NUMBER_OF (gInfraMcastPairs);
      ULONG ReqSz = FIELD_OFFSET (DOT11_AUTH_CIPHER_PAIR_LIST, AuthCipherPairs) +
                    Cnt * sizeof (DOT11_AUTH_CIPHER_PAIR);
      PDOT11_AUTH_CIPHER_PAIR_LIST List = (PDOT11_AUTH_CIPHER_PAIR_LIST)InfoBuf;
      *Needed = ReqSz;
      if (InfoLen < FIELD_OFFSET (DOT11_AUTH_CIPHER_PAIR_LIST, AuthCipherPairs)) {
        return NDIS_STATUS_BUFFER_TOO_SHORT;
      }
      List->Header.Type        = NDIS_OBJECT_TYPE_DEFAULT;
      List->Header.Revision    = DOT11_AUTH_CIPHER_PAIR_LIST_REVISION_1;
      List->Header.Size        = sizeof (*List);
      List->uTotalNumOfEntries = Cnt;
      if (InfoLen < ReqSz) {
        List->uNumOfEntries = 0u;
        *Written = FIELD_OFFSET (DOT11_AUTH_CIPHER_PAIR_LIST, AuthCipherPairs);
        return NDIS_STATUS_BUFFER_OVERFLOW;
      }
      List->uNumOfEntries = Cnt;
      RtlCopyMemory (List->AuthCipherPairs, gInfraMcastPairs, Cnt * sizeof (DOT11_AUTH_CIPHER_PAIR));
      *Written = ReqSz;
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_CIPHER_DEFAULT_KEY_ID:
      return ReturnUlong (InfoBuf, InfoLen, Written, Needed, St->DefaultKeyId);

    case OID_DOT11_ENUM_ASSOCIATION_INFO: {
      ULONG Cnt   = St->Associated ? 1u : 0u;
      ULONG ReqSz = (Cnt > 0u)
                    ? (FIELD_OFFSET (DOT11_ASSOCIATION_INFO_LIST, dot11AssocInfo) +
                       sizeof (DOT11_ASSOCIATION_INFO_EX))
                    : sizeof (DOT11_ASSOCIATION_INFO_LIST);
      PDOT11_ASSOCIATION_INFO_LIST List = (PDOT11_ASSOCIATION_INFO_LIST)InfoBuf;
      *Needed = ReqSz;
      if (InfoLen < FIELD_OFFSET (DOT11_ASSOCIATION_INFO_LIST, dot11AssocInfo)) {
        return NDIS_STATUS_BUFFER_TOO_SHORT;
      }
      RtlZeroMemory (List, FIELD_OFFSET (DOT11_ASSOCIATION_INFO_LIST, dot11AssocInfo));
      List->Header.Type        = NDIS_OBJECT_TYPE_DEFAULT;
      List->Header.Revision    = DOT11_ASSOCIATION_INFO_LIST_REVISION_1;
      List->Header.Size        = sizeof (*List);
      List->uTotalNumOfEntries = Cnt;
      if (InfoLen < ReqSz) {
        List->uNumOfEntries = 0u;
        *Written = FIELD_OFFSET (DOT11_ASSOCIATION_INFO_LIST, dot11AssocInfo);
        return NDIS_STATUS_BUFFER_OVERFLOW;
      }
      List->uNumOfEntries = Cnt;
      if (Cnt > 0u) {
        PDOT11_ASSOCIATION_INFO_EX Ai = &List->dot11AssocInfo[0];
        RtlZeroMemory (Ai, sizeof (*Ai));
        RtlCopyMemory (Ai->PeerMacAddress, St->ActiveBssid, 6u);
        RtlCopyMemory (Ai->BSSID,          St->ActiveBssid, 6u);
        Ai->usCapabilityInformation = St->AssocCapability;
        Ai->usListenInterval        = 10u;
        RtlCopyMemory (Ai->ucPeerSupportedRates, gErpRates500K, RTL_NUMBER_OF (gErpRates500K));
        Ai->usAssociationID         = 1u;
        Ai->dot11AssociationState   = dot11_assoc_state_auth_assoc;
        Ai->dot11PowerMode          = dot11_power_mode_active;
        Ai->liAssociationUpTime     = St->AssocUpTime;
      }
      *Written = ReqSz;
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_STATISTICS: {
      ULONG ReqSz = FIELD_OFFSET (DOT11_STATISTICS, PhyCounters) +
                    BCM_DOT11_NUM_PHYS * sizeof (DOT11_PHY_FRAME_STATISTICS);
      PDOT11_STATISTICS Stat = (PDOT11_STATISTICS)InfoBuf;
      *Needed = ReqSz;
      if (InfoLen < ReqSz) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      RtlZeroMemory (Stat, ReqSz);
      Stat->Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
      Stat->Header.Revision = DOT11_STATISTICS_REVISION_1;
      Stat->Header.Size     = sizeof (DOT11_STATISTICS);
      *Written = ReqSz;
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_SUPPORTED_COUNTRY_OR_REGION_STRING: {
      PDOT11_COUNTRY_OR_REGION_STRING_LIST List = (PDOT11_COUNTRY_OR_REGION_STRING_LIST)InfoBuf;
      *Needed = sizeof (*List);
      if (InfoLen < sizeof (*List)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      List->Header.Type        = NDIS_OBJECT_TYPE_DEFAULT;
      List->Header.Revision    = DOT11_COUNTRY_OR_REGION_STRING_LIST_REVISION_1;
      List->Header.Size        = sizeof (*List);
      List->uNumOfEntries      = 1u;
      List->uTotalNumOfEntries = 1u;
      List->CountryOrRegionStrings[0][0] = 'F';
      List->CountryOrRegionStrings[0][1] = 'R';
      List->CountryOrRegionStrings[0][2] = '\0';
      *Written = sizeof (*List);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_DESIRED_COUNTRY_OR_REGION_STRING: {
      PUCHAR Str = (PUCHAR)InfoBuf;
      *Needed = 3u;
      if (InfoLen < 3u) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      Str[0] = 'F'; Str[1] = 'R'; Str[2] = '\0';
      *Written = 3u;
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_ENUM_BSS_LIST:
      return HandleEnumBssList (St, Hw, InfoBuf, InfoLen, Written, Needed);

    default:
      BcmOsLogPrint ("bcmwifi: DOT11 unhandled QUERY OID=0x%08lx", Oid);
      return NDIS_STATUS_NOT_SUPPORTED;
  }
}

NDIS_STATUS
BcmDot11HandleQueryOid (
  PBCM_DOT11_STATE  St,
  PBCM_HW_CTX       Hw,
  const UCHAR       CurrentMac[6],
  const UCHAR       PermanentMac[6],
  const UCHAR       McastList[][6],
  ULONG             McastCount,
  PNDIS_OID_REQUEST Req
  )
{
  NDIS_STATUS Status = HandleDot11QueryInner (St, Hw, CurrentMac, PermanentMac, McastList, McastCount, Req);
  if (St->OidTraceCount < 32u) {
    St->OidTraceCount++;
    BcmOsLogPrint ("bcmwifi: DOT11 Q #%lu OID=0x%08lx -> 0x%08lx",
                   St->OidTraceCount, Req->DATA.QUERY_INFORMATION.Oid, Status);
  }
  return Status;
}

static NDIS_STATUS
HandleDot11SetInner (
  PBCM_DOT11_STATE  St,
  PBCM_HW_CTX       Hw,
  UCHAR             McastList[][6],
  PULONG            McastCount,
  ULONG             MaxMcastList,
  KEVENT            *IoWakeEvent,
  PNDIS_OID_REQUEST Req
  )
{
  NDIS_OID Oid     = Req->DATA.SET_INFORMATION.Oid;
  PVOID    InfoBuf = Req->DATA.SET_INFORMATION.InformationBuffer;
  ULONG    InfoLen = Req->DATA.SET_INFORMATION.InformationBufferLength;
  PUINT    Read    = &Req->DATA.SET_INFORMATION.BytesRead;
  PUINT    Needed  = &Req->DATA.SET_INFORMATION.BytesNeeded;

  *Read   = 0u;
  *Needed = 0u;

  switch (Oid) {
    case OID_DOT11_CURRENT_OPERATION_MODE: {
      const DOT11_CURRENT_OPERATION_MODE *Cur = (const DOT11_CURRENT_OPERATION_MODE *)InfoBuf;
      *Needed = sizeof (*Cur);
      if (InfoLen < sizeof (*Cur)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      if (Cur->uCurrentOpMode != DOT11_OPERATION_MODE_EXTENSIBLE_STATION) {
        return NDIS_STATUS_INVALID_DATA;
      }
      St->CurrentOpMode = Cur->uCurrentOpMode;
      *Read = sizeof (*Cur);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_CURRENT_PACKET_FILTER:
      *Needed = sizeof (ULONG);
      if (InfoLen < sizeof (ULONG)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      St->Dot11PacketFilter = *(const ULONG *)InfoBuf;
      BcmOsLogPrint ("bcmwifi: DOT11 PACKET_FILTER=0x%08lx", St->Dot11PacketFilter);
      *Read = sizeof (ULONG);
      return NDIS_STATUS_SUCCESS;

    case OID_DOT11_CURRENT_PHY_ID: {
      *Needed = sizeof (ULONG);
      if (InfoLen < sizeof (ULONG)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      St->CurrentPhyId = (*(const ULONG *)InfoBuf < BCM_DOT11_NUM_PHYS) ? *(const ULONG *)InfoBuf : 0u;
      *Read = sizeof (ULONG);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_DESIRED_PHY_LIST: {
      const DOT11_PHY_ID_LIST *List = (const DOT11_PHY_ID_LIST *)InfoBuf;
      ULONG Cnt;
      *Needed = FIELD_OFFSET (DOT11_PHY_ID_LIST, dot11PhyId);
      if (InfoLen < *Needed) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      Cnt = (List->uNumOfEntries <= RTL_NUMBER_OF (St->DesiredPhyIds)) ? List->uNumOfEntries : RTL_NUMBER_OF (St->DesiredPhyIds);
      if (Cnt > 0u) {
        RtlCopyMemory (St->DesiredPhyIds, List->dot11PhyId, Cnt * sizeof (ULONG));
        St->DesiredPhyCount = Cnt;
      }
      *Read = InfoLen;
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_NIC_POWER_STATE: {
      *Needed = sizeof (BOOLEAN);
      if (InfoLen < sizeof (BOOLEAN)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      St->NicPowerState = *(const BOOLEAN *)InfoBuf;
      *Read = sizeof (BOOLEAN);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_AUTO_CONFIG_ENABLED:
      *Needed = sizeof (ULONG);
      if (InfoLen < sizeof (ULONG)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      St->AutoConfigEnabled = *(const ULONG *)InfoBuf;
      *Read = sizeof (ULONG);
      return NDIS_STATUS_SUCCESS;

    case OID_DOT11_POWER_MGMT_REQUEST:
      *Needed = sizeof (ULONG);
      if (InfoLen < sizeof (ULONG)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      St->PowerMgmtLevel = *(const ULONG *)InfoBuf;
      *Read = sizeof (ULONG);
      return NDIS_STATUS_SUCCESS;

    case OID_DOT11_MEDIA_STREAMING_ENABLED:
      *Needed = sizeof (BOOLEAN);
      if (InfoLen < sizeof (BOOLEAN)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      St->MediaStreaming = *(const BOOLEAN *)InfoBuf;
      *Read = sizeof (BOOLEAN);
      return NDIS_STATUS_SUCCESS;

    case OID_DOT11_UNREACHABLE_DETECTION_THRESHOLD:
      *Needed = sizeof (ULONG);
      if (InfoLen < sizeof (ULONG)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      St->UnreachableThreshold = *(const ULONG *)InfoBuf;
      *Read = sizeof (ULONG);
      return NDIS_STATUS_SUCCESS;

    case OID_DOT11_HIDDEN_NETWORK_ENABLED:
      *Needed = sizeof (BOOLEAN);
      if (InfoLen < sizeof (BOOLEAN)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      St->HiddenNetwork = *(const BOOLEAN *)InfoBuf;
      *Read = sizeof (BOOLEAN);
      return NDIS_STATUS_SUCCESS;

    case OID_DOT11_SAFE_MODE_ENABLED:
      *Needed = sizeof (BOOLEAN);
      if (InfoLen < sizeof (BOOLEAN)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      St->SafeMode = *(const BOOLEAN *)InfoBuf;
      *Read = sizeof (BOOLEAN);
      return NDIS_STATUS_SUCCESS;

    case OID_DOT11_SAFE_MODE_HT_ENABLED:
      *Needed = sizeof (BOOLEAN);
      if (InfoLen < sizeof (BOOLEAN)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      St->SafeModeHt = *(const BOOLEAN *)InfoBuf;
      *Read = sizeof (BOOLEAN);
      return NDIS_STATUS_SUCCESS;

    case OID_DOT11_EXCLUDE_UNENCRYPTED:
      *Needed = sizeof (BOOLEAN);
      if (InfoLen < sizeof (BOOLEAN)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      St->ExcludeUnencrypted = *(const BOOLEAN *)InfoBuf;
      BcmOsLogPrint ("bcmwifi: DOT11 EXCLUDE_UNENCRYPTED=%u", St->ExcludeUnencrypted ? 1u : 0u);
      *Read = sizeof (BOOLEAN);
      return NDIS_STATUS_SUCCESS;

    case OID_DOT11_UNICAST_USE_GROUP_ENABLED:
      *Needed = sizeof (BOOLEAN);
      if (InfoLen < sizeof (BOOLEAN)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      St->UnicastUseGroup = *(const BOOLEAN *)InfoBuf;
      *Read = sizeof (BOOLEAN);
      return NDIS_STATUS_SUCCESS;

    case OID_DOT11_DESIRED_BSS_TYPE:
      *Needed = sizeof (DOT11_BSS_TYPE);
      if (InfoLen < sizeof (DOT11_BSS_TYPE)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      St->DesiredBssType = *(const DOT11_BSS_TYPE *)InfoBuf;
      *Read = sizeof (DOT11_BSS_TYPE);
      return NDIS_STATUS_SUCCESS;

    case OID_DOT11_DESIRED_SSID_LIST: {
      const DOT11_SSID_LIST *List = (const DOT11_SSID_LIST *)InfoBuf;
      CHAR SafeSsid[33];
      *Needed = sizeof (*List);
      if (InfoLen < FIELD_OFFSET (DOT11_SSID_LIST, SSIDs)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      if ((List->uNumOfEntries > 0u) && (InfoLen >= sizeof (*List))) {
        St->DesiredSsid = List->SSIDs[0];
        if (St->DesiredSsid.uSSIDLength > DOT11_SSID_MAX_LENGTH) {
          St->DesiredSsid.uSSIDLength = DOT11_SSID_MAX_LENGTH;
        }
      } else {
        RtlZeroMemory (&St->DesiredSsid, sizeof (St->DesiredSsid));
      }
      RtlZeroMemory (SafeSsid, sizeof (SafeSsid));
      for (ULONG i = 0u; i < St->DesiredSsid.uSSIDLength; i++) {
        UCHAR c = St->DesiredSsid.ucSSID[i];
        SafeSsid[i] = ((c >= 0x20u) && (c <= 0x7Eu)) ? (CHAR)c : '?';
      }
      BcmOsLogPrint ("bcmwifi: DOT11 DESIRED_SSID len=%lu \"%s\"",
                     St->DesiredSsid.uSSIDLength, SafeSsid);
      *Read = InfoLen;
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_DESIRED_BSSID_LIST: {
      const DOT11_BSSID_LIST *List = (const DOT11_BSSID_LIST *)InfoBuf;
      *Needed = FIELD_OFFSET (DOT11_BSSID_LIST, BSSIDs);
      if (InfoLen < *Needed) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      St->HasDesiredBssid = FALSE;
      RtlZeroMemory (St->DesiredBssid, sizeof (St->DesiredBssid));
      if ((List->uNumOfEntries > 0u) && (InfoLen >= sizeof (*List))) {
        BOOLEAN AllZero = TRUE, AllFf = TRUE;
        for (ULONG k = 0u; k < 6u; k++) {
          if (List->BSSIDs[0][k] != 0x00u) { AllZero = FALSE; }
          if (List->BSSIDs[0][k] != 0xFFu) { AllFf = FALSE; }
        }
        if (!AllZero && !AllFf) {
          RtlCopyMemory (St->DesiredBssid, List->BSSIDs[0], 6u);
          St->HasDesiredBssid = TRUE;
        }
      }
      BcmOsLogPrint ("bcmwifi: DOT11 DESIRED_BSSID has=%u %02x:%02x:%02x:%02x:%02x:%02x",
                     St->HasDesiredBssid ? 1u : 0u,
                     St->DesiredBssid[0], St->DesiredBssid[1], St->DesiredBssid[2],
                     St->DesiredBssid[3], St->DesiredBssid[4], St->DesiredBssid[5]);
      *Read = InfoLen;
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_ENABLED_AUTHENTICATION_ALGORITHM: {
      const DOT11_AUTH_ALGORITHM_LIST *List = (const DOT11_AUTH_ALGORITHM_LIST *)InfoBuf;
      *Needed = sizeof (*List);
      if (InfoLen < FIELD_OFFSET (DOT11_AUTH_ALGORITHM_LIST, AlgorithmIds)) {
        return NDIS_STATUS_BUFFER_TOO_SHORT;
      }
      if ((List->uNumOfEntries > 0u) && (InfoLen >= sizeof (*List))) {
        St->EnabledAuth = List->AlgorithmIds[0];
      }
      BcmOsLogPrint ("bcmwifi: DOT11 ENABLED_AUTH cnt=%lu algo=0x%lx",
                     List->uNumOfEntries, (ULONG)St->EnabledAuth);
      *Read = InfoLen;
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_ENABLED_UNICAST_CIPHER_ALGORITHM: {
      const DOT11_CIPHER_ALGORITHM_LIST *List = (const DOT11_CIPHER_ALGORITHM_LIST *)InfoBuf;
      *Needed = sizeof (*List);
      if (InfoLen < FIELD_OFFSET (DOT11_CIPHER_ALGORITHM_LIST, AlgorithmIds)) {
        return NDIS_STATUS_BUFFER_TOO_SHORT;
      }
      if ((List->uNumOfEntries > 0u) && (InfoLen >= sizeof (*List))) {
        St->EnabledUnicastCipher = List->AlgorithmIds[0];
      }
      BcmOsLogPrint ("bcmwifi: DOT11 ENABLED_UCAST cnt=%lu algo=0x%lx",
                     List->uNumOfEntries, (ULONG)St->EnabledUnicastCipher);
      *Read = InfoLen;
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_ENABLED_MULTICAST_CIPHER_ALGORITHM: {
      const DOT11_CIPHER_ALGORITHM_LIST *List = (const DOT11_CIPHER_ALGORITHM_LIST *)InfoBuf;
      ULONG MaxCnt, Cnt = 0u;
      *Needed = FIELD_OFFSET (DOT11_CIPHER_ALGORITHM_LIST, AlgorithmIds);
      if (InfoLen < *Needed) {
        return NDIS_STATUS_BUFFER_TOO_SHORT;
      }
      MaxCnt = (InfoLen - FIELD_OFFSET (DOT11_CIPHER_ALGORITHM_LIST, AlgorithmIds)) /
               sizeof (DOT11_CIPHER_ALGORITHM);
      Cnt = (List->uNumOfEntries < MaxCnt) ? List->uNumOfEntries : MaxCnt;
      if (Cnt > BCM_DOT11_MAX_MCAST_ALGOS) {
        Cnt = BCM_DOT11_MAX_MCAST_ALGOS;
      }
      if (Cnt > 0u) {
        RtlCopyMemory (St->EnabledMulticastCiphers, List->AlgorithmIds, Cnt * sizeof (DOT11_CIPHER_ALGORITHM));
        St->EnabledMulticastCount  = Cnt;
        St->EnabledMulticastCipher = List->AlgorithmIds[0];
      } else {
        St->EnabledMulticastCount  = 1u;
        St->EnabledMulticastCiphers[0] = DOT11_CIPHER_ALGO_NONE;
        St->EnabledMulticastCipher     = DOT11_CIPHER_ALGO_NONE;
      }
      BcmOsLogPrint ("bcmwifi: DOT11 ENABLED_MCAST cnt=%lu first=0x%lx",
                     St->EnabledMulticastCount, (ULONG)St->EnabledMulticastCipher);
      *Read = InfoLen;
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_CIPHER_DEFAULT_KEY_ID:
      *Needed = sizeof (ULONG);
      if (InfoLen < sizeof (ULONG)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      St->DefaultKeyId = *(const ULONG *)InfoBuf;
      BcmOsLogPrint ("bcmwifi: DOT11 DEFAULT_KEY_ID=%lu", St->DefaultKeyId);
      *Read = sizeof (ULONG);
      return NDIS_STATUS_SUCCESS;

    case OID_DOT11_MULTICAST_LIST: {
      ULONG Cnt;
      if ((InfoLen % 6u) != 0u) { return NDIS_STATUS_INVALID_LENGTH; }
      Cnt = InfoLen / 6u;
      if (Cnt > MaxMcastList) { return NDIS_STATUS_MULTICAST_FULL; }
      if (Cnt > 0u) {
        RtlCopyMemory (McastList, InfoBuf, Cnt * 6u);
      }
      *McastCount = Cnt;
      *Read = InfoLen;
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_PRIVACY_EXEMPTION_LIST: {
      const DOT11_PRIVACY_EXEMPTION_LIST *List = (const DOT11_PRIVACY_EXEMPTION_LIST *)InfoBuf;
      ULONG MaxCnt, Cnt;
      *Needed = FIELD_OFFSET (DOT11_PRIVACY_EXEMPTION_LIST, PrivacyExemptionEntries);
      if (InfoLen < *Needed) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      MaxCnt = (InfoLen - *Needed) / sizeof (DOT11_PRIVACY_EXEMPTION);
      Cnt = (List->uNumOfEntries < MaxCnt) ? List->uNumOfEntries : MaxCnt;
      if (Cnt > BCM_DOT11_MAX_EXEMPTIONS) { Cnt = BCM_DOT11_MAX_EXEMPTIONS; }
      St->PrivacyExemptionCount = Cnt;
      if (Cnt > 0u) {
        RtlCopyMemory (St->PrivacyExemptions, List->PrivacyExemptionEntries, Cnt * sizeof (DOT11_PRIVACY_EXEMPTION));
      }
      BcmOsLogPrint ("bcmwifi: DOT11 PRIVACY_EXEMPT cnt=%lu", Cnt);
      *Read = InfoLen;
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_ASSOCIATION_PARAMS: {
      const DOT11_ASSOCIATION_PARAMS *Ap = (const DOT11_ASSOCIATION_PARAMS *)InfoBuf;
      *Needed = sizeof (*Ap);
      if (InfoLen < sizeof (*Ap)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      St->ExtraAssocIesLen = 0u;
      if ((Ap->uAssocRequestIEsLength > 0u) &&
          (Ap->uAssocRequestIEsOffset <= InfoLen) &&
          ((InfoLen - Ap->uAssocRequestIEsOffset) >= Ap->uAssocRequestIEsLength)) {
        ULONG CopyLen = (Ap->uAssocRequestIEsLength <= BCM_DOT11_MAX_EXTRA_IES)
                        ? Ap->uAssocRequestIEsLength
                        : BCM_DOT11_MAX_EXTRA_IES;
        RtlCopyMemory (St->ExtraAssocIes, (const UCHAR *)InfoBuf + Ap->uAssocRequestIEsOffset, CopyLen);
        St->ExtraAssocIesLen = CopyLen;
      }
      BcmOsLogPrint ("bcmwifi: DOT11 ASSOC_PARAMS ie_len=%lu", St->ExtraAssocIesLen);
      *Read = InfoLen;
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_PORT_STATE_NOTIFICATION: {
      const DOT11_PORT_STATE_NOTIFICATION *Ps = (const DOT11_PORT_STATE_NOTIFICATION *)InfoBuf;
      *Needed = sizeof (*Ps);
      if (InfoLen < sizeof (*Ps)) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      St->PortAuthorized = Ps->bOpen;
      BcmOsLogPrint ("bcmwifi: DOT11 PORT_STATE open=%u peer=%02x:%02x:%02x:%02x:%02x:%02x",
                     Ps->bOpen ? 1u : 0u,
                     Ps->PeerMac[0], Ps->PeerMac[1], Ps->PeerMac[2],
                     Ps->PeerMac[3], Ps->PeerMac[4], Ps->PeerMac[5]);
      *Read = sizeof (*Ps);
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_CIPHER_KEY_MAPPING_KEY: {
      const DOT11_BYTE_ARRAY *Arr = (const DOT11_BYTE_ARRAY *)InfoBuf;
      ULONG FixedArr = FIELD_OFFSET (DOT11_BYTE_ARRAY, ucBuffer);
      ULONG EntryHdr = FIELD_OFFSET (DOT11_CIPHER_KEY_MAPPING_KEY_VALUE, ucKey);
      ULONG Off = 0u, EntryCnt = 0u, Pos = 0u;
      KIRQL Irql;

      *Needed = FixedArr;
      if (InfoLen < FixedArr) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      if (Arr->uNumOfBytes > (InfoLen - FixedArr)) { return NDIS_STATUS_INVALID_LENGTH; }
      if (Arr->uNumOfBytes == 0u) {
        *Read = InfoLen;
        return NDIS_STATUS_SUCCESS;
      }

      // Passe 1 : valider et compter les entrees sans muter la file.
      while (Off < Arr->uNumOfBytes) {
        const DOT11_CIPHER_KEY_MAPPING_KEY_VALUE *Kv;
        ULONG Step;
        if ((Arr->uNumOfBytes - Off) < EntryHdr) { return NDIS_STATUS_INVALID_LENGTH; }
        Kv   = (const DOT11_CIPHER_KEY_MAPPING_KEY_VALUE *)(Arr->ucBuffer + Off);
        Step = EntryHdr + Kv->usKeyLength;
        if ((Step < EntryHdr) || ((Arr->uNumOfBytes - Off) < Step)) {
          return NDIS_STATUS_INVALID_LENGTH;
        }
        EntryCnt++;
        Off += Step;
      }

      KeAcquireSpinLock (&St->KeyOpLock, &Irql);
      if ((St->KeyOpCount + EntryCnt) > BCM_DOT11_MAX_KEY_OPS) {
        KeReleaseSpinLock (&St->KeyOpLock, Irql);
        BcmOsLogPrint ("bcmwifi: DOT11 KEY_MAPPING queue full (%lu+%lu)", St->KeyOpCount, EntryCnt);
        return NDIS_STATUS_RESOURCES;
      }

      Off = 0u;
      for (ULONG Idx = 0u; Idx < EntryCnt; Idx++) {
        const DOT11_CIPHER_KEY_MAPPING_KEY_VALUE *Kv =
          (const DOT11_CIPHER_KEY_MAPPING_KEY_VALUE *)(Arr->ucBuffer + Off);
        BCM_DOT11_KEY_OP Op;
        BOOLEAN ParseOk = TRUE;

        RtlZeroMemory (&Op, sizeof (Op));
        Op.Index      = 0u;
        Op.BcmFlags   = 0u;
        Op.IsDelete   = Kv->bDelete;
        Op.HasPeerMac = TRUE;
        RtlCopyMemory (Op.PeerMac, Kv->PeerMacAddr, 6u);

        if (!Kv->bDelete) {
          if (Kv->AlgorithmId == DOT11_CIPHER_ALGO_CCMP) {
            const DOT11_KEY_ALGO_CCMP *Ccmp = (const DOT11_KEY_ALGO_CCMP *)Kv->ucKey;
            ULONG MinSz = FIELD_OFFSET (DOT11_KEY_ALGO_CCMP, ucCCMPKey);
            if ((Kv->usKeyLength >= MinSz) &&
                (Ccmp->ulCCMPKeyLength == 16u) &&
                ((Kv->usKeyLength - MinSz) >= 16u)) {
              Op.BcmAlgo = CRYPTO_ALGO_AES_CCM;
              Op.KeyLen  = 16u;
              RtlCopyMemory (Op.KeyData, Ccmp->ucCCMPKey, 16u);
              Op.HasRxIv = TRUE;
              RtlCopyMemory (Op.RxIv, Ccmp->ucIV48Counter, 6u);
            } else {
              ParseOk = FALSE;
            }
          } else if (Kv->AlgorithmId == DOT11_CIPHER_ALGO_TKIP) {
            const DOT11_KEY_ALGO_TKIP_MIC *Tkip = (const DOT11_KEY_ALGO_TKIP_MIC *)Kv->ucKey;
            ULONG MinSz = FIELD_OFFSET (DOT11_KEY_ALGO_TKIP_MIC, ucTKIPMICKeys);
            if ((Kv->usKeyLength >= MinSz) &&
                (Tkip->ulTKIPKeyLength == 16u) &&
                (Tkip->ulMICKeyLength == 16u) &&
                ((Kv->usKeyLength - MinSz) >= 32u)) {
              Op.BcmAlgo = CRYPTO_ALGO_TKIP;
              Op.KeyLen  = 32u;
              RtlCopyMemory (Op.KeyData, Tkip->ucTKIPMICKeys, 32u);
              Op.HasRxIv = TRUE;
              RtlCopyMemory (Op.RxIv, Tkip->ucIV48Counter, 6u);
            } else {
              ParseOk = FALSE;
            }
          } else if ((Kv->AlgorithmId == DOT11_CIPHER_ALGO_WEP40) && (Kv->usKeyLength == 5u)) {
            Op.BcmAlgo = CRYPTO_ALGO_WEP1;
            Op.KeyLen  = 5u;
            RtlCopyMemory (Op.KeyData, Kv->ucKey, 5u);
          } else if ((Kv->AlgorithmId == DOT11_CIPHER_ALGO_WEP104) && (Kv->usKeyLength == 13u)) {
            Op.BcmAlgo = CRYPTO_ALGO_WEP128;
            Op.KeyLen  = 13u;
            RtlCopyMemory (Op.KeyData, Kv->ucKey, 13u);
          } else {
            ParseOk = FALSE;
          }
        }

        if (!ParseOk) {
          // Ne jamais laisser de cle partielle en cas d'erreur de format.
          RtlSecureZeroMemory (&Op, sizeof (Op));
          KeReleaseSpinLock (&St->KeyOpLock, Irql);
          BcmOsLogPrint ("bcmwifi: DOT11 KEY_MAPPING bad algo=0x%lx len=%u",
                         (ULONG)Kv->AlgorithmId, (ULONG)Kv->usKeyLength);
          return NDIS_STATUS_INVALID_DATA;
        }

        BcmOsLogPrint ("bcmwifi: DOT11 KEY_MAPPING algo=0x%lx dir=%u del=%u klen=%lu peer=%02x:%02x:%02x:%02x:%02x:%02x",
                       (ULONG)Kv->AlgorithmId, (ULONG)Kv->Direction, Kv->bDelete ? 1u : 0u, Op.KeyLen,
                       Kv->PeerMacAddr[0], Kv->PeerMacAddr[1], Kv->PeerMacAddr[2],
                       Kv->PeerMacAddr[3], Kv->PeerMacAddr[4], Kv->PeerMacAddr[5]);

        if (Idx == (EntryCnt - 1u)) {
          Op.PendingReq = Req;
        }
        Pos = St->KeyOpTail;
        St->KeyOps[Pos] = Op;
        St->KeyOpTail   = (Pos + 1u) % BCM_DOT11_MAX_KEY_OPS;
        St->KeyOpCount++;
        RtlSecureZeroMemory (&Op, sizeof (Op));
        Off += EntryHdr + Kv->usKeyLength;
      }
      KeReleaseSpinLock (&St->KeyOpLock, Irql);

      *Read = InfoLen;
      if (IoWakeEvent != NULL) {
        KeSetEvent (IoWakeEvent, 0, FALSE);
      }
      return NDIS_STATUS_PENDING;
    }

    case OID_DOT11_CIPHER_DEFAULT_KEY: {
      const DOT11_CIPHER_DEFAULT_KEY_VALUE *Dk = (const DOT11_CIPHER_DEFAULT_KEY_VALUE *)InfoBuf;
      ULONG MinHdr = FIELD_OFFSET (DOT11_CIPHER_DEFAULT_KEY_VALUE, ucKey);
      BCM_DOT11_KEY_OP Op;
      KIRQL Irql;
      ULONG Pos;
      BOOLEAN ParseOk = TRUE;

      *Needed = MinHdr;
      if (InfoLen < MinHdr) { return NDIS_STATUS_BUFFER_TOO_SHORT; }
      if ((InfoLen - MinHdr) < Dk->usKeyLength) { return NDIS_STATUS_INVALID_LENGTH; }

      RtlZeroMemory (&Op, sizeof (Op));
      Op.Index    = Dk->uKeyIndex;
      Op.BcmFlags = WL_PRIMARY_KEY;
      Op.IsDelete = Dk->bDelete;

      if (!Dk->bDelete) {
        if (Dk->AlgorithmId == DOT11_CIPHER_ALGO_CCMP) {
          const DOT11_KEY_ALGO_CCMP *Ccmp = (const DOT11_KEY_ALGO_CCMP *)Dk->ucKey;
          ULONG MinSz = FIELD_OFFSET (DOT11_KEY_ALGO_CCMP, ucCCMPKey);
          if ((Dk->usKeyLength >= MinSz) &&
              (Ccmp->ulCCMPKeyLength == 16u) &&
              ((Dk->usKeyLength - MinSz) >= 16u)) {
            Op.BcmAlgo = CRYPTO_ALGO_AES_CCM;
            Op.KeyLen  = 16u;
            RtlCopyMemory (Op.KeyData, Ccmp->ucCCMPKey, 16u);
            Op.HasRxIv = TRUE;
            RtlCopyMemory (Op.RxIv, Ccmp->ucIV48Counter, 6u);
          } else {
            ParseOk = FALSE;
          }
        } else if (Dk->AlgorithmId == DOT11_CIPHER_ALGO_TKIP) {
          const DOT11_KEY_ALGO_TKIP_MIC *Tkip = (const DOT11_KEY_ALGO_TKIP_MIC *)Dk->ucKey;
          ULONG MinSz = FIELD_OFFSET (DOT11_KEY_ALGO_TKIP_MIC, ucTKIPMICKeys);
          if ((Dk->usKeyLength >= MinSz) &&
              (Tkip->ulTKIPKeyLength == 16u) &&
              (Tkip->ulMICKeyLength == 16u) &&
              ((Dk->usKeyLength - MinSz) >= 32u)) {
            Op.BcmAlgo = CRYPTO_ALGO_TKIP;
            Op.KeyLen  = 32u;
            RtlCopyMemory (Op.KeyData, Tkip->ucTKIPMICKeys, 32u);
            Op.HasRxIv = TRUE;
            RtlCopyMemory (Op.RxIv, Tkip->ucIV48Counter, 6u);
          } else {
            ParseOk = FALSE;
          }
        } else if ((Dk->AlgorithmId == DOT11_CIPHER_ALGO_WEP40) && (Dk->usKeyLength == 5u)) {
          Op.BcmAlgo = CRYPTO_ALGO_WEP1;
          Op.KeyLen  = 5u;
          RtlCopyMemory (Op.KeyData, Dk->ucKey, 5u);
        } else if ((Dk->AlgorithmId == DOT11_CIPHER_ALGO_WEP104) && (Dk->usKeyLength == 13u)) {
          Op.BcmAlgo = CRYPTO_ALGO_WEP128;
          Op.KeyLen  = 13u;
          RtlCopyMemory (Op.KeyData, Dk->ucKey, 13u);
        } else {
          ParseOk = FALSE;
        }
      }

      if (!ParseOk) {
        RtlSecureZeroMemory (&Op, sizeof (Op));
        BcmOsLogPrint ("bcmwifi: DOT11 DEFAULT_KEY bad idx=%lu algo=0x%lx len=%u",
                       Dk->uKeyIndex, (ULONG)Dk->AlgorithmId, (ULONG)Dk->usKeyLength);
        return NDIS_STATUS_INVALID_DATA;
      }

      KeAcquireSpinLock (&St->KeyOpLock, &Irql);
      if (St->KeyOpCount >= BCM_DOT11_MAX_KEY_OPS) {
        KeReleaseSpinLock (&St->KeyOpLock, Irql);
        RtlSecureZeroMemory (&Op, sizeof (Op));
        return NDIS_STATUS_RESOURCES;
      }
      Op.PendingReq = Req;
      Pos = St->KeyOpTail;
      St->KeyOps[Pos] = Op;
      St->KeyOpTail   = (Pos + 1u) % BCM_DOT11_MAX_KEY_OPS;
      St->KeyOpCount++;
      KeReleaseSpinLock (&St->KeyOpLock, Irql);

      BcmOsLogPrint ("bcmwifi: DOT11 DEFAULT_KEY idx=%lu algo=0x%lx del=%u klen=%lu",
                     Dk->uKeyIndex, (ULONG)Dk->AlgorithmId, Dk->bDelete ? 1u : 0u, Op.KeyLen);
      RtlSecureZeroMemory (&Op, sizeof (Op));

      *Read = InfoLen;
      if (IoWakeEvent != NULL) {
        KeSetEvent (IoWakeEvent, 0, FALSE);
      }
      return NDIS_STATUS_PENDING;
    }

    case OID_DOT11_EXCLUDED_MAC_ADDRESS_LIST:
    case OID_DOT11_PMKID_LIST:
    case OID_DOT11_IBSS_PARAMS:
    case OID_DOT11_DESIRED_COUNTRY_OR_REGION_STRING:
    case OID_DOT11_RTS_THRESHOLD:
    case OID_DOT11_FRAGMENTATION_THRESHOLD:
      *Read = InfoLen;
      return NDIS_STATUS_SUCCESS;

    case OID_DOT11_FLUSH_BSS_LIST:
      BcmHwFlushBssList (Hw);
      *Read = InfoLen;
      return NDIS_STATUS_SUCCESS;

    case OID_DOT11_SCAN_REQUEST: {
      const DOT11_SCAN_REQUEST_V2 *ReqV2 = (const DOT11_SCAN_REQUEST_V2 *)InfoBuf;
      ULONG BufOff = FIELD_OFFSET (DOT11_SCAN_REQUEST_V2, ucBuffer);
      ULONG BufLen;
      *Needed = sizeof (*ReqV2);
      if (InfoLen < BufOff) {
        return NDIS_STATUS_BUFFER_TOO_SHORT;
      }
      BufLen = InfoLen - BufOff;
      St->ScanSsidLen = 0u;
      if ((ReqV2->uNumOfdot11SSIDs > 0u) &&
          (ReqV2->udot11SSIDsOffset <= BufLen) &&
          ((BufLen - ReqV2->udot11SSIDsOffset) >= sizeof (DOT11_SSID))) {
        const DOT11_SSID *Ssid = (const DOT11_SSID *)(ReqV2->ucBuffer + ReqV2->udot11SSIDsOffset);
        if ((Ssid->uSSIDLength > 0u) && (Ssid->uSSIDLength <= 32u)) {
          RtlCopyMemory (St->ScanSsid, Ssid->ucSSID, Ssid->uSSIDLength);
          St->ScanSsidLen = Ssid->uSSIDLength;
        }
      }
      St->ScanRequestId = Req->RequestId;
      InterlockedExchange (&St->ScanRequested, 1);
      if (IoWakeEvent != NULL) {
        KeSetEvent (IoWakeEvent, 0, FALSE);
      }
      *Read = InfoLen;
      return NDIS_STATUS_SUCCESS;
    }

    case OID_DOT11_CONNECT_REQUEST:
      BcmOsLogPrint ("bcmwifi: DOT11 CONNECT_REQUEST ssid_len=%lu auth=0x%lx ucast=0x%lx mcast=0x%lx",
                     St->DesiredSsid.uSSIDLength,
                     (ULONG)St->EnabledAuth,
                     (ULONG)St->EnabledUnicastCipher,
                     (ULONG)St->EnabledMulticastCipher);
      InterlockedExchange (&St->ConnectRequested, 1);
      if (IoWakeEvent != NULL) {
        KeSetEvent (IoWakeEvent, 0, FALSE);
      }
      *Read = InfoLen;
      return NDIS_STATUS_SUCCESS;

    case OID_DOT11_DISCONNECT_REQUEST:
      BcmOsLogPrint ("bcmwifi: DOT11 DISCONNECT_REQUEST");
      InterlockedExchange (&St->DisconnectRequested, 1);
      if (IoWakeEvent != NULL) {
        KeSetEvent (IoWakeEvent, 0, FALSE);
      }
      *Read = InfoLen;
      return NDIS_STATUS_SUCCESS;

    default:
      BcmOsLogPrint ("bcmwifi: DOT11 unhandled SET OID=0x%08lx", Oid);
      return NDIS_STATUS_NOT_SUPPORTED;
  }
}

NDIS_STATUS
BcmDot11HandleSetOid (
  PBCM_DOT11_STATE  St,
  PBCM_HW_CTX       Hw,
  UCHAR             McastList[][6],
  PULONG            McastCount,
  ULONG             MaxMcastList,
  KEVENT            *IoWakeEvent,
  PNDIS_OID_REQUEST Req
  )
{
  NDIS_STATUS Status = HandleDot11SetInner (St, Hw, McastList, McastCount, MaxMcastList, IoWakeEvent, Req);
  if (St->OidTraceCount < 32u) {
    St->OidTraceCount++;
    BcmOsLogPrint ("bcmwifi: DOT11 S #%lu OID=0x%08lx -> 0x%08lx",
                   St->OidTraceCount, Req->DATA.SET_INFORMATION.Oid, Status);
  }
  return Status;
}

NDIS_STATUS
BcmDot11HandleMethodOid (
  PBCM_DOT11_STATE  St,
  PBCM_HW_CTX       Hw,
  KEVENT            *IoWakeEvent,
  PNDIS_OID_REQUEST Req
  )
{
  NDIS_OID Oid     = Req->DATA.METHOD_INFORMATION.Oid;
  PVOID    InfoBuf = Req->DATA.METHOD_INFORMATION.InformationBuffer;
  ULONG    InLen   = Req->DATA.METHOD_INFORMATION.InputBufferLength;
  ULONG    OutLen  = Req->DATA.METHOD_INFORMATION.OutputBufferLength;
  PUINT    Written = &Req->DATA.METHOD_INFORMATION.BytesWritten;
  PUINT    Read    = &Req->DATA.METHOD_INFORMATION.BytesRead;
  PUINT    Needed  = &Req->DATA.METHOD_INFORMATION.BytesNeeded;
  NDIS_STATUS Status;

  *Written = 0u;
  *Read    = 0u;
  *Needed  = 0u;

  if (Oid == OID_DOT11_RESET_REQUEST) {
    const DOT11_RESET_REQUEST *ResetReq = (const DOT11_RESET_REQUEST *)InfoBuf;
    PDOT11_STATUS_INDICATION   Confirm  = (PDOT11_STATUS_INDICATION)InfoBuf;
    BOOLEAN                    SetDef;

    if (InLen < sizeof (DOT11_RESET_REQUEST)) {
      *Needed = sizeof (DOT11_RESET_REQUEST);
      Status = NDIS_STATUS_BUFFER_TOO_SHORT;
    } else if (OutLen < sizeof (DOT11_STATUS_INDICATION)) {
      *Needed = sizeof (DOT11_STATUS_INDICATION);
      Status = NDIS_STATUS_BUFFER_TOO_SHORT;
    } else {
      SetDef = ResetReq->bSetDefaultMIB;
      BcmOsLogPrint ("bcmwifi: DOT11 RESET_REQUEST type=%lu setdef=%u",
                     (ULONG)ResetReq->dot11ResetType, SetDef ? 1u : 0u);
      if (St->Associated || St->Connecting) {
        InterlockedExchange (&St->ResetHwRequested, 1);
        if (IoWakeEvent != NULL) {
          KeSetEvent (IoWakeEvent, 0, FALSE);
        }
      }
      if (SetDef) {
        ResetMibDefaults (St);
      }
      // Ne pas vider BssCache sur RESET_REQUEST : wlansvc reset juste avant CONNECT_REQUEST
      // sans refaire de scan, et BcmHwFindBestBss a besoin du BSS pour ASSOC_START et RSN IE.

      Confirm->uStatusType = DOT11_STATUS_RESET_CONFIRM;
      Confirm->ndisStatus  = NDIS_STATUS_SUCCESS;
      *Read    = sizeof (DOT11_RESET_REQUEST);
      *Written = sizeof (DOT11_STATUS_INDICATION);
      Status   = NDIS_STATUS_SUCCESS;
    }
  } else if (Oid == OID_DOT11_ENUM_BSS_LIST) {
    // nwifi.sys (RT 8.1) sends ENUM_BSS_LIST as a METHOD request (OID 0x0e010179,
    // seen on hardware 13/12). The input buffer carries no parameters: answer
    // with the same DOT11_BYTE_ARRAY as the QUERY path, written into the output.
    Status = HandleEnumBssList (St, Hw, InfoBuf, OutLen, Written, Needed);
    if (Status == NDIS_STATUS_SUCCESS) {
      *Read = InLen;
    }
  } else {
    BcmOsLogPrint ("bcmwifi: DOT11 unhandled METHOD OID=0x%08lx", Oid);
    Status = NDIS_STATUS_NOT_SUPPORTED;
  }

  if (St->OidTraceCount < 32u) {
    St->OidTraceCount++;
    BcmOsLogPrint ("bcmwifi: DOT11 M #%lu OID=0x%08lx -> 0x%08lx", St->OidTraceCount, Oid, Status);
  }
  return Status;
}

BOOLEAN
BcmDot11PopKeyOp (PBCM_DOT11_STATE St, PBCM_DOT11_KEY_OP OutOp)
{
  KIRQL   Irql;
  BOOLEAN HasOp = FALSE;

  if ((St == NULL) || (OutOp == NULL)) {
    return FALSE;
  }
  KeAcquireSpinLock (&St->KeyOpLock, &Irql);
  if (St->KeyOpCount > 0u) {
    *OutOp = St->KeyOps[St->KeyOpHead];
    RtlSecureZeroMemory (&St->KeyOps[St->KeyOpHead], sizeof (St->KeyOps[0]));
    St->KeyOpHead = (St->KeyOpHead + 1u) % BCM_DOT11_MAX_KEY_OPS;
    St->KeyOpCount--;
    HasOp = TRUE;
  }
  KeReleaseSpinLock (&St->KeyOpLock, Irql);
  return HasOp;
}

VOID
BcmDot11AbortAllKeyOps (PBCM_DOT11_STATE St, NDIS_HANDLE AdapterHandle, NDIS_STATUS AbortStatus)
{
  BCM_DOT11_KEY_OP Op;
  while (BcmDot11PopKeyOp (St, &Op)) {
    PNDIS_OID_REQUEST Req = Op.PendingReq;
    RtlSecureZeroMemory (&Op, sizeof (Op));
    if ((Req != NULL) && (AdapterHandle != NULL)) {
      NdisMOidRequestComplete (AdapterHandle, Req, AbortStatus);
    }
  }
}

DOT11_CIPHER_ALGORITHM
BcmDot11DetectGroupCipherFromIes (
  const UCHAR  *Ies,
  ULONG        IeLen
  )
{
  ULONG                  Pos = 0u;
  DOT11_CIPHER_ALGORITHM Wpa1Fallback = DOT11_CIPHER_ALGO_NONE;

  if ((Ies == NULL) || (IeLen < 8u)) {
    return DOT11_CIPHER_ALGO_NONE;
  }

  while ((Pos + 2u) <= IeLen) {
    UCHAR Id  = Ies[Pos];
    UCHAR Len = Ies[Pos + 1u];
    if ((Pos + 2u + Len) > IeLen) {
      break;
    }
    if ((Id == WLAN_EID_RSN) && (Len >= 6u)) {
      // Group Cipher Suite RSN : OUI 00-0F-AC, type 2 = TKIP, 4 = CCMP
      const UCHAR *Gcs = Ies + Pos + 4u;
      if ((Gcs[0] == 0x00u) && (Gcs[1] == 0x0Fu) && (Gcs[2] == 0xACu)) {
        if (Gcs[3] == 0x04u) { return DOT11_CIPHER_ALGO_CCMP; }
        if (Gcs[3] == 0x02u) { return DOT11_CIPHER_ALGO_TKIP; }
      }
    } else if ((Id == WLAN_EID_VENDOR) && (Len >= 10u) &&
               (Ies[Pos + 2u] == 0x00u) && (Ies[Pos + 3u] == 0x50u) &&
               (Ies[Pos + 4u] == 0xF2u) && (Ies[Pos + 5u] == 0x01u)) {
      // IE WPA1 (00-50-F2-01) : Group Cipher a Pos + 8
      const UCHAR *Gcs = Ies + Pos + 8u;
      if ((Gcs[0] == 0x00u) && (Gcs[1] == 0x50u) && (Gcs[2] == 0xF2u)) {
        if (Gcs[3] == 0x04u) { Wpa1Fallback = DOT11_CIPHER_ALGO_CCMP; }
        else if (Gcs[3] == 0x02u) { Wpa1Fallback = DOT11_CIPHER_ALGO_TKIP; }
      }
    }
    Pos += 2u + Len;
  }
  return Wpa1Fallback;
}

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
  )
{
  ULONG                  Wsec = 0u, WpaAuth = WPA_AUTH_DISABLED, IeLen = 0u;
  DOT11_CIPHER_ALGORITHM EffMcast = St->EnabledMulticastCipher;
  DOT11_CIPHER_ALGORITHM BssMcast = DOT11_CIPHER_ALGO_NONE;
  BOOLEAN                HasTkipMcast = FALSE, HasCcmpMcast = FALSE;
  BOOLEAN                IsWpa = (St->EnabledAuth == DOT11_AUTH_ALGO_RSNA_PSK) ||
                                 (St->EnabledAuth == DOT11_AUTH_ALGO_RSNA) ||
                                 (St->EnabledAuth == DOT11_AUTH_ALGO_WPA_PSK) ||
                                 (St->EnabledAuth == DOT11_AUTH_ALGO_WPA);

  for (ULONG i = 0u; i < St->EnabledMulticastCount; i++) {
    if (St->EnabledMulticastCiphers[i] == DOT11_CIPHER_ALGO_TKIP) { HasTkipMcast = TRUE; }
    if (St->EnabledMulticastCiphers[i] == DOT11_CIPHER_ALGO_CCMP) { HasCcmpMcast = TRUE; }
  }
  if (BssOpt != NULL) {
    BssMcast = BcmDot11DetectGroupCipherFromIes (BssOpt->Ies, BssOpt->IeLen);
  }

  if ((BssMcast == DOT11_CIPHER_ALGO_TKIP) && (HasTkipMcast || (!HasCcmpMcast && !HasTkipMcast))) {
    EffMcast = DOT11_CIPHER_ALGO_TKIP;
  } else if ((BssMcast == DOT11_CIPHER_ALGO_CCMP) && (HasCcmpMcast || (!HasCcmpMcast && !HasTkipMcast))) {
    EffMcast = DOT11_CIPHER_ALGO_CCMP;
  } else if (HasCcmpMcast) {
    EffMcast = DOT11_CIPHER_ALGO_CCMP;
  } else if (HasTkipMcast) {
    EffMcast = DOT11_CIPHER_ALGO_TKIP;
  }

  // En WPA/WPA2, MulticastCipher ne doit JAMAIS rester NONE (sinon nwifi.sys rejette ASSOC_COMPLETION).
  if (IsWpa && (EffMcast != DOT11_CIPHER_ALGO_CCMP) && (EffMcast != DOT11_CIPHER_ALGO_TKIP)) {
    EffMcast = ((St->EnabledUnicastCipher == DOT11_CIPHER_ALGO_CCMP) ||
                (St->EnabledUnicastCipher == DOT11_CIPHER_ALGO_TKIP))
               ? St->EnabledUnicastCipher
               : DOT11_CIPHER_ALGO_CCMP;
  }

  if (St->EnabledUnicastCipher == DOT11_CIPHER_ALGO_CCMP)      { Wsec |= AES_ENABLED; }
  else if (St->EnabledUnicastCipher == DOT11_CIPHER_ALGO_TKIP) { Wsec |= TKIP_ENABLED; }
  else if ((St->EnabledUnicastCipher == DOT11_CIPHER_ALGO_WEP40) ||
           (St->EnabledUnicastCipher == DOT11_CIPHER_ALGO_WEP104) ||
           (St->EnabledUnicastCipher == DOT11_CIPHER_ALGO_WEP)) {
    Wsec |= WEP_ENABLED;
  }
  if (HasTkipMcast || (EffMcast == DOT11_CIPHER_ALGO_TKIP)) { Wsec |= TKIP_ENABLED; }
  if (HasCcmpMcast || (EffMcast == DOT11_CIPHER_ALGO_CCMP)) { Wsec |= AES_ENABLED; }

  switch (St->EnabledAuth) {
    case DOT11_AUTH_ALGO_RSNA_PSK: WpaAuth = WPA2_AUTH_PSK; break;
    case DOT11_AUTH_ALGO_RSNA:     WpaAuth = WPA2_AUTH_UNSPECIFIED; break;
    case DOT11_AUTH_ALGO_WPA_PSK:  WpaAuth = WPA_AUTH_PSK; break;
    case DOT11_AUTH_ALGO_WPA:      WpaAuth = WPA_AUTH_UNSPECIFIED; break;
    default:                       WpaAuth = WPA_AUTH_DISABLED; break;
  }

  if ((WpaAuth == WPA2_AUTH_PSK) || (WpaAuth == WPA2_AUTH_UNSPECIFIED)) {
    if (OutCap >= 22u) {
      UCHAR Grp = (EffMcast == DOT11_CIPHER_ALGO_TKIP) ? 2u : 4u;
      UCHAR Pws = (St->EnabledUnicastCipher == DOT11_CIPHER_ALGO_TKIP) ? 2u : 4u;
      UCHAR Akm = (WpaAuth == WPA2_AUTH_PSK) ? 2u : 1u;
      UCHAR Rsn[22] = {
        WLAN_EID_RSN, 20u,
        0x01u, 0x00u,             // Version 1
        0x00u, 0x0Fu, 0xACu, Grp, // Group cipher
        0x01u, 0x00u,             // 1 pairwise cipher
        0x00u, 0x0Fu, 0xACu, Pws, // Pairwise cipher
        0x01u, 0x00u,             // 1 AKM suite
        0x00u, 0x0Fu, 0xACu, Akm, // AKM suite (PSK=2, 802.1X=1)
        0x00u, 0x00u              // RSN capabilities
      };
      RtlCopyMemory (OutWpaIe, Rsn, sizeof (Rsn));
      IeLen = sizeof (Rsn);
    }
  } else if ((WpaAuth == WPA_AUTH_PSK) || (WpaAuth == WPA_AUTH_UNSPECIFIED)) {
    if (OutCap >= 24u) {
      UCHAR Grp = (EffMcast == DOT11_CIPHER_ALGO_CCMP) ? 4u : 2u;
      UCHAR Pws = (St->EnabledUnicastCipher == DOT11_CIPHER_ALGO_CCMP) ? 4u : 2u;
      UCHAR Akm = (WpaAuth == WPA_AUTH_PSK) ? 2u : 1u;
      UCHAR Wpa[24] = {
        WLAN_EID_VENDOR, 22u,
        0x00u, 0x50u, 0xF2u, 0x01u,
        0x01u, 0x00u,
        0x00u, 0x50u, 0xF2u, Grp,
        0x01u, 0x00u,
        0x00u, 0x50u, 0xF2u, Pws,
        0x01u, 0x00u,
        0x00u, 0x50u, 0xF2u, Akm
      };
      RtlCopyMemory (OutWpaIe, Wpa, sizeof (Wpa));
      IeLen = sizeof (Wpa);
    }
  }

  if ((St->ExtraAssocIesLen > 0u) && ((IeLen + St->ExtraAssocIesLen) <= OutCap)) {
    RtlCopyMemory (OutWpaIe + IeLen, St->ExtraAssocIes, St->ExtraAssocIesLen);
    IeLen += St->ExtraAssocIesLen;
  }

  *OutWsec     = Wsec;
  *OutWpaAuth  = WpaAuth;
  *OutEffMcast = EffMcast;
  *OutWpaIeLen = IeLen;
}

VOID
BcmDot11IndicateScanConfirm (NDIS_HANDLE MiniportAdapterHandle, NDIS_STATUS ScanStatus, PVOID RequestId)
{
  NDIS_STATUS_INDICATION Ind;

  RtlZeroMemory (&Ind, sizeof (Ind));
  Ind.Header.Type      = NDIS_OBJECT_TYPE_STATUS_INDICATION;
  Ind.Header.Revision  = NDIS_STATUS_INDICATION_REVISION_1;
  Ind.Header.Size      = NDIS_SIZEOF_STATUS_INDICATION_REVISION_1;
  Ind.SourceHandle     = MiniportAdapterHandle;
  Ind.PortNumber       = NDIS_DEFAULT_PORT_NUMBER;
  Ind.StatusCode       = NDIS_STATUS_DOT11_SCAN_CONFIRM;
  Ind.StatusBuffer     = &ScanStatus;
  Ind.StatusBufferSize = sizeof (ScanStatus);
  Ind.RequestId        = RequestId;

  BcmOsLogPrint ("bcmwifi: DOT11 SCAN_CONFIRM st=0x%08lx req=%p", ScanStatus, RequestId);
  NdisMIndicateStatusEx (MiniportAdapterHandle, &Ind);
}

VOID
BcmDot11IndicateConnectionStart (NDIS_HANDLE MiniportAdapterHandle, DOT11_BSS_TYPE BssType)
{
  DOT11_CONNECTION_START_PARAMETERS P;
  NDIS_STATUS_INDICATION            Ind;

  RtlZeroMemory (&P, sizeof (P));
  P.Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
  P.Header.Revision = DOT11_CONNECTION_START_PARAMETERS_REVISION_1;
  P.Header.Size     = sizeof (P);
  P.BSSType         = BssType;

  RtlZeroMemory (&Ind, sizeof (Ind));
  Ind.Header.Type      = NDIS_OBJECT_TYPE_STATUS_INDICATION;
  Ind.Header.Revision  = NDIS_STATUS_INDICATION_REVISION_1;
  Ind.Header.Size      = NDIS_SIZEOF_STATUS_INDICATION_REVISION_1;
  Ind.SourceHandle     = MiniportAdapterHandle;
  Ind.PortNumber       = NDIS_DEFAULT_PORT_NUMBER;
  Ind.StatusCode       = NDIS_STATUS_DOT11_CONNECTION_START;
  Ind.StatusBuffer     = &P;
  Ind.StatusBufferSize = sizeof (P);

  BcmOsLogPrint ("bcmwifi: DOT11 IND CONNECTION_START bss=%u", (ULONG)BssType);
  NdisMIndicateStatusEx (MiniportAdapterHandle, &Ind);
}

VOID
BcmDot11IndicateAssociationStart (
  NDIS_HANDLE       MiniportAdapterHandle,
  const UCHAR       Bssid[6],
  const DOT11_SSID  *Ssid
  )
{
  DOT11_ASSOCIATION_START_PARAMETERS P;
  NDIS_STATUS_INDICATION             Ind;

  RtlZeroMemory (&P, sizeof (P));
  P.Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
  P.Header.Revision = DOT11_ASSOCIATION_START_PARAMETERS_REVISION_1;
  P.Header.Size     = sizeof (P);
  RtlCopyMemory (P.MacAddr, Bssid, 6u);
  if (Ssid != NULL) {
    P.SSID = *Ssid;
  }

  RtlZeroMemory (&Ind, sizeof (Ind));
  Ind.Header.Type      = NDIS_OBJECT_TYPE_STATUS_INDICATION;
  Ind.Header.Revision  = NDIS_STATUS_INDICATION_REVISION_1;
  Ind.Header.Size      = NDIS_SIZEOF_STATUS_INDICATION_REVISION_1;
  Ind.SourceHandle     = MiniportAdapterHandle;
  Ind.PortNumber       = NDIS_DEFAULT_PORT_NUMBER;
  Ind.StatusCode       = NDIS_STATUS_DOT11_ASSOCIATION_START;
  Ind.StatusBuffer     = &P;
  Ind.StatusBufferSize = sizeof (P);

  BcmOsLogPrint ("bcmwifi: DOT11 IND ASSOC_START bssid=%02x:%02x:%02x:%02x:%02x:%02x",
                 Bssid[0], Bssid[1], Bssid[2], Bssid[3], Bssid[4], Bssid[5]);
  NdisMIndicateStatusEx (MiniportAdapterHandle, &Ind);
}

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
  )
{
  ULONG  BaseSz = (RTL_SIZEOF_THROUGH_FIELD (DOT11_ASSOCIATION_COMPLETION_PARAMETERS, uEncapTableSize) + 3u) & ~3u;
  ULONG  PhySz  = sizeof (ULONG);
  ULONG  ReqFixed = (AssocInfoOpt && AssocInfoOpt->IsReassoc) ? 10u : 4u;
  ULONG  ReqIeLen = 0u, ReqSz = 0u;
  ULONG  RespIeLen = 0u, RespSz = 0u;
  ULONG  BcnIeLen = 0u, BcnSz = 0u;
  UCHAR  SynReqIes[320];
  UCHAR  SynBcnIes[40];
  const UCHAR *ReqIePtr = NULL, *RespIePtr = NULL, *BcnIePtr = NULL;
  ULONG  TotalSz;
  PUCHAR Buf;
  PDOT11_ASSOCIATION_COMPLETION_PARAMETERS Comp;
  DOT11_CIPHER_ALGORITHM ResolvedMcast;
  ULONG  Cursor;
  NDIS_STATUS_INDICATION Ind;

  RtlZeroMemory (&Ind, sizeof (Ind));
  Ind.Header.Type     = NDIS_OBJECT_TYPE_STATUS_INDICATION;
  Ind.Header.Revision = NDIS_STATUS_INDICATION_REVISION_1;
  Ind.Header.Size     = NDIS_SIZEOF_STATUS_INDICATION_REVISION_1;
  Ind.SourceHandle    = MiniportAdapterHandle;
  Ind.PortNumber      = NDIS_DEFAULT_PORT_NUMBER;
  Ind.StatusCode      = NDIS_STATUS_DOT11_ASSOCIATION_COMPLETION;

  if (AssocStatus != DOT11_ASSOC_STATUS_SUCCESS) {
    DOT11_ASSOCIATION_COMPLETION_PARAMETERS FailP;
    RtlZeroMemory (&FailP, sizeof (FailP));
    FailP.Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
    FailP.Header.Revision = DOT11_ASSOCIATION_COMPLETION_PARAMETERS_REVISION_1;
    FailP.Header.Size     = RTL_SIZEOF_THROUGH_FIELD (DOT11_ASSOCIATION_COMPLETION_PARAMETERS, uEncapTableSize);
    RtlCopyMemory (FailP.MacAddr, Bssid, 6u);
    FailP.uStatus         = AssocStatus;
    Ind.StatusBuffer      = &FailP;
    Ind.StatusBufferSize  = FailP.Header.Size;
    BcmOsLogPrint ("bcmwifi: DOT11 IND ASSOC_COMPLETION fail st=0x%08lx bssid=%02x:%02x:%02x:%02x:%02x:%02x",
                   AssocStatus, Bssid[0], Bssid[1], Bssid[2], Bssid[3], Bssid[4], Bssid[5]);
    NdisMIndicateStatusEx (MiniportAdapterHandle, &Ind);
    return;
  }

  if ((AssocInfoOpt != NULL) && (AssocInfoOpt->ReqIeLen > 0u)) {
    ReqIePtr = AssocInfoOpt->ReqIes;
    ReqIeLen = AssocInfoOpt->ReqIeLen;
  } else {
    ULONG Pos = 0u;
    SynReqIes[Pos++] = 0u; // SSID IE
    SynReqIes[Pos++] = (UCHAR)St->DesiredSsid.uSSIDLength;
    if (St->DesiredSsid.uSSIDLength > 0u) {
      RtlCopyMemory (SynReqIes + Pos, St->DesiredSsid.ucSSID, St->DesiredSsid.uSSIDLength);
      Pos += St->DesiredSsid.uSSIDLength;
    }
    if ((FallbackWpaIe != NULL) && (FallbackWpaIeLen > 0u) && ((Pos + FallbackWpaIeLen) <= sizeof (SynReqIes))) {
      RtlCopyMemory (SynReqIes + Pos, FallbackWpaIe, FallbackWpaIeLen);
      Pos += FallbackWpaIeLen;
    }
    ReqIePtr = SynReqIes;
    ReqIeLen = Pos;
  }
  ReqSz = (ReqFixed + ReqIeLen + 3u) & ~3u;

  if ((AssocInfoOpt != NULL) && (AssocInfoOpt->RespIeLen > 0u)) {
    RespIePtr = AssocInfoOpt->RespIes;
    RespIeLen = AssocInfoOpt->RespIeLen;
  }
  RespSz = (6u + RespIeLen + 3u) & ~3u;

  if ((AssocInfoOpt != NULL) && (AssocInfoOpt->BeaconIeLen > 0u)) {
    BcnIePtr = AssocInfoOpt->BeaconIes;
    BcnIeLen = AssocInfoOpt->BeaconIeLen;
  } else {
    ULONG Pos = 0u;
    SynBcnIes[Pos++] = 0u;
    SynBcnIes[Pos++] = (UCHAR)St->DesiredSsid.uSSIDLength;
    if (St->DesiredSsid.uSSIDLength > 0u) {
      RtlCopyMemory (SynBcnIes + Pos, St->DesiredSsid.ucSSID, St->DesiredSsid.uSSIDLength);
      Pos += St->DesiredSsid.uSSIDLength;
    }
    BcnIePtr = SynBcnIes;
    BcnIeLen = Pos;
  }
  BcnSz = (12u + BcnIeLen + 3u) & ~3u;

  TotalSz = BaseSz + PhySz + ReqSz + RespSz + BcnSz;
  Buf = (PUCHAR)ExAllocatePoolWithTag (NonPagedPool, TotalSz, BCM_DOT11_TAG);
  if (Buf == NULL) {
    BcmOsLogPrint ("bcmwifi: DOT11 ASSOC_COMPLETION alloc fail %lu", TotalSz);
    return;
  }
  RtlZeroMemory (Buf, TotalSz);
  Comp = (PDOT11_ASSOCIATION_COMPLETION_PARAMETERS)Buf;

  ResolvedMcast = St->ActiveMulticastCipher;
  if (((St->EnabledAuth == DOT11_AUTH_ALGO_RSNA_PSK) ||
       (St->EnabledAuth == DOT11_AUTH_ALGO_RSNA) ||
       (St->EnabledAuth == DOT11_AUTH_ALGO_WPA_PSK) ||
       (St->EnabledAuth == DOT11_AUTH_ALGO_WPA)) &&
      (ResolvedMcast != DOT11_CIPHER_ALGO_CCMP) &&
      (ResolvedMcast != DOT11_CIPHER_ALGO_TKIP)) {
    DOT11_CIPHER_ALGORITHM Det = BcmDot11DetectGroupCipherFromIes (BcnIePtr, BcnIeLen);
    if ((Det == DOT11_CIPHER_ALGO_CCMP) || (Det == DOT11_CIPHER_ALGO_TKIP)) {
      ResolvedMcast = Det;
    } else if ((St->EnabledUnicastCipher == DOT11_CIPHER_ALGO_CCMP) ||
               (St->EnabledUnicastCipher == DOT11_CIPHER_ALGO_TKIP)) {
      ResolvedMcast = St->EnabledUnicastCipher;
    } else {
      ResolvedMcast = DOT11_CIPHER_ALGO_CCMP;
    }
  }

  Comp->Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
  Comp->Header.Revision = DOT11_ASSOCIATION_COMPLETION_PARAMETERS_REVISION_1;
  Comp->Header.Size     = RTL_SIZEOF_THROUGH_FIELD (DOT11_ASSOCIATION_COMPLETION_PARAMETERS, uEncapTableSize);
  RtlCopyMemory (Comp->MacAddr, Bssid, 6u);
  Comp->uStatus         = DOT11_ASSOC_STATUS_SUCCESS;
  Comp->bReAssocReq     = (AssocInfoOpt != NULL) ? AssocInfoOpt->IsReassoc : FALSE;
  Comp->bReAssocResp    = FALSE;
  Comp->AuthAlgo        = St->EnabledAuth;
  Comp->UnicastCipher   = St->EnabledUnicastCipher;
  Comp->MulticastCipher = ResolvedMcast;
  Comp->bFourAddressSupported = FALSE;
  Comp->bPortAuthorized = ((St->EnabledAuth == DOT11_AUTH_ALGO_80211_OPEN) &&
                           (St->EnabledUnicastCipher == DOT11_CIPHER_ALGO_NONE)) ||
                          (St->EnabledAuth == DOT11_AUTH_ALGO_80211_SHARED_KEY);
  Comp->ucActiveQoSProtocol = 0u;
  Comp->DSInfo          = IsRoam ? DOT11_DS_UNCHANGED : DOT11_DS_CHANGED;

  Cursor = BaseSz;

  // ActivePhyList (1 ULONG)
  Comp->uActivePhyListOffset = Cursor;
  Comp->uActivePhyListSize   = sizeof (ULONG);
  *(PULONG)(Buf + Cursor)    = St->CurrentPhyId;
  Cursor += PhySz;

  // AssocReq body (without 802.11 MAC header)
  {
    USHORT Cap    = (AssocInfoOpt != NULL && AssocInfoOpt->Capability != 0u) ? AssocInfoOpt->Capability : 0x0431u;
    USHORT Listen = 10u;
    Comp->uAssocReqOffset = Cursor;
    Comp->uAssocReqSize   = ReqFixed + ReqIeLen;
    Buf[Cursor + 0] = (UCHAR)(Cap & 0xFFu);
    Buf[Cursor + 1] = (UCHAR)(Cap >> 8);
    Buf[Cursor + 2] = (UCHAR)(Listen & 0xFFu);
    Buf[Cursor + 3] = (UCHAR)(Listen >> 8);
    if (ReqFixed >= 10u) {
      RtlCopyMemory (Buf + Cursor + 4u, Bssid, 6u);
    }
    if ((ReqIePtr != NULL) && (ReqIeLen > 0u)) {
      RtlCopyMemory (Buf + Cursor + ReqFixed, ReqIePtr, ReqIeLen);
    }
    Cursor += ReqSz;
  }

  // AssocResp body (Cap + Status(0) + AID(1))
  {
    USHORT Cap = (AssocInfoOpt != NULL && AssocInfoOpt->Capability != 0u) ? AssocInfoOpt->Capability : 0x0431u;
    USHORT Aid = 0xC001u;
    Comp->uAssocRespOffset = Cursor;
    Comp->uAssocRespSize   = 6u + RespIeLen;
    Buf[Cursor + 0] = (UCHAR)(Cap & 0xFFu);
    Buf[Cursor + 1] = (UCHAR)(Cap >> 8);
    Buf[Cursor + 2] = 0u;
    Buf[Cursor + 3] = 0u;
    Buf[Cursor + 4] = (UCHAR)(Aid & 0xFFu);
    Buf[Cursor + 5] = (UCHAR)(Aid >> 8);
    if ((RespIePtr != NULL) && (RespIeLen > 0u)) {
      RtlCopyMemory (Buf + Cursor + 6u, RespIePtr, RespIeLen);
    }
    Cursor += RespSz;
  }

  // Beacon/ProbeResp body (8B Timestamp + 2B Interval + 2B Cap + IEs)
  {
    ULONGLONG Ts  = (AssocInfoOpt != NULL) ? AssocInfoOpt->HostTimestamp : 0ULL;
    USHORT    Int = (AssocInfoOpt != NULL && AssocInfoOpt->BeaconPeriod != 0u) ? AssocInfoOpt->BeaconPeriod : 100u;
    USHORT    Cap = (AssocInfoOpt != NULL && AssocInfoOpt->Capability != 0u) ? AssocInfoOpt->Capability : 0x0431u;
    Comp->uBeaconOffset = Cursor;
    Comp->uBeaconSize   = 12u + BcnIeLen;
    RtlCopyMemory (Buf + Cursor, &Ts, 8u);
    Buf[Cursor + 8]  = (UCHAR)(Int & 0xFFu);
    Buf[Cursor + 9]  = (UCHAR)(Int >> 8);
    Buf[Cursor + 10] = (UCHAR)(Cap & 0xFFu);
    Buf[Cursor + 11] = (UCHAR)(Cap >> 8);
    if ((BcnIePtr != NULL) && (BcnIeLen > 0u)) {
      RtlCopyMemory (Buf + Cursor + 12u, BcnIePtr, BcnIeLen);
    }
  }

  Ind.StatusBuffer     = Buf;
  Ind.StatusBufferSize = TotalSz;
  BcmOsLogPrint ("bcmwifi: DOT11 IND ASSOC_COMPLETION OK port=%u auth=0x%lx uc=0x%lx mc=0x%lx reqIE=%lu respIE=%lu bcnIE=%lu req0=%02x%02x resp0=%02x%02x",
                 Comp->bPortAuthorized ? 1u : 0u,
                 (ULONG)Comp->AuthAlgo, (ULONG)Comp->UnicastCipher, (ULONG)Comp->MulticastCipher,
                 ReqIeLen, RespIeLen, BcnIeLen,
                 (ReqIeLen >= 2u) ? ReqIePtr[0] : 0u, (ReqIeLen >= 2u) ? ReqIePtr[1] : 0u,
                 (RespIeLen >= 2u) ? RespIePtr[0] : 0u, (RespIeLen >= 2u) ? RespIePtr[1] : 0u);
  NdisMIndicateStatusEx (MiniportAdapterHandle, &Ind);
  ExFreePoolWithTag (Buf, BCM_DOT11_TAG);
}

VOID
BcmDot11IndicateConnectionCompletion (NDIS_HANDLE MiniportAdapterHandle, DOT11_ASSOC_STATUS ConnStatus)
{
  DOT11_CONNECTION_COMPLETION_PARAMETERS P;
  NDIS_STATUS_INDICATION                 Ind;

  RtlZeroMemory (&P, sizeof (P));
  P.Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
  P.Header.Revision = DOT11_CONNECTION_COMPLETION_PARAMETERS_REVISION_1;
  P.Header.Size     = sizeof (P);
  P.uStatus         = ConnStatus;

  RtlZeroMemory (&Ind, sizeof (Ind));
  Ind.Header.Type      = NDIS_OBJECT_TYPE_STATUS_INDICATION;
  Ind.Header.Revision  = NDIS_STATUS_INDICATION_REVISION_1;
  Ind.Header.Size      = NDIS_SIZEOF_STATUS_INDICATION_REVISION_1;
  Ind.SourceHandle     = MiniportAdapterHandle;
  Ind.PortNumber       = NDIS_DEFAULT_PORT_NUMBER;
  Ind.StatusCode       = NDIS_STATUS_DOT11_CONNECTION_COMPLETION;
  Ind.StatusBuffer     = &P;
  Ind.StatusBufferSize = sizeof (P);

  BcmOsLogPrint ("bcmwifi: DOT11 IND CONNECTION_COMPLETION st=0x%08lx", ConnStatus);
  NdisMIndicateStatusEx (MiniportAdapterHandle, &Ind);
}

VOID
BcmDot11IndicateLinkQuality (NDIS_HANDLE MiniportAdapterHandle, const UCHAR Bssid[6], UCHAR LinkQuality)
{
  UCHAR                       Buf[sizeof (DOT11_LINK_QUALITY_PARAMETERS) + sizeof (DOT11_LINK_QUALITY_ENTRY)];
  PDOT11_LINK_QUALITY_PARAMETERS P = (PDOT11_LINK_QUALITY_PARAMETERS)Buf;
  PDOT11_LINK_QUALITY_ENTRY      E = (PDOT11_LINK_QUALITY_ENTRY)(Buf + sizeof (DOT11_LINK_QUALITY_PARAMETERS));
  NDIS_STATUS_INDICATION         Ind;

  RtlZeroMemory (Buf, sizeof (Buf));
  P->Header.Type            = NDIS_OBJECT_TYPE_DEFAULT;
  P->Header.Revision        = DOT11_LINK_QUALITY_PARAMETERS_REVISION_1;
  P->Header.Size            = sizeof (DOT11_LINK_QUALITY_PARAMETERS);
  P->uLinkQualityListOffset = sizeof (DOT11_LINK_QUALITY_PARAMETERS);
  P->uLinkQualityListSize   = sizeof (DOT11_LINK_QUALITY_ENTRY);
  RtlCopyMemory (E->PeerMacAddr, Bssid, 6u);
  E->ucLinkQuality          = (LinkQuality <= 100u) ? LinkQuality : 100u;

  RtlZeroMemory (&Ind, sizeof (Ind));
  Ind.Header.Type      = NDIS_OBJECT_TYPE_STATUS_INDICATION;
  Ind.Header.Revision  = NDIS_STATUS_INDICATION_REVISION_1;
  Ind.Header.Size      = NDIS_SIZEOF_STATUS_INDICATION_REVISION_1;
  Ind.SourceHandle     = MiniportAdapterHandle;
  Ind.PortNumber       = NDIS_DEFAULT_PORT_NUMBER;
  Ind.StatusCode       = NDIS_STATUS_DOT11_LINK_QUALITY;
  Ind.StatusBuffer     = Buf;
  Ind.StatusBufferSize = sizeof (Buf);

  BcmOsLogPrint ("bcmwifi: DOT11 IND LINK_QUALITY q=%u bssid=%02x:%02x:%02x:%02x:%02x:%02x",
                 (ULONG)E->ucLinkQuality,
                 Bssid[0], Bssid[1], Bssid[2], Bssid[3], Bssid[4], Bssid[5]);
  NdisMIndicateStatusEx (MiniportAdapterHandle, &Ind);
}

VOID
BcmDot11IndicateDisassociation (
  NDIS_HANDLE         MiniportAdapterHandle,
  const UCHAR         Bssid[6],
  DOT11_ASSOC_STATUS  Reason
  )
{
  DOT11_DISASSOCIATION_PARAMETERS P;
  NDIS_STATUS_INDICATION          Ind;

  RtlZeroMemory (&P, sizeof (P));
  P.Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
  P.Header.Revision = DOT11_DISASSOCIATION_PARAMETERS_REVISION_1;
  P.Header.Size     = sizeof (P);
  RtlCopyMemory (P.MacAddr, Bssid, 6u);
  P.uReason         = Reason;

  RtlZeroMemory (&Ind, sizeof (Ind));
  Ind.Header.Type      = NDIS_OBJECT_TYPE_STATUS_INDICATION;
  Ind.Header.Revision  = NDIS_STATUS_INDICATION_REVISION_1;
  Ind.Header.Size      = NDIS_SIZEOF_STATUS_INDICATION_REVISION_1;
  Ind.SourceHandle     = MiniportAdapterHandle;
  Ind.PortNumber       = NDIS_DEFAULT_PORT_NUMBER;
  Ind.StatusCode       = NDIS_STATUS_DOT11_DISASSOCIATION;
  Ind.StatusBuffer     = &P;
  Ind.StatusBufferSize = sizeof (P);

  BcmOsLogPrint ("bcmwifi: DOT11 IND DISASSOC rsn=0x%08lx bssid=%02x:%02x:%02x:%02x:%02x:%02x",
                 Reason, Bssid[0], Bssid[1], Bssid[2], Bssid[3], Bssid[4], Bssid[5]);
  NdisMIndicateStatusEx (MiniportAdapterHandle, &Ind);
}

VOID
BcmDot11IndicateRoamingStart (NDIS_HANDLE MiniportAdapterHandle, DOT11_ASSOC_STATUS Reason)
{
  DOT11_ROAMING_START_PARAMETERS P;
  NDIS_STATUS_INDICATION         Ind;

  RtlZeroMemory (&P, sizeof (P));
  P.Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
  P.Header.Revision = DOT11_ROAMING_START_PARAMETERS_REVISION_1;
  P.Header.Size     = sizeof (P);
  P.uRoamingReason  = Reason;

  RtlZeroMemory (&Ind, sizeof (Ind));
  Ind.Header.Type      = NDIS_OBJECT_TYPE_STATUS_INDICATION;
  Ind.Header.Revision  = NDIS_STATUS_INDICATION_REVISION_1;
  Ind.Header.Size      = NDIS_SIZEOF_STATUS_INDICATION_REVISION_1;
  Ind.SourceHandle     = MiniportAdapterHandle;
  Ind.PortNumber       = NDIS_DEFAULT_PORT_NUMBER;
  Ind.StatusCode       = NDIS_STATUS_DOT11_ROAMING_START;
  Ind.StatusBuffer     = &P;
  Ind.StatusBufferSize = sizeof (P);

  BcmOsLogPrint ("bcmwifi: DOT11 IND ROAMING_START rsn=0x%08lx", Reason);
  NdisMIndicateStatusEx (MiniportAdapterHandle, &Ind);
}

VOID
BcmDot11IndicateRoamingCompletion (NDIS_HANDLE MiniportAdapterHandle, DOT11_ASSOC_STATUS Status)
{
  DOT11_ROAMING_COMPLETION_PARAMETERS P;
  NDIS_STATUS_INDICATION              Ind;

  RtlZeroMemory (&P, sizeof (P));
  P.Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
  P.Header.Revision = DOT11_ROAMING_COMPLETION_PARAMETERS_REVISION_1;
  P.Header.Size     = sizeof (P);
  P.uStatus         = Status;

  RtlZeroMemory (&Ind, sizeof (Ind));
  Ind.Header.Type      = NDIS_OBJECT_TYPE_STATUS_INDICATION;
  Ind.Header.Revision  = NDIS_STATUS_INDICATION_REVISION_1;
  Ind.Header.Size      = NDIS_SIZEOF_STATUS_INDICATION_REVISION_1;
  Ind.SourceHandle     = MiniportAdapterHandle;
  Ind.PortNumber       = NDIS_DEFAULT_PORT_NUMBER;
  Ind.StatusCode       = NDIS_STATUS_DOT11_ROAMING_COMPLETION;
  Ind.StatusBuffer     = &P;
  Ind.StatusBufferSize = sizeof (P);

  BcmOsLogPrint ("bcmwifi: DOT11 IND ROAMING_COMPLETION st=0x%08lx", Status);
  NdisMIndicateStatusEx (MiniportAdapterHandle, &Ind);
}
