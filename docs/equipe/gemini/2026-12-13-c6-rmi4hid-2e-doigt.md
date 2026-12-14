# C6 — Analyse `rmi4hid` : « en portrait, le 2e doigt part toujours en bas à droite »

**Auteur :** Gemini · **Date :** 13/12/2026 · **Cible :** `drivers/rmi4hid/rmi4hid.c` (lecture seule ici — patch unifié prêt à appliquer après revue par `Claude`).

---

## 1. Cause racine identifiée (`[PROUVÉ]` sources + `[DÉDUIT]` mécanisme)

### 1.1 Pas F12 codé en dur à 8 octets vs format réel à 7 octets sur SM-T700 (`s5707`)

1. **`[PROUVÉ]` Configuration Synaptics `klimt` (SM-T700, `s5707`)** :
   - `third_party/kernel-klimt/drivers/input/touchscreen/synaptics_dsx/synaptics_i2c_rmi.h:57-72` : sous `CONFIG_KLIMT`, `REPORT_2D_W` est défini, mais **`REPORT_2D_Z` n'est PAS défini**.
   - `synaptics_i2c_rmi.h:633-646` :
     ```c
     struct synaptics_rmi4_f12_finger_data {
         unsigned char object_type_and_status; // 0 (bit 0 de CTRL28)
         unsigned char x_lsb;                  // 1 (bit 1)
         unsigned char x_msb;                  // 2 (bit 2)
         unsigned char y_lsb;                  // 3 (bit 3)
         unsigned char y_msb;                  // 4 (bit 4)
         // pas de z (REPORT_2D_Z desactive -> bit 5 = 0 dans CTRL28)
         unsigned char wx;                     // 5 (bit 6)
         unsigned char wy;                     // 6 (bit 7)
     }; // sizeof == 7 octets !
     ```
   - `synaptics_i2c_rmi.c:2123-2130` écrit **`F12_2D_CTRL28 = 0xDF`** (`RPT_DEFAULT | RPT_WX | RPT_WY`, sans `RPT_Z`), soit **7 octets par contact**, et `TouchPowerSequence` dans `rmi4hid.c:238-244` remet le `s5707` à l'état d'usine par reset matériel (`GPG1(1)`).
2. **`[PROUVÉ]` Hypothèse figée dans `drivers/rmi4hid/rmi4hid.c:26,264-288,343-354`** :
   - `F12_RECORD` est figé à **`8`** (`rmi4hid.c:26`), sans lire `F12_2D_QUERY5` ni `F12_2D_CTRL28`.
   - Chaque enregistrement `i` est lu à `&Buf[i * 8]`.
