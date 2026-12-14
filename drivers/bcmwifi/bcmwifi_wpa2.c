/** @file
  bcmwifi_wpa2 — Supplicant WPA2-PSK autonome sans dependance externe.

  Contient :
    - SHA-1 (FIPS 180-4)
    - HMAC-SHA1 (RFC 2104)
    - PBKDF2-HMAC-SHA1 (4096 iterations) / decodage PMK hex 64 caracteres
    - PRF-384 ("Pairwise key expansion")
    - AES-128 Key Unwrap (RFC 3394)
    - Machine a etats 4-way handshake (M1->M2->M3->M4) et Group Key rekey (G1->G2)

  Securite : ne journalise JAMAIS la passphrase, le PMK, la PTK ni la GTK, et
  efface systematiquement les buffers intermediaires sensibles.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "bcmwifi_wpa2.h"

#define WPA2_EAPOL_HDR_LEN         4u
#define WPA2_EAPOL_KEY_FIXED_LEN   95u
#define WPA2_ETH_HDR_LEN           14u
#define WPA2_ETH_P_PAE             0x888Eu

#define EAPOL_TYPE_KEY             3u
#define EAPOL_KEY_DESC_RSN         2u

#define WPA_KEY_INFO_VER_MASK      0x0007u
#define WPA_KEY_INFO_VER_HMAC_AES  2u
#define WPA_KEY_INFO_PAIRWISE      (1u << 3)
#define WPA_KEY_INFO_INSTALL       (1u << 6)
#define WPA_KEY_INFO_ACK           (1u << 7)
#define WPA_KEY_INFO_MIC           (1u << 8)
#define WPA_KEY_INFO_SECURE        (1u << 9)
#define WPA_KEY_INFO_ENCR_KEY_DATA (1u << 12)

//
// ---------------------------------------------------------------------------
// Helpers memoire & boutisme surs
// ---------------------------------------------------------------------------
//

static VOID
Wpa2SecureZero (PVOID Ptr, ULONG Len)
{
  volatile UCHAR *P = (volatile UCHAR *)Ptr;
  while (Len > 0u) {
    *P++ = 0u;
    Len--;
  }
}

static __inline ULONG
Rol32 (ULONG X, ULONG N)
{
  return (X << N) | (X >> (32u - N));
}

static __inline ULONG
RdBe32 (const UCHAR *P)
{
  return ((ULONG)P[0] << 24) | ((ULONG)P[1] << 16) | ((ULONG)P[2] << 8) | (ULONG)P[3];
}

static __inline VOID
WrBe32 (UCHAR *P, ULONG V)
{
  P[0] = (UCHAR)(V >> 24);
  P[1] = (UCHAR)(V >> 16);
  P[2] = (UCHAR)(V >> 8);
  P[3] = (UCHAR)V;
}

static __inline USHORT
RdBe16 (const UCHAR *P)
{
  return (USHORT)(((USHORT)P[0] << 8) | (USHORT)P[1]);
}

static __inline VOID
WrBe16 (UCHAR *P, USHORT V)
{
  P[0] = (UCHAR)(V >> 8);
  P[1] = (UCHAR)V;
}

static int
MemCmpLex (const UCHAR *A, const UCHAR *B, ULONG Len)
{
  for (ULONG i = 0; i < Len; i++) {
    if (A[i] < B[i]) { return -1; }
    if (A[i] > B[i]) { return 1; }
  }
  return 0;
}

static BOOLEAN
ConstTimeEq16 (const UCHAR *A, const UCHAR *B)
{
  UCHAR Diff = 0u;
  for (ULONG i = 0; i < 16u; i++) {
    Diff |= (UCHAR)(A[i] ^ B[i]);
  }
  return (Diff == 0u);
}

static int
HexVal (CHAR C)
{
  if ((C >= '0') && (C <= '9')) { return C - '0'; }
  if ((C >= 'a') && (C <= 'f')) { return 10 + (C - 'a'); }
  if ((C >= 'A') && (C <= 'F')) { return 10 + (C - 'A'); }
  return -1;
}

//
// ---------------------------------------------------------------------------
// SHA-1 (FIPS 180-4)
// ---------------------------------------------------------------------------
//

typedef struct _SHA1_STATE {
  ULONG      H[5];
  ULONGLONG  TotalBytes;
  UCHAR      Block[64];
  ULONG      BufLen;
} SHA1_STATE;

static VOID
Sha1Transform (ULONG H[5], const UCHAR Block[64])
{
  ULONG W[80];
  ULONG A, B, C, D, E, T, F, K;

  for (ULONG i = 0; i < 16u; i++) {
    W[i] = RdBe32 (Block + i * 4u);
  }
  for (ULONG i = 16u; i < 80u; i++) {
    W[i] = Rol32 (W[i - 3u] ^ W[i - 8u] ^ W[i - 14u] ^ W[i - 16u], 1u);
  }

  A = H[0];
  B = H[1];
  C = H[2];
  D = H[3];
  E = H[4];

  for (ULONG t = 0; t < 80u; t++) {
    if (t < 20u) {
      F = (B & C) | ((~B) & D);
      K = 0x5A827999u;
    } else if (t < 40u) {
      F = B ^ C ^ D;
      K = 0x6ED9EBA1u;
    } else if (t < 60u) {
      F = (B & C) | (B & D) | (C & D);
      K = 0x8F1BBCDCu;
    } else {
      F = B ^ C ^ D;
      K = 0xCA62C1D6u;
    }
    T = Rol32 (A, 5u) + F + E + K + W[t];
    E = D;
    D = C;
    C = Rol32 (B, 30u);
    B = A;
    A = T;
  }

  H[0] += A;
  H[1] += B;
  H[2] += C;
  H[3] += D;
  H[4] += E;

  Wpa2SecureZero (W, sizeof (W));
}

static VOID
Sha1Init (SHA1_STATE *S)
{
  S->H[0]       = 0x67452301u;
  S->H[1]       = 0xEFCDAB89u;
  S->H[2]       = 0x98BADCFEu;
  S->H[3]       = 0x10325476u;
  S->H[4]       = 0xC3D2E1F0u;
  S->TotalBytes = 0ULL;
  S->BufLen     = 0u;
}

static VOID
Sha1Update (SHA1_STATE *S, const UCHAR *Data, ULONG Len)
{
  ULONG Off = 0u;

  if (Len == 0u) {
    return;
  }
  S->TotalBytes += (ULONGLONG)Len;

  if (S->BufLen > 0u) {
    ULONG Need = 64u - S->BufLen;
    ULONG Take = (Len < Need) ? Len : Need;
    RtlCopyMemory (S->Block + S->BufLen, Data, Take);
    S->BufLen += Take;
    Off       += Take;
    if (S->BufLen == 64u) {
      Sha1Transform (S->H, S->Block);
      S->BufLen = 0u;
    }
  }
  while ((Len - Off) >= 64u) {
    Sha1Transform (S->H, Data + Off);
    Off += 64u;
  }
  if (Off < Len) {
    ULONG Rem = Len - Off;
    RtlCopyMemory (S->Block, Data + Off, Rem);
    S->BufLen = Rem;
  }
}

static VOID
Sha1Final (SHA1_STATE *S, UCHAR Out20[20])
{
  ULONGLONG Bits = S->TotalBytes * 8ULL;

  S->Block[S->BufLen++] = 0x80u;
  if (S->BufLen > 56u) {
    while (S->BufLen < 64u) {
      S->Block[S->BufLen++] = 0u;
    }
    Sha1Transform (S->H, S->Block);
    S->BufLen = 0u;
  }
  while (S->BufLen < 56u) {
    S->Block[S->BufLen++] = 0u;
  }
  WrBe32 (S->Block + 56u, (ULONG)(Bits >> 32));
  WrBe32 (S->Block + 60u, (ULONG)(Bits & 0xFFFFFFFFu));
  Sha1Transform (S->H, S->Block);

  for (ULONG i = 0; i < 5u; i++) {
    WrBe32 (Out20 + i * 4u, S->H[i]);
  }
  Wpa2SecureZero (S, sizeof (*S));
}

VOID
Wpa2Sha1 (const UCHAR *Data, ULONG Len, UCHAR Out20[20])
{
  SHA1_STATE S;
  Sha1Init (&S);
  Sha1Update (&S, Data, Len);
  Sha1Final (&S, Out20);
}

//
// ---------------------------------------------------------------------------
// HMAC-SHA1 (RFC 2104) & PBKDF2-HMAC-SHA1 (4096 tours) & PRF-384
// ---------------------------------------------------------------------------
//

typedef struct _HMAC_SHA1_CTX {
  SHA1_STATE  Inner;
  UCHAR       Opad[64];
} HMAC_SHA1_CTX;

static VOID
HmacSha1Init (HMAC_SHA1_CTX *Ctx, const UCHAR *Key, ULONG KeyLen)
{
  UCHAR K0[64];
  UCHAR Ipad[64];

  RtlZeroMemory (K0, sizeof (K0));
  if (KeyLen > 64u) {
    Wpa2Sha1 (Key, KeyLen, K0);
  } else if (KeyLen > 0u) {
    RtlCopyMemory (K0, Key, KeyLen);
  }

  for (ULONG i = 0; i < 64u; i++) {
    Ipad[i]      = (UCHAR)(K0[i] ^ 0x36u);
    Ctx->Opad[i] = (UCHAR)(K0[i] ^ 0x5Cu);
  }
  Wpa2SecureZero (K0, sizeof (K0));

  Sha1Init (&Ctx->Inner);
  Sha1Update (&Ctx->Inner, Ipad, 64u);
  Wpa2SecureZero (Ipad, sizeof (Ipad));
}

static VOID
HmacSha1Final (HMAC_SHA1_CTX *Ctx, UCHAR Out20[20])
{
  UCHAR      InnerHash[20];
  SHA1_STATE Outer;

  Sha1Final (&Ctx->Inner, InnerHash);
  Sha1Init (&Outer);
  Sha1Update (&Outer, Ctx->Opad, 64u);
  Sha1Update (&Outer, InnerHash, 20u);
  Sha1Final (&Outer, Out20);

  Wpa2SecureZero (InnerHash, sizeof (InnerHash));
  Wpa2SecureZero (Ctx, sizeof (*Ctx));
}

VOID
Wpa2HmacSha1 (const UCHAR *Key, ULONG KeyLen, const UCHAR *Data, ULONG DataLen, UCHAR Out20[20])
{
  HMAC_SHA1_CTX Ctx;
  HmacSha1Init (&Ctx, Key, KeyLen);
  if (DataLen > 0u) {
    Sha1Update (&Ctx.Inner, Data, DataLen);
  }
  HmacSha1Final (&Ctx, Out20);
}

static VOID
Pbkdf2Block (
  const UCHAR  *Key,
  ULONG        KeyLen,
  const UCHAR  *Salt,
  ULONG        SaltLen,
  ULONG        BlockIdx,
  UCHAR        Out20[20]
  )
{
  HMAC_SHA1_CTX Base;
  UCHAR         BeIdx[4];
  UCHAR         U[20];
  UCHAR         T[20];

  WrBe32 (BeIdx, BlockIdx);

  HmacSha1Init (&Base, Key, KeyLen);
  if (SaltLen > 0u) {
    Sha1Update (&Base.Inner, Salt, SaltLen);
  }
  Sha1Update (&Base.Inner, BeIdx, 4u);
  {
    HMAC_SHA1_CTX Step = Base;
    HmacSha1Final (&Step, U);
  }
  // Pour U_2..U_4096, partir de Key directement via HmacSha1Init pre-calcule
  HmacSha1Init (&Base, Key, KeyLen);
  RtlCopyMemory (T, U, 20u);

  for (ULONG Iter = 1u; Iter < 4096u; Iter++) {
    HMAC_SHA1_CTX Step = Base;
    Sha1Update (&Step.Inner, U, 20u);
    HmacSha1Final (&Step, U);
    for (ULONG b = 0; b < 20u; b++) {
      T[b] ^= U[b];
    }
  }

  RtlCopyMemory (Out20, T, 20u);
  Wpa2SecureZero (&Base, sizeof (Base));
  Wpa2SecureZero (U, sizeof (U));
  Wpa2SecureZero (T, sizeof (T));
}

VOID
Wpa2DerivePmk (
  const CHAR  *Passphrase,
  ULONG       PassLen,
  const CHAR  *Ssid,
  ULONG       SsidLen,
  UCHAR       OutPmk[WPA2_PMK_LEN]
  )
{
  UCHAR Blk1[20], Blk2[20];

  if (PassLen == 64u) {
    BOOLEAN AllHex = TRUE;
    for (ULONG i = 0; i < 64u; i++) {
      if (HexVal (Passphrase[i]) < 0) {
        AllHex = FALSE;
        break;
      }
    }
    if (AllHex) {
      for (ULONG i = 0; i < 32u; i++) {
        OutPmk[i] = (UCHAR)((HexVal (Passphrase[i * 2u]) << 4) | HexVal (Passphrase[i * 2u + 1u]));
      }
      return;
    }
  }

  Pbkdf2Block ((const UCHAR *)Passphrase, PassLen, (const UCHAR *)Ssid, SsidLen, 1u, Blk1);
  Pbkdf2Block ((const UCHAR *)Passphrase, PassLen, (const UCHAR *)Ssid, SsidLen, 2u, Blk2);
  RtlCopyMemory (OutPmk,       Blk1, 20u);
  RtlCopyMemory (OutPmk + 20u, Blk2, 12u);

  Wpa2SecureZero (Blk1, sizeof (Blk1));
  Wpa2SecureZero (Blk2, sizeof (Blk2));
}

VOID
Wpa2Prf384 (
  const UCHAR  Pmk[WPA2_PMK_LEN],
  const UCHAR  Aa[6],
  const UCHAR  Spa[6],
  const UCHAR  Anonce[WPA2_NONCE_LEN],
  const UCHAR  Snonce[WPA2_NONCE_LEN],
  UCHAR        OutPtk[WPA2_PTK_LEN]
  )
{
  static const CHAR Label[] = "Pairwise key expansion"; // 22 chars + '\0' = 23 octets
  UCHAR Input[23 + 6 + 6 + 32 + 32 + 1];
  UCHAR Digest[20];
  ULONG Pos = 0u;

  RtlCopyMemory (Input + Pos, Label, 23u);
  Pos += 23u;

  if (MemCmpLex (Aa, Spa, 6u) < 0) {
    RtlCopyMemory (Input + Pos, Aa, 6u);
    RtlCopyMemory (Input + Pos + 6u, Spa, 6u);
  } else {
    RtlCopyMemory (Input + Pos, Spa, 6u);
    RtlCopyMemory (Input + Pos + 6u, Aa, 6u);
  }
  Pos += 12u;

  if (MemCmpLex (Anonce, Snonce, WPA2_NONCE_LEN) < 0) {
    RtlCopyMemory (Input + Pos, Anonce, WPA2_NONCE_LEN);
    RtlCopyMemory (Input + Pos + WPA2_NONCE_LEN, Snonce, WPA2_NONCE_LEN);
  } else {
    RtlCopyMemory (Input + Pos, Snonce, WPA2_NONCE_LEN);
    RtlCopyMemory (Input + Pos + WPA2_NONCE_LEN, Anonce, WPA2_NONCE_LEN);
  }
  Pos += 64u;

  for (UCHAR Cnt = 0u; Cnt < 3u; Cnt++) {
    ULONG CopyLen = ((Cnt * 20u + 20u) <= WPA2_PTK_LEN) ? 20u : (WPA2_PTK_LEN - Cnt * 20u);
    Input[Pos] = Cnt;
    Wpa2HmacSha1 (Pmk, WPA2_PMK_LEN, Input, Pos + 1u, Digest);
    RtlCopyMemory (OutPtk + Cnt * 20u, Digest, CopyLen);
  }

  Wpa2SecureZero (Input, sizeof (Input));
  Wpa2SecureZero (Digest, sizeof (Digest));
}

//
// ---------------------------------------------------------------------------
// AES-128 Dechiffrement & RFC 3394 Key Unwrap (FIPS 197 + RFC 3394)
// ---------------------------------------------------------------------------
//

static const UCHAR gAesSbox[256] = {
  0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
  0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
  0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
  0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
  0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
  0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
  0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
  0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
  0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
  0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
  0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
  0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
  0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
  0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
  0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
  0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

static const UCHAR gAesInvSbox[256] = {
  0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
  0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
  0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
  0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
  0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
  0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
  0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
  0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
  0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
  0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
  0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
  0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
  0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
  0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
  0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
  0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d
};

static const UCHAR gAesRcon[11] = {
  0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36
};

static __inline UCHAR
GfMul (UCHAR A, UCHAR B)
{
  UCHAR P = 0u;
  for (ULONG i = 0; i < 8u; i++) {
    if ((B & 1u) != 0u) { P ^= A; }
    UCHAR Hi = (UCHAR)(A & 0x80u);
    A <<= 1u;
    if (Hi != 0u) { A ^= 0x1Bu; }
    B >>= 1u;
  }
  return P;
}

static VOID
Aes128KeyExpand (const UCHAR Key[16], UCHAR RoundKeys[176])
{
  RtlCopyMemory (RoundKeys, Key, 16u);

  for (ULONG i = 4u; i < 44u; i++) {
    UCHAR T[4];
    RtlCopyMemory (T, RoundKeys + (i - 1u) * 4u, 4u);
    if ((i % 4u) == 0u) {
      UCHAR Tmp = T[0];
      T[0] = (UCHAR)(gAesSbox[T[1]] ^ gAesRcon[i / 4u]);
      T[1] = gAesSbox[T[2]];
      T[2] = gAesSbox[T[3]];
      T[3] = gAesSbox[Tmp];
    }
    for (ULONG b = 0; b < 4u; b++) {
      RoundKeys[i * 4u + b] = (UCHAR)(RoundKeys[(i - 4u) * 4u + b] ^ T[b]);
    }
  }
}

static VOID
Aes128DecryptWithSchedule (const UCHAR RoundKeys[176], const UCHAR In[16], UCHAR Out[16])
{
  UCHAR S[16];
  RtlCopyMemory (S, In, 16u);

  // AddRoundKey(10)
  for (ULONG i = 0; i < 16u; i++) {
    S[i] ^= RoundKeys[10u * 16u + i];
  }

  for (ULONG R = 9u; ; R--) {
    // InvShiftRows
    UCHAR T;
    // row 1: right shift 1
    T = S[13]; S[13] = S[9]; S[9] = S[5]; S[5] = S[1]; S[1] = T;
    // row 2: right shift 2
    T = S[2]; S[2] = S[10]; S[10] = T;
    T = S[6]; S[6] = S[14]; S[14] = T;
    // row 3: right shift 3 (= left shift 1)
    T = S[3]; S[3] = S[7]; S[7] = S[11]; S[11] = S[15]; S[15] = T;

    // InvSubBytes
    for (ULONG i = 0; i < 16u; i++) {
      S[i] = gAesInvSbox[S[i]];
    }

    // AddRoundKey(R)
    for (ULONG i = 0; i < 16u; i++) {
      S[i] ^= RoundKeys[R * 16u + i];
    }

    if (R == 0u) {
      break;
    }

    // InvMixColumns
    for (ULONG c = 0; c < 4u; c++) {
      UCHAR *Col = S + c * 4u;
      UCHAR a0 = Col[0], a1 = Col[1], a2 = Col[2], a3 = Col[3];
      Col[0] = (UCHAR)(GfMul (0x0Eu, a0) ^ GfMul (0x0Bu, a1) ^ GfMul (0x0Du, a2) ^ GfMul (0x09u, a3));
      Col[1] = (UCHAR)(GfMul (0x09u, a0) ^ GfMul (0x0Eu, a1) ^ GfMul (0x0Bu, a2) ^ GfMul (0x0Du, a3));
      Col[2] = (UCHAR)(GfMul (0x0Du, a0) ^ GfMul (0x09u, a1) ^ GfMul (0x0Eu, a2) ^ GfMul (0x0Bu, a3));
      Col[3] = (UCHAR)(GfMul (0x0Bu, a0) ^ GfMul (0x0Du, a1) ^ GfMul (0x09u, a2) ^ GfMul (0x0Eu, a3));
    }
  }

  RtlCopyMemory (Out, S, 16u);
  Wpa2SecureZero (S, sizeof (S));
}

BOOLEAN
Wpa2Aes128DecryptBlock (const UCHAR Key16[16], const UCHAR In16[16], UCHAR Out16[16])
{
  UCHAR RoundKeys[176];
  Aes128KeyExpand (Key16, RoundKeys);
  Aes128DecryptWithSchedule (RoundKeys, In16, Out16);
  Wpa2SecureZero (RoundKeys, sizeof (RoundKeys));
  return TRUE;
}

BOOLEAN
Wpa2Aes128KeyUnwrap (
  const UCHAR  Kek[16],
  const UCHAR  *Cipher,
  ULONG        CipherLen,
  UCHAR        *PlainOut,
  ULONG        PlainCap,
  PULONG       OutPlainLen
  )
{
  UCHAR RoundKeys[176];
  UCHAR A[8], B[16], In[16];
  UCHAR R[32][8]; // jusqu'a 256 octets de KeyData
  ULONG N;
  UCHAR Diff = 0u;

  if (OutPlainLen != NULL) { *OutPlainLen = 0u; }
  if ((Cipher == NULL) || (PlainOut == NULL) || (CipherLen < 24u) || ((CipherLen & 7u) != 0u)) {
    return FALSE;
  }
  N = (CipherLen / 8u) - 1u;
  if ((N < 2u) || (N > 32u) || ((N * 8u) > PlainCap)) {
    return FALSE;
  }

  Aes128KeyExpand (Kek, RoundKeys);
  RtlCopyMemory (A, Cipher, 8u);
  for (ULONG i = 0; i < N; i++) {
    RtlCopyMemory (R[i], Cipher + (i + 1u) * 8u, 8u);
  }

  for (LONG j = 5; j >= 0; j--) {
    for (LONG i = (LONG)N; i >= 1; i--) {
      ULONG T = (N * (ULONG)j) + (ULONG)i;
      RtlCopyMemory (In, A, 8u);
      In[4] ^= (UCHAR)(T >> 24);
      In[5] ^= (UCHAR)(T >> 16);
      In[6] ^= (UCHAR)(T >> 8);
      In[7] ^= (UCHAR)T;
      RtlCopyMemory (In + 8u, R[i - 1], 8u);

      Aes128DecryptWithSchedule (RoundKeys, In, B);
      RtlCopyMemory (A, B, 8u);
      RtlCopyMemory (R[i - 1], B + 8u, 8u);
    }
  }

  for (ULONG k = 0; k < 8u; k++) {
    Diff |= (UCHAR)(A[k] ^ 0xA6u);
  }

  if (Diff == 0u) {
    for (ULONG i = 0; i < N; i++) {
      RtlCopyMemory (PlainOut + i * 8u, R[i], 8u);
    }
    if (OutPlainLen != NULL) {
      *OutPlainLen = N * 8u;
    }
  }

  Wpa2SecureZero (RoundKeys, sizeof (RoundKeys));
  Wpa2SecureZero (A, sizeof (A));
  Wpa2SecureZero (B, sizeof (B));
  Wpa2SecureZero (In, sizeof (In));
  Wpa2SecureZero (R, sizeof (R));
  return (Diff == 0u);
}

//
// ---------------------------------------------------------------------------
// Utilitaires RSN IE & KDE
// ---------------------------------------------------------------------------
//

VOID
Wpa2BuildDefaultRsnIe (BOOLEAN AllowTkipGroup, UCHAR OutRsnIe[WPA2_DEFAULT_RSN_LEN])
{
  static const UCHAR DefaultCcmp[WPA2_DEFAULT_RSN_LEN] = {
    0x30u, 20u,
    0x01u, 0x00u,                         // Version = 1
    0x00u, 0x0Fu, 0xACu, 0x04u,           // Group Cipher: CCMP (ou TKIP = 0x02)
    0x01u, 0x00u,                         // Pairwise Count = 1
    0x00u, 0x0Fu, 0xACu, 0x04u,           // Pairwise Cipher: CCMP
    0x01u, 0x00u,                         // AKM Count = 1
    0x00u, 0x0Fu, 0xACu, 0x02u,           // AKM: PSK
    0x00u, 0x00u                          // RSN Capabilities
  };
  RtlCopyMemory (OutRsnIe, DefaultCcmp, WPA2_DEFAULT_RSN_LEN);
  if (AllowTkipGroup) {
    OutRsnIe[7] = 0x02u;
  }
}

BOOLEAN
Wpa2FindRsnIeInTlvs (
  const UCHAR  *Tlvs,
  ULONG        TlvLen,
  UCHAR        *OutRsnIe,
  ULONG        OutCap,
  PULONG       OutLen
  )
{
  ULONG Pos = 0u;

  if (OutLen != NULL) { *OutLen = 0u; }
  if ((Tlvs == NULL) || (TlvLen < 2u)) {
    return FALSE;
  }

  while ((Pos + 2u) <= TlvLen) {
    UCHAR Id  = Tlvs[Pos];
    UCHAR Len = Tlvs[Pos + 1u];
    ULONG Tot = 2u + (ULONG)Len;
    if ((Pos + Tot) > TlvLen) {
      break;
    }
    if ((Id == 0x30u) && (Len >= 4u) && (Tot <= OutCap)) {
      RtlCopyMemory (OutRsnIe, Tlvs + Pos, Tot);
      if (OutLen != NULL) { *OutLen = Tot; }
      return TRUE;
    }
    Pos += Tot;
  }
  return FALSE;
}

static BOOLEAN
ExtractGtkFromKdes (
  const UCHAR  *KeyData,
  ULONG        KeyDataLen,
  PULONG       OutKeyId,
  UCHAR        OutGtk[WPA2_MAX_GTK_LEN],
  PULONG       OutGtkLen
  )
{
  ULONG Pos = 0u;

  *OutKeyId  = 0u;
  *OutGtkLen = 0u;

  while (Pos < KeyDataLen) {
    UCHAR Tag = KeyData[Pos];
    UCHAR Len;
    ULONG ElemTotal;

    if (Tag == 0x00u) {
      break;
    }
    if ((Pos + 2u) > KeyDataLen) {
      break;
    }
    Len = KeyData[Pos + 1u];
    if ((Tag == 0xDDu) && (Len == 0u)) {
      // Sentinelle de bourrage IEEE 802.11i (0xDD suivi de 0x00)
      break;
    }
    ElemTotal = 2u + (ULONG)Len;
    if ((Pos + ElemTotal) > KeyDataLen) {
      break;
    }

    if ((Tag == 0xDDu) && (Len >= 6u) &&
        (KeyData[Pos + 2u] == 0x00u) && (KeyData[Pos + 3u] == 0x0Fu) &&
        (KeyData[Pos + 4u] == 0xACu) && (KeyData[Pos + 5u] == 0x01u)) {
      ULONG KeyBytes = (ULONG)Len - 6u;
      UCHAR KeyIdxByte = KeyData[Pos + 6u];
      if ((KeyBytes == 16u) || (KeyBytes == 32u)) {
        *OutKeyId  = (ULONG)(KeyIdxByte & 0x03u);
        *OutGtkLen = KeyBytes;
        RtlCopyMemory (OutGtk, KeyData + Pos + 8u, KeyBytes);
        return TRUE;
      }
    }
    Pos += ElemTotal;
  }
  return FALSE;
}

//
// ---------------------------------------------------------------------------
// Machine a etats WPA2-PSK 4-way handshake & Group Key handshake
// ---------------------------------------------------------------------------
//

BOOLEAN
Wpa2SetCredentials (
  PBCM_WPA2_CTX  Ctx,
  const CHAR     *Ssid,
  ULONG          SsidLen,
  const CHAR     *Psk,
  ULONG          PskLen,
  PBOOLEAN       OutWasCached
  )
{
  BOOLEAN Same;

  if (OutWasCached != NULL) { *OutWasCached = FALSE; }
  if ((Ctx == NULL) || (Ssid == NULL) || (SsidLen == 0u) || (SsidLen > WPA2_MAX_SSID_LEN) ||
      (Psk == NULL) || (PskLen < 8u) || (PskLen > WPA2_MAX_PSK_LEN)) {
    return FALSE;
  }

  Same = Ctx->HasCredentials &&
         (Ctx->CachedSsidLen == SsidLen) &&
         (Ctx->CachedPskLen  == PskLen) &&
         (MemCmpLex ((const UCHAR *)Ctx->CachedSsid, (const UCHAR *)Ssid, SsidLen) == 0) &&
         (MemCmpLex ((const UCHAR *)Ctx->CachedPsk,  (const UCHAR *)Psk,  PskLen)  == 0);

  if (Same) {
    if (OutWasCached != NULL) { *OutWasCached = TRUE; }
    return TRUE;
  }

  Wpa2SecureZero (Ctx->CachedPsk, sizeof (Ctx->CachedPsk));
  Wpa2SecureZero (Ctx->Pmk, sizeof (Ctx->Pmk));
  RtlZeroMemory (Ctx->CachedSsid, sizeof (Ctx->CachedSsid));

  RtlCopyMemory (Ctx->CachedSsid, Ssid, SsidLen);
  Ctx->CachedSsidLen = SsidLen;
  RtlCopyMemory (Ctx->CachedPsk, Psk, PskLen);
  Ctx->CachedPskLen = PskLen;

  Wpa2DerivePmk (Psk, PskLen, Ssid, SsidLen, Ctx->Pmk);
  Ctx->HasCredentials = TRUE;
  return TRUE;
}

VOID
Wpa2ResetSession (
  PBCM_WPA2_CTX  Ctx,
  const UCHAR    StaMac[6],
  const UCHAR    *RsnIe,
  ULONG          RsnIeLen
  )
{
  if (Ctx == NULL) {
    return;
  }
  RtlCopyMemory (Ctx->StaMac, StaMac, 6u);
  RtlZeroMemory (Ctx->Bssid, 6u);
  Ctx->HaveBssid  = FALSE;
  Ctx->HaveReplay = FALSE;
  Ctx->M1Done     = FALSE;
  Ctx->M3Done     = FALSE;
  Ctx->PtkValid   = FALSE;
  RtlZeroMemory (Ctx->LastReplay, sizeof (Ctx->LastReplay));
  Wpa2SecureZero (Ctx->ANonce, sizeof (Ctx->ANonce));
  Wpa2SecureZero (Ctx->SNonce, sizeof (Ctx->SNonce));
  Wpa2SecureZero (Ctx->Kck, sizeof (Ctx->Kck));
  Wpa2SecureZero (Ctx->Kek, sizeof (Ctx->Kek));
  Wpa2SecureZero (Ctx->Tk,  sizeof (Ctx->Tk));

  Wpa2UpdateRsnIe (Ctx, RsnIe, RsnIeLen);
}

VOID
Wpa2UpdateRsnIe (
  PBCM_WPA2_CTX  Ctx,
  const UCHAR    *RsnIe,
  ULONG          RsnIeLen
  )
{
  if (Ctx == NULL) {
    return;
  }
  if ((RsnIe != NULL) && (RsnIeLen >= 4u) && (RsnIeLen <= WPA2_MAX_RSN_IE_LEN)) {
    RtlZeroMemory (Ctx->StaRsnIe, sizeof (Ctx->StaRsnIe));
    RtlCopyMemory (Ctx->StaRsnIe, RsnIe, RsnIeLen);
    Ctx->StaRsnIeLen = RsnIeLen;
  } else if (Ctx->StaRsnIeLen == 0u) {
    Wpa2BuildDefaultRsnIe (FALSE, Ctx->StaRsnIe);
    Ctx->StaRsnIeLen = WPA2_DEFAULT_RSN_LEN;
  }
}

VOID
Wpa2ClearContext (PBCM_WPA2_CTX Ctx)
{
  if (Ctx != NULL) {
    Wpa2SecureZero (Ctx, sizeof (*Ctx));
  }
}

static VOID
GenerateSNonce (
  PBCM_WPA2_CTX  Ctx,
  ULONGLONG      Entropy,
  const UCHAR    Anonce[WPA2_NONCE_LEN],
  UCHAR          OutSnonce[WPA2_NONCE_LEN]
  )
{
  UCHAR Seed[8 + 6 + 6 + WPA2_NONCE_LEN + 4];
  UCHAR D1[20], D2[20];
  ULONG Cnt = ++Ctx->NonceCounter;

  for (ULONG i = 0; i < 8u; i++) {
    Seed[i] = (UCHAR)(Entropy >> (i * 8u));
  }
  RtlCopyMemory (Seed + 8u,  Ctx->StaMac, 6u);
  RtlCopyMemory (Seed + 14u, Ctx->Bssid,  6u);
  RtlCopyMemory (Seed + 20u, Anonce, WPA2_NONCE_LEN);
  WrBe32 (Seed + 52u, Cnt);

  Wpa2Sha1 (Seed, sizeof (Seed), D1);
  Seed[0] ^= 0x5Au;
  Seed[52] = (UCHAR)(Seed[52] ^ 0xA5u);
  Wpa2Sha1 (Seed, sizeof (Seed), D2);

  RtlCopyMemory (OutSnonce,       D1, 20u);
  RtlCopyMemory (OutSnonce + 20u, D2, 12u);

  Wpa2SecureZero (Seed, sizeof (Seed));
  Wpa2SecureZero (D1, sizeof (D1));
  Wpa2SecureZero (D2, sizeof (D2));
}

static VOID
BuildEapolKeyReply (
  const UCHAR  DstMac[6],
  const UCHAR  SrcMac[6],
  UCHAR        EapolVer,
  USHORT       KeyInfo,
  const UCHAR  Replay[8],
  const UCHAR  *NonceOpt,
  const UCHAR  *KeyDataOpt,
  USHORT       KeyDataLen,
  const UCHAR  Kck[WPA2_KCK_LEN],
  UCHAR        *OutEth,
  PULONG       OutEthLen
  )
{
  ULONG  EapolBodyLen = WPA2_EAPOL_KEY_FIXED_LEN + (ULONG)KeyDataLen;
  ULONG  TotalLen     = WPA2_ETH_HDR_LEN + WPA2_EAPOL_HDR_LEN + EapolBodyLen;
  UCHAR  *Eapol       = OutEth + WPA2_ETH_HDR_LEN;
  UCHAR  *Key         = Eapol + WPA2_EAPOL_HDR_LEN;
  UCHAR  MicFull[20];

  RtlZeroMemory (OutEth, TotalLen);
  RtlCopyMemory (OutEth,      DstMac, 6u);
  RtlCopyMemory (OutEth + 6u, SrcMac, 6u);
  OutEth[12] = (UCHAR)(WPA2_ETH_P_PAE >> 8);
  OutEth[13] = (UCHAR)(WPA2_ETH_P_PAE & 0xFFu);

  Eapol[0] = (EapolVer == 2u) ? 2u : 1u;
  Eapol[1] = EAPOL_TYPE_KEY;
  WrBe16 (Eapol + 2u, (USHORT)EapolBodyLen);

  Key[0] = EAPOL_KEY_DESC_RSN;
  WrBe16 (Key + 1u, KeyInfo);
  WrBe16 (Key + 3u, 0u); // KeyLen = 0 dans M2/M4/G2
  RtlCopyMemory (Key + 5u, Replay, 8u);
  if (NonceOpt != NULL) {
    RtlCopyMemory (Key + 13u, NonceOpt, WPA2_NONCE_LEN);
  }
  WrBe16 (Key + 93u, KeyDataLen);
  if ((KeyDataLen > 0u) && (KeyDataOpt != NULL)) {
    RtlCopyMemory (Key + 95u, KeyDataOpt, KeyDataLen);
  }

  Wpa2HmacSha1 (Kck, WPA2_KCK_LEN, Eapol, WPA2_EAPOL_HDR_LEN + EapolBodyLen, MicFull);
  RtlCopyMemory (Key + 77u, MicFull, 16u);
  Wpa2SecureZero (MicFull, sizeof (MicFull));

  *OutEthLen = TotalLen;
}

static BOOLEAN
VerifyEapolMic (
  const UCHAR  *Eapol,
  ULONG        EapolTotalLen,
  const UCHAR  Kck[WPA2_KCK_LEN]
  )
{
  UCHAR    Scratch[512];
  UCHAR    Computed[20];
  const UCHAR *OrigMic;
  BOOLEAN  Ok;

  if (EapolTotalLen > sizeof (Scratch)) {
    return FALSE;
  }
  RtlCopyMemory (Scratch, Eapol, EapolTotalLen);
  OrigMic = Eapol + WPA2_EAPOL_HDR_LEN + 77u;
  RtlZeroMemory (Scratch + WPA2_EAPOL_HDR_LEN + 77u, 16u);

  Wpa2HmacSha1 (Kck, WPA2_KCK_LEN, Scratch, EapolTotalLen, Computed);
  Ok = ConstTimeEq16 (OrigMic, Computed);

  Wpa2SecureZero (Scratch, sizeof (Scratch));
  Wpa2SecureZero (Computed, sizeof (Computed));
  return Ok;
}

VOID
Wpa2ProcessEapolRx (
  PBCM_WPA2_CTX     Ctx,
  const UCHAR       *EthFrame,
  ULONG             EthLen,
  ULONGLONG         Entropy,
  PBCM_WPA2_ACTION  OutAction
  )
{
  const UCHAR *Eapol, *Key;
  UCHAR       EapolVer, EapolType, DescType;
  USHORT      BodyLen, KeyInfo, KeyDataLen, DescVer;
  ULONG       EapolTotalLen;
  const UCHAR *Replay, *Nonce, *Rsc, *KeyData;
  BOOLEAN     IsPairwise, IsInstall, IsAck, IsMic, IsSecure, IsEncr;

  if (OutAction == NULL) {
    return;
  }
  RtlZeroMemory (OutAction, sizeof (*OutAction));

  if ((Ctx == NULL) || !Ctx->HasCredentials || (EthFrame == NULL)) {
    return;
  }
  if (EthLen < (WPA2_ETH_HDR_LEN + WPA2_EAPOL_HDR_LEN + WPA2_EAPOL_KEY_FIXED_LEN)) {
    return;
  }
  if ((EthFrame[12] != (UCHAR)(WPA2_ETH_P_PAE >> 8)) ||
      (EthFrame[13] != (UCHAR)(WPA2_ETH_P_PAE & 0xFFu))) {
    return;
  }

  Eapol     = EthFrame + WPA2_ETH_HDR_LEN;
  EapolVer  = Eapol[0];
  EapolType = Eapol[1];
  BodyLen   = RdBe16 (Eapol + 2u);
  EapolTotalLen = WPA2_EAPOL_HDR_LEN + (ULONG)BodyLen;

  if ((EapolType != EAPOL_TYPE_KEY) || (BodyLen < WPA2_EAPOL_KEY_FIXED_LEN) ||
      ((WPA2_ETH_HDR_LEN + EapolTotalLen) > EthLen)) {
    return;
  }

  Key        = Eapol + WPA2_EAPOL_HDR_LEN;
  DescType   = Key[0];
  KeyInfo    = RdBe16 (Key + 1u);
  Replay     = Key + 5u;
  Nonce      = Key + 13u;
  Rsc        = Key + 61u;
  KeyDataLen = RdBe16 (Key + 93u);
  KeyData    = Key + WPA2_EAPOL_KEY_FIXED_LEN;

  if ((DescType != EAPOL_KEY_DESC_RSN) ||
      ((WPA2_EAPOL_KEY_FIXED_LEN + (ULONG)KeyDataLen) > (ULONG)BodyLen)) {
    return;
  }

  DescVer    = KeyInfo & WPA_KEY_INFO_VER_MASK;
  IsPairwise = (KeyInfo & WPA_KEY_INFO_PAIRWISE) != 0u;
  IsInstall  = (KeyInfo & WPA_KEY_INFO_INSTALL) != 0u;
  IsAck      = (KeyInfo & WPA_KEY_INFO_ACK) != 0u;
  IsMic      = (KeyInfo & WPA_KEY_INFO_MIC) != 0u;
  IsSecure   = (KeyInfo & WPA_KEY_INFO_SECURE) != 0u;
  IsEncr     = (KeyInfo & WPA_KEY_INFO_ENCR_KEY_DATA) != 0u;

  if (DescVer != WPA_KEY_INFO_VER_HMAC_AES) {
    OutAction->Error = TRUE;
    return;
  }

  //
  // Message 1 / 4 : Pairwise=1, Ack=1, MIC=0, Install=0
  //
  if (IsPairwise && IsAck && !IsMic && !IsInstall) {
    UCHAR Ptk[WPA2_PTK_LEN];

    if (Ctx->M3Done && Ctx->HaveReplay && (MemCmpLex (Replay, Ctx->LastReplay, 8u) <= 0)) {
      return;
    }

    RtlCopyMemory (Ctx->Bssid, EthFrame + 6u, 6u);
    Ctx->HaveBssid = TRUE;
    RtlCopyMemory (Ctx->ANonce, Nonce, WPA2_NONCE_LEN);
    RtlCopyMemory (Ctx->LastReplay, Replay, 8u);
    Ctx->HaveReplay = TRUE;
    Ctx->M1Done     = TRUE;
    Ctx->M3Done     = FALSE;

    GenerateSNonce (Ctx, Entropy, Ctx->ANonce, Ctx->SNonce);
    Wpa2Prf384 (Ctx->Pmk, Ctx->Bssid, Ctx->StaMac, Ctx->ANonce, Ctx->SNonce, Ptk);
    RtlCopyMemory (Ctx->Kck, Ptk, WPA2_KCK_LEN);
    RtlCopyMemory (Ctx->Kek, Ptk + WPA2_KCK_LEN, WPA2_KEK_LEN);
    RtlCopyMemory (Ctx->Tk,  Ptk + WPA2_KCK_LEN + WPA2_KEK_LEN, WPA2_TK_LEN);
    Ctx->PtkValid = TRUE;
    Wpa2SecureZero (Ptk, sizeof (Ptk));

    if (Ctx->StaRsnIeLen == 0u) {
      Wpa2BuildDefaultRsnIe (FALSE, Ctx->StaRsnIe);
      Ctx->StaRsnIeLen = WPA2_DEFAULT_RSN_LEN;
    }

    BuildEapolKeyReply (Ctx->Bssid, Ctx->StaMac, EapolVer,
                        (USHORT)(WPA_KEY_INFO_VER_HMAC_AES | WPA_KEY_INFO_PAIRWISE | WPA_KEY_INFO_MIC),
                        Replay, Ctx->SNonce, Ctx->StaRsnIe, (USHORT)Ctx->StaRsnIeLen, Ctx->Kck,
                        OutAction->TxFrame, &OutAction->TxLen);
    OutAction->HasTxFrame = TRUE;
    OutAction->Handled    = TRUE;
    return;
  }

  //
  // Message 3 / 4 : Pairwise=1, Ack=1, MIC=1, Install=1
  //
  if (IsPairwise && IsAck && IsMic && IsInstall) {
    UCHAR Plain[256];
    ULONG PlainLen = 0u;
    ULONG GtkId = 0u, GtkLen = 0u;
    UCHAR Gtk[WPA2_MAX_GTK_LEN];

    if (!Ctx->M1Done || !Ctx->PtkValid || !IsEncr || (KeyDataLen < 24u)) {
      OutAction->Error = TRUE;
      return;
    }
    if (MemCmpLex (EthFrame + 6u, Ctx->Bssid, 6u) != 0) {
      return;
    }
    if (MemCmpLex (Nonce, Ctx->ANonce, WPA2_NONCE_LEN) != 0) {
      OutAction->Error = TRUE;
      return;
    }
    if (Ctx->HaveReplay && (MemCmpLex (Replay, Ctx->LastReplay, 8u) < 0)) {
      return;
    }
    if (!VerifyEapolMic (Eapol, EapolTotalLen, Ctx->Kck)) {
      OutAction->Error = TRUE;
      return;
    }
    if (!Wpa2Aes128KeyUnwrap (Ctx->Kek, KeyData, KeyDataLen, Plain, sizeof (Plain), &PlainLen)) {
      OutAction->Error = TRUE;
      return;
    }
    if (!ExtractGtkFromKdes (Plain, PlainLen, &GtkId, Gtk, &GtkLen)) {
      Wpa2SecureZero (Plain, sizeof (Plain));
      OutAction->Error = TRUE;
      return;
    }
    Wpa2SecureZero (Plain, sizeof (Plain));

    RtlCopyMemory (Ctx->LastReplay, Replay, 8u);
    Ctx->M3Done = TRUE;

    BuildEapolKeyReply (Ctx->Bssid, Ctx->StaMac, EapolVer,
                        (USHORT)(WPA_KEY_INFO_VER_HMAC_AES | WPA_KEY_INFO_PAIRWISE |
                                 WPA_KEY_INFO_MIC | WPA_KEY_INFO_SECURE),
                        Replay, NULL, NULL, 0u, Ctx->Kck,
                        OutAction->TxFrame, &OutAction->TxLen);
    OutAction->HasTxFrame        = TRUE;
    OutAction->InstallPtk        = TRUE;
    RtlCopyMemory (OutAction->Bssid, Ctx->Bssid, 6u);
    RtlCopyMemory (OutAction->Tk, Ctx->Tk, WPA2_TK_LEN);
    OutAction->InstallGtk        = TRUE;
    OutAction->GtkKeyId          = GtkId;
    OutAction->GtkLen            = GtkLen;
    RtlCopyMemory (OutAction->Gtk, Gtk, GtkLen);
    RtlCopyMemory (OutAction->GtkRsc, Rsc, 6u);
    OutAction->HandshakeComplete = TRUE;
    OutAction->Handled           = TRUE;

    Wpa2SecureZero (Gtk, sizeof (Gtk));
    return;
  }

  //
  // Group Key Handshake Message 1 / 2 : Pairwise=0, Ack=1, MIC=1, Secure=1
  //
  if (!IsPairwise && IsAck && IsMic && IsSecure && IsEncr) {
    UCHAR Plain[256];
    ULONG PlainLen = 0u;
    ULONG GtkId = 0u, GtkLen = 0u;
    UCHAR Gtk[WPA2_MAX_GTK_LEN];

    if (!Ctx->M3Done || !Ctx->PtkValid || (KeyDataLen < 24u)) {
      return;
    }
    if (MemCmpLex (EthFrame + 6u, Ctx->Bssid, 6u) != 0) {
      return;
    }
    if (Ctx->HaveReplay && (MemCmpLex (Replay, Ctx->LastReplay, 8u) < 0)) {
      return;
    }
    if (!VerifyEapolMic (Eapol, EapolTotalLen, Ctx->Kck)) {
      OutAction->Error = TRUE;
      return;
    }
    if (!Wpa2Aes128KeyUnwrap (Ctx->Kek, KeyData, KeyDataLen, Plain, sizeof (Plain), &PlainLen)) {
      OutAction->Error = TRUE;
      return;
    }
    if (!ExtractGtkFromKdes (Plain, PlainLen, &GtkId, Gtk, &GtkLen)) {
      Wpa2SecureZero (Plain, sizeof (Plain));
      OutAction->Error = TRUE;
      return;
    }
    Wpa2SecureZero (Plain, sizeof (Plain));

    RtlCopyMemory (Ctx->LastReplay, Replay, 8u);

    BuildEapolKeyReply (Ctx->Bssid, Ctx->StaMac, EapolVer,
                        (USHORT)(WPA_KEY_INFO_VER_HMAC_AES | WPA_KEY_INFO_MIC | WPA_KEY_INFO_SECURE),
                        Replay, NULL, NULL, 0u, Ctx->Kck,
                        OutAction->TxFrame, &OutAction->TxLen);
    OutAction->HasTxFrame = TRUE;
    OutAction->InstallGtk = TRUE;
    OutAction->GtkKeyId   = GtkId;
    OutAction->GtkLen     = GtkLen;
    RtlCopyMemory (OutAction->Gtk, Gtk, GtkLen);
    RtlCopyMemory (OutAction->GtkRsc, Rsc, 6u);
    OutAction->Handled    = TRUE;

    Wpa2SecureZero (Gtk, sizeof (Gtk));
  }
}
