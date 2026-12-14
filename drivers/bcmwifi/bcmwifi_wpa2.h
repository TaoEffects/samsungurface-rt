/** @file
  Supplicant WPA2-PSK cote hote (crypto autonome + 4-way handshake + GTK rekey)
  pour BCM4354 FullMAC (firmware sans supplicant interne idsup).

  Compatible noyau Windows (<ntddk.h>) et tests unitaires hote (BCMWIFI_HOST_TEST).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef BCMWIFI_WPA2_H_
#define BCMWIFI_WPA2_H_

#ifdef BCMWIFI_HOST_TEST
#include <stdint.h>
#include <string.h>
typedef uint8_t   UCHAR, *PUCHAR;
typedef uint16_t  USHORT, *PUSHORT;
typedef uint32_t  ULONG, *PULONG;
typedef int32_t   LONG, *PLONG;
typedef uint64_t  ULONGLONG;
typedef char      CHAR;
typedef uint8_t   BOOLEAN, *PBOOLEAN;
typedef void      VOID, *PVOID;
#ifndef TRUE
#define TRUE  1
#define FALSE 0
#endif
#ifndef RtlCopyMemory
#define RtlCopyMemory(d, s, l)  memcpy((d), (s), (l))
#define RtlZeroMemory(d, l)     memset((d), 0, (l))
#endif
#ifndef C_ASSERT
#define C_ASSERT(e) typedef char __C_ASSERT__[(e) ? 1 : -1]
#endif
#else
#include <ntddk.h>
#endif

#define WPA2_MAX_SSID_LEN      32u
#define WPA2_MAX_PSK_LEN       64u
#define WPA2_PMK_LEN           32u
#define WPA2_NONCE_LEN         32u
#define WPA2_KCK_LEN           16u
#define WPA2_KEK_LEN           16u
#define WPA2_TK_LEN            16u
#define WPA2_PTK_LEN           48u
#define WPA2_MAX_GTK_LEN       32u
#define WPA2_MAX_RSN_IE_LEN    64u
#define WPA2_MAX_TX_EAPOL_LEN  256u
#define WPA2_DEFAULT_RSN_LEN   22u

typedef struct _BCM_WPA2_CTX {
  // Identifiants & cache PMK
  BOOLEAN  HasCredentials;
  CHAR     CachedSsid[WPA2_MAX_SSID_LEN];
  ULONG    CachedSsidLen;
  CHAR     CachedPsk[WPA2_MAX_PSK_LEN];
  ULONG    CachedPskLen;
  UCHAR    Pmk[WPA2_PMK_LEN];

  // Etat de la session courante
  UCHAR    StaMac[6];
  UCHAR    Bssid[6];
  BOOLEAN  HaveBssid;

  UCHAR    StaRsnIe[WPA2_MAX_RSN_IE_LEN];
  ULONG    StaRsnIeLen;

  UCHAR    ANonce[WPA2_NONCE_LEN];
  UCHAR    SNonce[WPA2_NONCE_LEN];
  UCHAR    LastReplay[8];
  BOOLEAN  HaveReplay;
  BOOLEAN  M1Done;
  BOOLEAN  M3Done;

  UCHAR    Kck[WPA2_KCK_LEN];
  UCHAR    Kek[WPA2_KEK_LEN];
  UCHAR    Tk[WPA2_TK_LEN];
  BOOLEAN  PtkValid;
  ULONG    NonceCounter;
} BCM_WPA2_CTX, *PBCM_WPA2_CTX;

typedef struct _BCM_WPA2_ACTION {
  BOOLEAN  Handled;
  BOOLEAN  Error;

  BOOLEAN  HasTxFrame;
  UCHAR    TxFrame[WPA2_MAX_TX_EAPOL_LEN];
  ULONG    TxLen;

  BOOLEAN  InstallPtk;
  UCHAR    Bssid[6];
  UCHAR    Tk[WPA2_TK_LEN];

  BOOLEAN  InstallGtk;
  ULONG    GtkKeyId;
  UCHAR    Gtk[WPA2_MAX_GTK_LEN];
  ULONG    GtkLen;
  UCHAR    GtkRsc[6];

  BOOLEAN  HandshakeComplete;
} BCM_WPA2_ACTION, *PBCM_WPA2_ACTION;

//
// Primitives cryptographiques autonomes
//
VOID
Wpa2Sha1 (
  const UCHAR  *Data,
  ULONG        Len,
  UCHAR        Out20[20]
  );

VOID
Wpa2HmacSha1 (
  const UCHAR  *Key,
  ULONG        KeyLen,
  const UCHAR  *Data,
  ULONG        DataLen,
  UCHAR        Out20[20]
  );

VOID
Wpa2DerivePmk (
  const CHAR   *Passphrase,
  ULONG        PassLen,
  const CHAR   *Ssid,
  ULONG        SsidLen,
  UCHAR        OutPmk[WPA2_PMK_LEN]
  );

VOID
Wpa2Prf384 (
  const UCHAR  Pmk[WPA2_PMK_LEN],
  const UCHAR  Aa[6],
  const UCHAR  Spa[6],
  const UCHAR  Anonce[WPA2_NONCE_LEN],
  const UCHAR  Snonce[WPA2_NONCE_LEN],
  UCHAR        OutPtk[WPA2_PTK_LEN]
  );

BOOLEAN
Wpa2Aes128DecryptBlock (
  const UCHAR  Key16[16],
  const UCHAR  In16[16],
  UCHAR        Out16[16]
  );

BOOLEAN
Wpa2Aes128KeyUnwrap (
  const UCHAR  Kek[16],
  const UCHAR  *Cipher,
  ULONG        CipherLen,
  UCHAR        *PlainOut,
  ULONG        PlainCap,
  PULONG       OutPlainLen
  );

//
// Utilitaires RSN IE & machine a etats EAPOL-Key
//
VOID
Wpa2BuildDefaultRsnIe (
  BOOLEAN  AllowTkipGroup,
  UCHAR    OutRsnIe[WPA2_DEFAULT_RSN_LEN]
  );

BOOLEAN
Wpa2FindRsnIeInTlvs (
  const UCHAR  *Tlvs,
  ULONG        TlvLen,
  UCHAR        *OutRsnIe,
  ULONG        OutCap,
  PULONG       OutLen
  );

BOOLEAN
Wpa2SetCredentials (
  PBCM_WPA2_CTX  Ctx,
  const CHAR     *Ssid,
  ULONG          SsidLen,
  const CHAR     *Psk,
  ULONG          PskLen,
  PBOOLEAN       OutWasCached
  );

VOID
Wpa2ResetSession (
  PBCM_WPA2_CTX  Ctx,
  const UCHAR    StaMac[6],
  const UCHAR    *RsnIe,
  ULONG          RsnIeLen
  );

VOID
Wpa2UpdateRsnIe (
  PBCM_WPA2_CTX  Ctx,
  const UCHAR    *RsnIe,
  ULONG          RsnIeLen
  );

VOID
Wpa2ClearContext (
  PBCM_WPA2_CTX  Ctx
  );

VOID
Wpa2ProcessEapolRx (
  PBCM_WPA2_CTX    Ctx,
  const UCHAR      *EthFrame,
  ULONG            EthLen,
  ULONGLONG        Entropy,
  PBCM_WPA2_ACTION OutAction
  );

#endif // BCMWIFI_WPA2_H_