3. **`[DÉDUIT]` Pourquoi le 1er doigt est exact et le 2e part systématiquement en bas à droite `(1599, 2559)`** :
   Lorsque le `s5707` envoie des enregistrements de **7 octets** (`CTRL28 = 0xDF`) :
   - **Contact `i = 0` (`Buf[0..6]`)** : `R[0..4]` tombe exactement sur `(type0, X0_l, X0_h, Y0_l, Y0_h)` -> **1er doigt 100 % précis**.
   - **Contact `i = 1` (`Buf[7..13]`)**, lu par erreur à `&Buf[8]` (**décalage +1 octet**) :
     - `R[0] = Buf[8] = X1_lsb` -> `(R[0] & 7) != 0` dans **87,5 %** des positions (`Down = TRUE`),
     - `X = Buf[9] | (Buf[10] << 8) = X1_msb | (Y1_lsb << 8)` -> dès que `Y1_lsb >= 7` (**97,3 %** de l'écran), `X >= 1792 > 1599` -> **borné à `TOUCH_MAX_X = 1599` (bord droit)** à `rmi4hid.c:350`,
     - `Y = Buf[11] | (Buf[12] << 8) = Y1_msb | (wx1 << 8)` -> dès que la largeur `wx1 >= 10` (cas quasi permanent pour un doigt), `Y >= 2560 > 2559` -> **borné à `TOUCH_MAX_Y = 2559` (bord bas)** à `rmi4hid.c:351`.
   - Résultat exact observé en portrait : le 2e doigt reste collé en bas à droite `(1599, 2559)` dès qu'il touche l'écran.

### 1.2 Points secondaires relevés dans `drivers/rmi4hid/rmi4hid.c`

- **Absence de `F12_2D_DATA15` (`object_attention`) et `F12_2D_CTRL23` (`max_reported_objects`)** :
  - `synaptics_i2c_rmi.c:2044,2075-2094` lit `CTRL23[1]` pour connaître le nombre réel de doigts supportés (ex. `10`) et `QUERY8[2] bit 7` pour localiser `DATA15` (masque de présence des doigts actifs), limitant ainsi la lecture I²C au plus grand index actif (ou précédemment actif) plutôt que d'effectuer une lecture fixe de `80` octets.
- **Fuite d'attributs globaux HID dans `FINGER(n)` (`rmi4hid.c:55-66`)** :
  - `Unit Exponent (-2)`, `Unit (cm)` et `Physical Maximum (1810)` restent actifs en sortie de `FINGER(0)` et fuient sur `Tip Switch`, `Contact Identifier` des `FINGER(1..9)` et sur `Contact Count` (`rmi4hid.c:76-81`). Remettre ces items globaux à `0` avant `End Collection` rend le descripteur conforme USB HID 1.11 §6.2.2.7.
- **Reconfiguration après reset spontané (`rmi4hid.c:337-341`)** :
  - Si `St[0] & 0x80` survient et qu'on écrit `F12_2D_CTRL28`, il faut aussi réécrire `CTRL28` lors de la reconfiguration en ISR.

---

## 2. Correctif proposé + diagnostic terrain

### Choix de conception du patch
1. **Découverte dynamique de `F12_2D_CTRL23` et `F12_2D_CTRL28`** via `F12_2D_QUERY5` (`F12Query + 5`, 5 octets) :
   - Lecture préalable de `CTRL28` et journalisation dans `OsLog` (`ctrl28 pre 0x%02x`) pour confirmer définitivement sur matériel le masque NVM du `s5707` (`0xDF` attendu si 7 octets).
   - Calcul automatique du pas réel **`C->F12Stride = PopCount8(Ctrl28)`** et des offsets exacts de `Type, X_LSB, X_MSB, Y_LSB, Y_MSB` si `(Ctrl28 & 0x1F) == 0x1F` (ou forçage `Ctrl28 = 0x1F` si `Ctrl28` diffère, avec relecture). Le patch ci-dessous conserve le masque lu s'il contient déjà `0x1F` (aucune dépendance sur l'inscriptibilité de `CTRL28`) et tente d'écrire `0x1F` uniquement si `(Ctrl28 & 0x1F) != 0x1F`, tout en calculant `F12Stride = PopCount8(Ctrl28)` dans tous les cas.
2. **Support `F12_2D_QUERY7/8` et `F12_2D_DATA15`** :
   - Lecture de `SizeQ8` (`F12Query + 7`), puis `Q8` (`F12Query + 8`), calcul exact de `F12Off` (`Q8[1] & 1`), `F12Data15Off` et `F12Data15Size` (`(F12MaxContacts + 7) / 8`).
   - Lecture bornée à `ToProcess * C->F12Stride` octets, où `ToProcess = max(HighestData15Bit, PrevHighest)` (et `F12MaxContacts` si `DATA15` absent).
3. **Log diagnostic ciblé multi-doigts** :
   - Dès que `>= 2` contacts sont détectés (les 5 premières occurrences), écrit dans `OsLog` `Data15`, `F12Stride` et les `16` premiers octets bruts de `Buf[]` ainsi que `(X, Y)` décodés pour les slots 0 et 1. Permet une validation immédiate avec `bench.py` / `usbdbg.py oslog`.
4. **Hygiène descripteur HID `FINGER(n)`** : réinitialisation de `Physical Minimum/Maximum`, `Unit Exponent`, `Unit` à `0` en fin de collection logique.

---

## 3. Patch unifié pour `drivers/rmi4hid/rmi4hid.c`

> Note : fichier non modifié directement (périmètre réservé à Claude). Revoir puis appliquer avec `git apply` depuis la racine du dépôt.

```diff
--- a/drivers/rmi4hid/rmi4hid.c
+++ b/drivers/rmi4hid/rmi4hid.c
@@ -23,7 +23,7 @@
 #define MAX_CONTACTS   10
 #define TOUCH_MAX_X    1599
 #define TOUCH_MAX_Y    2559
-#define F12_RECORD     8
+#define F12_MAX_RECORD 12
 #define REPORTID_TOUCH     1
 #define REPORTID_MAXCOUNT  2
 
@@ -63,6 +63,10 @@ typedef struct { UCHAR ReportId; UCHAR MaxCount; } HID_MAXCOUNT_REPORT;
     0x46, 0x12, 0x07,              /*     Physical Maximum (1810)       */ \
     0x09, 0x31,                    /*     Usage (Y)                     */ \
     0x81, 0x02,                    /*     Input (Data,Var,Abs)          */ \
+    0x35, 0x00,                    /*     Physical Minimum (0)          */ \
+    0x45, 0x00,                    /*     Physical Maximum (0)          */ \
+    0x55, 0x00,                    /*     Unit Exponent (0)             */ \
+    0x65, 0x00,                    /*     Unit (None)                   */ \
     0xC0                           /*   End Collection                  */
 
 static UCHAR mReportDescriptor[] = {
@@ -107,10 +111,13 @@ typedef struct {
   WDFINTERRUPT  Interrupt;
   LARGE_INTEGER Connection;
   UCHAR         CurPage;
-  UCHAR         F01Data, F01Ctrl, F01Query, F12Data, F12Query, F12Mask, F12Off;
+  UCHAR         F01Data, F01Ctrl, F01Query, F12Data, F12Ctrl, F12Query, F12Mask, F12Off;
+  UCHAR         F12Stride, F12MaxContacts, F12PrevHigh;
+  UCHAR         F12Ctrl28Off, F12Ctrl28Val, F12Data15Off, F12Data15Size;
+  BOOLEAN       F12HasCtrl28;
   BOOLEAN       Ready;
   FINGER_STATE  Fingers[MAX_CONTACTS];
-  ULONG         Irqs, Delivered, Dropped, Ioctls, Useless, Throttled;
+  ULONG         Irqs, Delivered, Dropped, Ioctls, Useless, Throttled, MultiLogs;
 } DEVICE_CONTEXT, *PDEVICE_CONTEXT;
 WDF_DECLARE_CONTEXT_TYPE_WITH_NAME (DEVICE_CONTEXT, GetCtx)
 
@@ -260,30 +267,85 @@ static NTSTATUS RmiWrite1 (PDEVICE_CONTEXT C, USHORT Addr, UCHAR V)
   B[0] = (UCHAR)Addr; B[1] = V; return SpbWrite (C, B, 2);
 }
 
+static UCHAR PopCount8 (UCHAR V)
+{
+  UCHAR n = 0;
+  while (V != 0) { n = (UCHAR)(n + (V & 1u)); V >>= 1; }
+  return n;
+}
+
 /* PDT page 0 + configuration F01 (TouchDxe SynapticsRmi4Init). */
 static NTSTATUS Rmi4Init (PDEVICE_CONTEXT C)
 {
-  UCHAR E[6], Q8[4], Clr[2], IntBit = 0; NTSTATUS S;
+  UCHAR E[6], Q5[5], SizeQ8 = 0, Q8[4], C23[2], Ctrl28 = 0, Clr[2], IntBit = 0;
+  UCHAR Ctrl23Off;
+  NTSTATUS S;
   C->CurPage = 0xFE;
   for (USHORT A = 0xE9; A >= 0x0A; A -= 6) {
     S = RmiRead (C, A, E, 6);
     if (!NT_SUCCESS (S)) return S;
     if (E[5] == 0 || E[5] == 0xFF) break;
     if (E[5] == 0x01) { C->F01Query = E[0]; C->F01Ctrl = E[2]; C->F01Data = E[3]; }
     if (E[5] == 0x12 && IntBit + (E[4] & 7) > 8) return STATUS_NOT_SUPPORTED;
-    if (E[5] == 0x12) { C->F12Query = E[0]; C->F12Data = E[3]; C->F12Mask = (UCHAR)(((1u << (E[4] & 7)) - 1u) << IntBit); }
+    if (E[5] == 0x12) {
+      C->F12Query = E[0]; C->F12Ctrl = E[2]; C->F12Data = E[3];
+      C->F12Mask = (UCHAR)(((1u << (E[4] & 7)) - 1u) << IntBit);
+    }
     IntBit = (UCHAR)(IntBit + (E[4] & 7));
   }
   if (C->F01Data == 0 || C->F12Data == 0) return STATUS_NOT_FOUND;
+
+  /* F12_2D_QUERY5 : presence des registres CTRL0..CTRL31 -> CTRL23 (max doigts) et CTRL28 (format) */
+  C->F12MaxContacts = MAX_CONTACTS;
+  C->F12Stride      = 7; /* defaut s5707 klimt : type,x_l,x_h,y_l,y_h,wx,wy (pas de Z) */
+  C->F12HasCtrl28   = FALSE;
+  C->F12Data15Size  = 0;
+  C->F12PrevHigh    = 0;
+  RtlZeroMemory (Q5, sizeof (Q5));
+  if (NT_SUCCESS (RmiRead (C, (USHORT)(C->F12Query + 5), Q5, sizeof (Q5)))) {
+    if ((Q5[3] & 0x80u) != 0) {
+      Ctrl23Off = (UCHAR)(PopCount8 (Q5[1]) + PopCount8 (Q5[2]) + PopCount8 (Q5[3] & 0x7Fu));
+      if (NT_SUCCESS (RmiRead (C, (USHORT)(C->F12Ctrl + Ctrl23Off), C23, sizeof (C23))) &&
+          C23[1] > 0 && C23[1] < MAX_CONTACTS) {
+        C->F12MaxContacts = C23[1];
+      }
+    }
+    if ((Q5[4] & 0x10u) != 0) {
+      C->F12Ctrl28Off = (UCHAR)(PopCount8 (Q5[1]) + PopCount8 (Q5[2]) + PopCount8 (Q5[3]) + PopCount8 (Q5[4] & 0x0Fu));
+      if (NT_SUCCESS (RmiRead (C, (USHORT)(C->F12Ctrl + C->F12Ctrl28Off), &Ctrl28, 1))) {
+        UCHAR PreCtrl28 = Ctrl28;
+        if ((Ctrl28 & 0x1Fu) != 0x1Fu) {
+          (VOID)RmiWrite1 (C, (USHORT)(C->F12Ctrl + C->F12Ctrl28Off), 0x1Fu);
+          (VOID)RmiRead (C, (USHORT)(C->F12Ctrl + C->F12Ctrl28Off), &Ctrl28, 1);
+        }
+        C->F12HasCtrl28 = TRUE;
+        C->F12Ctrl28Val = Ctrl28;
+        C->F12Stride    = PopCount8 (Ctrl28);
+        if (C->F12Stride < 5 || C->F12Stride > F12_MAX_RECORD) C->F12Stride = 7;
+        OsLog ("rmi4hid: F12 Q5=%02x.%02x.%02x.%02x c28=%02x->%02x stride=%u max=%u",
+               Q5[1], Q5[2], Q5[3], Q5[4], PreCtrl28, Ctrl28, C->F12Stride, C->F12MaxContacts);
+      }
+    }
+  }
+
+  /* F12_2D_QUERY7/8 : DATA1 offset + DATA15 (object_attention) */
   RtlZeroMemory (Q8, sizeof (Q8));
-  if (NT_SUCCESS (RmiRead (C, (USHORT)(C->F12Query + 8), Q8, sizeof (Q8)))) C->F12Off = Q8[1] & 1;
+  if (NT_SUCCESS (RmiRead (C, (USHORT)(C->F12Query + 7), &SizeQ8, 1))) {
+    if (SizeQ8 > sizeof (Q8)) SizeQ8 = sizeof (Q8);
+    if (SizeQ8 >= 2 && NT_SUCCESS (RmiRead (C, (USHORT)(C->F12Query + 8), Q8, SizeQ8))) {
+      C->F12Off = Q8[1] & 1;
+      if (SizeQ8 >= 3 && (Q8[2] & 0x80u) != 0) {
+        C->F12Data15Off  = (UCHAR)(PopCount8 (Q8[1]) + PopCount8 (Q8[2] & 0x7Fu));
+        C->F12Data15Size = (UCHAR)((C->F12MaxContacts + 7u) / 8u);
+        if (C->F12Data15Size > 2) C->F12Data15Size = 2;
+      }
+    }
+  }
   if (!C->F12Mask) return STATUS_NOT_SUPPORTED;
   S = RmiWrite1 (C, C->F01Ctrl, 0x80);
   if (NT_SUCCESS (S)) S = RmiWrite1 (C, (USHORT)(C->F01Ctrl + 1), C->F12Mask);
   if (NT_SUCCESS (S)) S = RmiRead (C, C->F01Data, Clr, sizeof (Clr));
   if (!NT_SUCCESS (S)) return S;
-  RegU (C, L"F12Data", C->F12Data); RegU (C, L"F12Mask", C->F12Mask); RegU (C, L"F12Off", C->F12Off);
-  OsLog ("rmi4hid: F01 d%02x c%02x F12 d%02x mask %02x off %u", C->F01Data, C->F01Ctrl, C->F12Data, C->F12Mask, C->F12Off);
+  RegU (C, L"F12Data", C->F12Data); RegU (C, L"F12Mask", C->F12Mask);
+  RegU (C, L"F12Off", C->F12Off);   RegU (C, L"F12Stride", C->F12Stride);
+  OsLog ("rmi4hid: F01 d%02x c%02x F12 d%02x mask %02x off %u stride %u d15(%u/%u)",
+         C->F01Data, C->F01Ctrl, C->F12Data, C->F12Mask, C->F12Off, C->F12Stride, C->F12Data15Off, C->F12Data15Size);
   return STATUS_SUCCESS;
 }
 
@@ -321,7 +383,9 @@ static VOID SendReport (PDEVICE_CONTEXT Ctx)
 BOOLEAN EvtIsr (WDFINTERRUPT Interrupt, ULONG MessageId)
 {
   PDEVICE_CONTEXT C = GetCtx (WdfInterruptGetDevice (Interrupt));
-  UCHAR St[2] = { 0xEE, 0xEE }, Buf[MAX_CONTACTS * F12_RECORD];
+  UCHAR St[2] = { 0xEE, 0xEE }, D15[2] = { 0, 0 }, Buf[MAX_CONTACTS * F12_MAX_RECORD];
+  UCHAR ToProc, High = 0, ActiveCnt = 0;
+  USHORT ObjAttn = 0;
   UNREFERENCED_PARAMETER (MessageId);
   NTSTATUS S;
   C->Irqs++;
@@ -338,19 +402,48 @@ BOOLEAN EvtIsr (WDFINTERRUPT Interrupt, ULONG MessageId)
     OsLog ("rmi4hid: reset/config perdue (f01 %02x), reconfiguration", St[0]);
     if (!NT_SUCCESS (RmiWrite1 (C, C->F01Ctrl, 0x80))) goto Useless;
     if (!NT_SUCCESS (RmiWrite1 (C, (USHORT)(C->F01Ctrl + 1), C->F12Mask))) goto Useless;
+    if (C->F12HasCtrl28) (VOID)RmiWrite1 (C, (USHORT)(C->F12Ctrl + C->F12Ctrl28Off), C->F12Ctrl28Val);
   }
   if ((St[1] & C->F12Mask) == 0) goto Useless;
-  if (!NT_SUCCESS (RmiRead (C, (USHORT)(C->F12Data + C->F12Off), Buf, sizeof (Buf)))) goto Useless;
+  ToProc = C->F12MaxContacts;
+  if (C->F12Data15Size > 0) {
+    if (!NT_SUCCESS (RmiRead (C, (USHORT)(C->F12Data + C->F12Data15Off), D15, C->F12Data15Size))) goto Useless;
+    ObjAttn = D15[0];
+    if (C->F12Data15Size > 1) ObjAttn |= (USHORT)((D15[1] & 0x07u) << 8);
+    for (UCHAR k = ToProc; k > 0; k--) {
+      if ((ObjAttn & (1u << (k - 1))) != 0) { ToProc = k; break; }
+      if (k == 1) ToProc = 0;
+    }
+    if (C->F12PrevHigh > ToProc) ToProc = C->F12PrevHigh;
+  }
+  if (ToProc > MAX_CONTACTS) ToProc = MAX_CONTACTS;
+  if (ToProc > 0) {
+    if (!NT_SUCCESS (RmiRead (C, (USHORT)(C->F12Data + C->F12Off), Buf, (ULONG)ToProc * C->F12Stride))) goto Useless;
+  }
   C->Useless = 0;
   for (ULONG i = 0; i < MAX_CONTACTS; i++) {
-    PUCHAR R = &Buf[i * F12_RECORD];
-    USHORT X = (USHORT)(R[1] | (R[2] << 8)), Y = (USHORT)(R[3] | (R[4] << 8));
-    BOOLEAN Down = ((R[0] & 7) != 0) && !(X == 0xFFFF && Y == 0xFFFF);
+    BOOLEAN Down = FALSE;
+    if (i < ToProc) {
+      PUCHAR R = &Buf[i * C->F12Stride];
+      USHORT X = (USHORT)(R[1] | (R[2] << 8)), Y = (USHORT)(R[3] | (R[4] << 8));
+      Down = ((R[0] & 7) != 0) && !(X == 0xFFFF && Y == 0xFFFF);
+      if (Down) {
+        C->Fingers[i].X = X > TOUCH_MAX_X ? TOUCH_MAX_X : X;
+        C->Fingers[i].Y = Y > TOUCH_MAX_Y ? TOUCH_MAX_Y : Y;
+      }
+    }
     if (Down) {
-      C->Fingers[i].X = X > TOUCH_MAX_X ? TOUCH_MAX_X : X;
-      C->Fingers[i].Y = Y > TOUCH_MAX_Y ? TOUCH_MAX_Y : Y;
+      High = (UCHAR)(i + 1);
+      ActiveCnt++;
     }
     C->Fingers[i].Down = Down;
   }
+  C->F12PrevHigh = High;
+  if (ActiveCnt >= 2 && C->MultiLogs < 5) {
+    C->MultiLogs++;
+    OsLog ("rmi4hid: 2F stride=%u d15=%04x b0=%02x.%02x.%02x.%02x.%02x.%02x.%02x b1=%02x.%02x.%02x.%02x.%02x.%02x.%02x -> (%u,%u) (%u,%u)",
+           C->F12Stride, ObjAttn,
+           Buf[0], Buf[1], Buf[2], Buf[3], Buf[4], Buf[5], Buf[6],
+           Buf[C->F12Stride + 0], Buf[C->F12Stride + 1], Buf[C->F12Stride + 2], Buf[C->F12Stride + 3],
+           Buf[C->F12Stride + 4], Buf[C->F12Stride + 5], Buf[C->F12Stride + 6],
+           C->Fingers[0].X, C->Fingers[0].Y, C->Fingers[1].X, C->Fingers[1].Y);
+  }
   SendReport (C);
   return TRUE;
 Useless:
@@ -433,7 +526,8 @@ static NTSTATUS TouchEntry (WDFDEVICE Device, WDF_POWER_DEVICE_STATE Previous)
   PDEVICE_CONTEXT C = GetCtx (Device);
   NTSTATUS S;
   UNREFERENCED_PARAMETER (Previous);
   C->Ready = FALSE;
-  C->F01Data = C->F12Data = C->F12Mask = C->F12Off = 0;
+  C->F01Data = C->F12Data = C->F12Ctrl = C->F12Mask = C->F12Off = 0;
+  C->F12PrevHigh = C->F12Data15Size = 0;
+  C->F12HasCtrl28 = FALSE;
   RtlZeroMemory (C->Fingers, sizeof (C->Fingers));
   TouchPowerSequence (C);
```

---

## 4. Résultat attendu sur tablette après application

1. Au démarrage (`Rmi4Init`) :
   - `rmi4hid: F12 Q5=... c28=df->df stride=7 max=10` (confirmation attendue : `c28=df`, pas `0xFF`, soit `7` octets/doigt).
2. Au test avec 2 doigts simultanés :
   - `b0` et `b1` démarrent tous deux par l'octet `type` (`01`), suivi de `X_l, X_h, Y_l, Y_h, wx, wy`, et les deux coordonnées `(X, Y)` suivent fidèlement chaque doigt sans saturation à `(1599, 2559)`.
