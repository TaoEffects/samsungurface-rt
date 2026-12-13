# G3 — Luminosité AMOLED SM-T700 (S6E3HA1 + MIPI DSIM1 Exynos 5420)

**Auteur :** Gemini  
**Date :** 2026-12-13  
**Objet :** Réponse à la priorité **G3** : identification du panneau SM-T700, séquence MIPI DSI minimale vers ~40 % depuis le firmware EDK2, contrôleur DSIM1 Exynos 5420, et feuille de route KMDOD.

---

## 1. Identification exacte du panneau et du chemin d'affichage (SM-T700 `klimtwifi`)

| Élément | Valeur SM-T700 (`klimtwifi`) | Niveau de preuve |
|---|---|---|
| **Contrôleur panneau AMOLED** | **Samsung S6E3HA1** (WQXGA 8,4", `1600×2560`, mode portrait natif) — différent du `S6TNMR7` du 10,5" SM-T800/T805 (`chagall`) | `[PROUVÉ : SimpleFbDxe.c:38]` (`SM-T700 S6E3HA1 AMOLED, CONFIG_FB_HW_TRIGGER=y`) ; `[SOURCE : kernel Samsung klimtwifi / LineageOS exynos5420]` |
| **Mode d'interface FIMD1/DSI** | **MIPI-DSI Command Mode (I80 + déclenchement matériel TE)** via `FIMD1 TRIGCON (0x144201A4)` | `[PROUVÉ : SimpleFbDxe.c:38-58]` |
| **Fichiers noyau Samsung `klimtwifi`** | Sous `drivers/video/exynos/` (ou `drivers/video/samsung/`) : `s6e3ha1_mipi_lcd.c` (ou `s6e3ha1.c`), `s6e3ha1_param.h`, `aid_dimming.h` / `smart_dimming.c`, et pilote hôte `exynos_mipi_dsi.c` / `decon_display` | `[SOURCE : architecture noyau Samsung Exynos 5420]` |
| **Contrôleur hôte MIPI DSIM** | **`dsi@14500000`** (`0x14500000`, taille `0x10000`, GIC SPI 82 = GSI 114, domaine `pd_disp1`, horloges `CLK_DSIM1` + `CLK_SCLK_MIPI1`) | `[SOURCE : Linux mainline arch/arm/boot/dts/exynos5420.dtsi]` |
| **Framebuffer actif** | `0x67000000` (`1600×2560×32 bpp`, stride `1600` px) laissé actif par S-Boot | `[PROUVÉ : SimpleFbDxe.c:5-8, chagalllteMem.c:10-11]` |

### Deux problèmes trouvés dans le firmware EDK2 actuel avant tout accès DSIM1

1. **Adresse DSIM fausse dans `DiagTraceDxe.c` :** `[PROUVÉ : firmware/Exynos5420Pkg/Drivers/DiagTraceDxe/DiagTraceDxe.c:137]` commente `DSIM0 (0x145D0000)`. Sur Exynos 5420, le contrôleur DSIM1 relié au panneau principal est à **`0x14500000`** `[SOURCE : exynos5420.dtsi]`.
2. **`0x14500000` n'est PAS mappé dans la table MMU de `chagalllteMem.c` :** `[PROUVÉ : firmware/Exynos5420Pkg/Library/chagalllteLib/chagalllteMem.c:86-87, 426-431]` ne mappe que `0x14400000..0x144FFFFF` (`EXYNOS5420_FIMD1_BASE/SIZE`). Tout accès MMIO à `0x14500000` dans EDK2 provoquera un **Data Abort immédiat** tant que la région `0x14500000` (`0x10000`, `ARM_MEMORY_REGION_ATTRIBUTE_DEVICE`) n'y est pas ajoutée (`MAX_VIRTUAL_MEMORY_MAP_DESCRIPTORS = 24`, 19 slots utilisés actuellement → 5 slots libres).

---

## 2. Contrôleur MIPI DSIM1 Exynos 5420 (`0x14500000`)

Tous les offsets et bits ci-dessous proviennent du pilote Linux mainline `drivers/gpu/drm/bridge/samsung-dsim.c` (table `exynos_reg_ofs` pour Exynos 5410/5420/5422, et non `exynos5433_reg_ofs`). `[SOURCE : Linux drivers/gpu/drm/bridge/samsung-dsim.c]`

### 2.1 Registres `exynos_reg_ofs`

| Registre | Offset | Rôle |
|---|---|---|
| `DSIM_STATUS_REG` | `0x00` | État lien / PLL / horloge HS (`BIT31 = PLL_STABLE`, `BIT10 = TX_READY_HS_CLK`, `bits[3:0] = STOP_STATE_DAT`) |
| `DSIM_SWRST_REG` | `0x04` | Reset logiciel (ne pas déclencher sur un panneau déjà initialisé par S-Boot !) |
| `DSIM_CONFIG_REG` | `0x10` | Configuration (`BIT25 = VIDEO_MODE` ; `0` en Command Mode) |
| `DSIM_ESCMODE_REG` | `0x14` | Escape mode (`BIT7 = CMD_LPDT_LP`, `BIT6 = TX_LPDT_LP`, `BIT16 = FORCE_BTA`) |
| `DSIM_INTSRC_REG` | `0x2C` | Sources d'interruption (W1C : `BIT29 = SFR_FIFO_EMPTY`, `BIT28 = SFR_HDR_FIFO_EMPTY`, `BIT24 = FRAME_DONE`, `BIT18 = RX_DONE`) |
| `DSIM_PKTHDR_REG` | `0x34` | FIFO d'en-tête TX (`[7:0] = DI`, `[15:8] = DATA0 / WC_LSB`, `[23:16] = DATA1 / WC_MSB`) |
| `DSIM_PAYLOAD_REG` | `0x38` | FIFO de charge utile TX (mots 32 bits little-endian, écrit **avant** `DSIM_PKTHDR_REG`) |
| `DSIM_RXFIFO_REG` | `0x3C` | FIFO de réception RX (`[5:0] = DI`, `[23:8] = DATA0/DATA1` ou `WC` pour lecture longue) |
| `DSIM_FIFOCTRL_REG` | `0x44` | État des FIFOs (`BIT25 = RX_FULL`, `BIT24 = RX_EMPTY`, `BIT23 = SFR_HDR_FULL`, `BIT22 = SFR_HDR_EMPTY`, `BIT21 = SFR_PL_FULL`, `BIT20 = SFR_PL_EMPTY`, `BIT18 = I80_HDR_EMPTY`, `BIT16 = I80_PL_EMPTY`) |

### 2.2 Protocole d'envoi et de lecture DSIM1 (mode Command / HS déjà actif depuis S-Boot)

1. **Vérification préalable sans reset :** lire `DSIM_STATUS_REG (0x00)` et vérifier `BIT31` (`PLL_STABLE == 1`). Si la PLL D-PHY est éteinte, ne rien écrire et journaliser l'état.
2. **Synchronisation avec FIMD1 Command Mode (`TRIGCON 0x144201A4`) :** `[DÉDUIT : SimpleFbDxe.c:41-58 & samsung-dsim.c]`  
   Comme FIMD1 rafraîchit en mode I80 HW-Trigger sur le front TE du S6E3HA1 :
   - Sauvegarder `TRIGCON`, effacer `BIT3` (`HWTRGEN`) pour suspendre de nouveaux triggers I80,
   - Attendre `20 ms` (fin de trame en cours) et vérifier `(DSIM_FIFOCTRL_REG & (BIT18 | BIT16)) == (BIT18 | BIT16)` (`I80_HDR_EMPTY | I80_PL_EMPTY`) avec timeout borné.
3. **Règle d'or TX (`PAYLOAD` avant `PKTHDR`) :** `[SOURCE : samsung-dsim.c — samsung_dsim_send_to_fifo]`
   - **Short Write (1 ou 2 octets, `DI = 0x05` ou `0x15`) :** attendre `!(DSIM_FIFOCTRL_REG & BIT23)` (`!SFR_HDR_FULL`), puis écrire `PKTHDR = DI | (d0 << 8) | (d1 << 16)`.
   - **Long Write (`N >= 3` octets, `DI = 0x39`) :**
     1. Pour chaque mot de 4 octets du payload (bourré par `0` sur le dernier mot incomplet), attendre `!(DSIM_FIFOCTRL_REG & BIT21)` (`!SFR_PL_FULL`), puis écrire dans `DSIM_PAYLOAD_REG (0x38)`.
     2. Attendre `!(DSIM_FIFOCTRL_REG & BIT23)`, puis écrire `PKTHDR = 0x39 | ((len & 0xFF) << 8) | ((len >> 8) << 16)` dans `DSIM_PKTHDR_REG (0x34)`.
   - Attendre `DSIM_FIFOCTRL_REG & (BIT22 | BIT20)` (`SFR_HDR_EMPTY | SFR_PL_EMPTY`) avant la commande suivante.
4. **Restauration :** réécrire la valeur sauvegardée de `FIMD1_TRIGCON`.

---

## 3. Luminosité sur Samsung S6E3HA1 : fonctionnement réel et stratégie sûre

### 3.1 Pourquoi le DCS standard `0x51` ne marche pas ici
Sur les panneaux AMOLED Samsung de cette génération (`S6E3FA0`, `S6E3HA0`, `S6E3HA1`, `S6E3HA2`), le registre standard MIPI DCS `0x51` (`WRDISBV`) n'est pas utilisé pour le dimming normal `[SOURCE : Linux drivers/gpu/drm/panel/panel-samsung-s6e3ha2.c & noyau Samsung Exynos]`. La luminosité repose sur le **Smart Dimming** sous clé constructeur **`0xF0`** :

1. **Déverrouillage clé constructeur :** `0xF0, 0x5A, 0x5A` (Long Write 3 octets) `[SOURCE : panel-samsung-s6e3ha2.c]`.
2. **Courbe Gamma (`0xCA`, ~33–35 octets) :** ajustée par niveau de luminance à partir des offsets MTP lus à la sonde (`0xC8`).
3. **AID / AOR (`0xB2`, Automatic Image Dimming / AMOLED Off Ratio) :** règle directement le rapport cyclique d'extinction OLED par trame (c'est le levier principal qui baisse la luminosité sans toucher aux rails de tension).
4. **ELVSS (`0xB6`) et VINT (`0xF4`) :** tensions internes OLED par palier de candelas. **Ne jamais deviner ces octets** (risque électrique / défaut d'affichage).
5. **ACL (`0x55`) :** limiteur automatique de courant (`0x00` = OFF, `0x01..0x03` = seuils) ; couplé à la table gamma/ELVSS sur S6E3HA1.
6. **Latch / Update (`0xF7`) :** `0xF7, 0x03` → délai $\ge 100\text{ ns}$ (ex. `1 us`) → `0xF7, 0x00` `[SOURCE : panel-samsung-s6e3ha2.c]`.
7. **Verrouillage clé constructeur :** `0xF0, 0xA5, 0xA5`.

### 3.2 Point bloquant honnête : ne pas inventer les octets `0xB2` / `0xB6` / `0xCA` du S6E3HA1

Les sources publiques disponibles sur le web confirment l'architecture (`0xF0`, `0xB2`, `0xB6`, `0xCA`, `0x55`, `0xF7`) et donnent des octets précis pour des puces **voisines mais distinctes** :
- `S6E3HA2` (Note 4, `panel-samsung-s6e3ha2.c`) : `{0xB2, 0x03, 0x10}`, `{0xB6, 0x9C, 0x0A}`.
- `S6E3FA0` (GS4/Note3) : `{0xB2, 0x00, 0x06, 0x00, 0x06}` (4 paramètres AOR).
- `S6E3HA1` (`klimtwifi` SM-T700) : le fichier `s6e3ha1_param.h` / `s6e3ha1_mipi_lcd.c` du tarball Samsung n'est pas présent dans ce dépôt local et ses tables `SEQ_AOR_CONTROL` (`0xB2`) / `SEQ_GAMMA_UPDATE` (`0xF7`) / `ELVSS` (`0xB6`) ne sont pas publiées intégralement dans les extraits indexés.

**Conformément aux règles d'équipe (zéro supposition sur le matériel / revue croisée avant test) :** je fournis donc un code **en deux phases** dans [`2026-12-13-g3-dsim-brightness.c`](2026-12-13-g3-dsim-brightness.c) :

- **Phase A (lecture seule, activée par défaut `PANEL_APPLY_DIMMING_40PCT = 0`) :**
  - Valide l'accès MMIO `DSIM1 (0x14500000)` (après ajout dans `chagalllteMem.c`).
  - Lit `RDDID (0x04)`, `RDDPM (0x0A)`, puis sous clé `0xF0 0x5A 0x5A` **relit la longueur et les octets courants** de `0xB2` (AID/AOR), `0xB6` (ELVSS) et `0x55` (ACL) programmés par S-Boot !
  - **Succès attendu en log USB/DiagSeq :** `DSIM1 status=0x...` (`BIT31=1`), `RDDID=...`, `B2=...` (on voit immédiatement la longueur exacte et les octets 100 % de S-Boot sur cette dalle réelle).
  - **Échec attendu :** `PLL_STABLE=0`, timeout FIFO (`I80` ou `SFR`), ou `RX_EMPTY` sur `DsimDcsRead` (S-Boot peut laisser le panneau en mode HS sans BTA ; le log indiquera l'étape exacte).

- **Phase B (niveau fixe ~40 %, ~143–150 cd/m², derrière `#define PANEL_APPLY_DIMMING_40PCT 1`) :**
  - Une fois que Claude a relevé dans les sources Samsung `klimtwifi` (ou via le dump Phase A) les octets exacts de `0xB2` (ex. table `aor_tbl` pour `143` / `150` cd/m², ~40 % de la plage 0–350 cd/m²) et de `0xF7` (`0x03` / `0x00` ou 1 octet selon `s6e3ha1_param.h`), et qu'ils ont été **signés dans `REVUES.md`**, on active `PANEL_APPLY_DIMMING_40PCT = 1` dans `SimpleFbDxe` :
    1. `0xF0, 0x5A, 0x5A`
    2. `0xB2, <octets S6E3HA1 ~143-150 cd/m²>` *(sans toucher `0xB6` ELVSS au premier essai pour rester électriquement neutre, puis ajout de `0xB6`/`0xCA` si besoin)*
    3. `0xF7, 0x03` → `MicroSecondDelay(1)` → `0xF7, 0x00`
    4. `0xF0, 0xA5, 0xA5`
  - **Retour arrière immédiat :** reflasher `v6I` sur `RECOVERY` (ou repasser `PANEL_APPLY_DIMMING_40PCT` à `0`).

---

## 4. Architecture KMDOD Windows RT 8.1 (suite G3 après réglage firmware)

1. **Pilote WDDM Display-Only (KMDOD) pour `ACPI\EXYN5010` :**
   - `DxgkDdiStartDevice` mappe `FIMD1 (0x14400000)` + `DSIM1 (0x14500000)` (à déclarer dans `Dsdt.asl` sous `DISP`) et le framebuffer `0x67000000`.
   - **Luminosité Windows (`0..100 %`) :** implémenter `GUID_DEVINTERFACE_MONITOR_BRIGHTNESS` / `DXGK_BRIGHTNESS_INTERFACE` (`GetPossibleBrightness`, `SetBrightness`, `GetBrightness`) mappant 11–20 paliers `0xB2` (+ `0xCA`/`0xB6`/`0xF7`) sur `DSIM1`.
   - **Rotation paysage (`2560×1600`) :** soit via `DxgkDdiPresentDisplayOnly` (`DXGK_PRESENTDISPLAYONLY_FLAGS.Rotate` — rotation CPU optimisée NEON vers `0x67000000`, simple et sans reconfigurer FIMD1), soit en annonçant un mode `2560×1600` tout en conservant `1600×2560` physique côté FIMD1.
2. **Résolution de rendu plus basse (question de `PROMPT-GEMINI.md`) :**
   - **[DÉDUIT : Exynos 5420 User Manual / Linux `exynos_drm_fimd.c`]** FIMD1 seul (fenêtre DMA `WIN0`) **ne possède pas de scaler plein écran matériel** pour étirer du `800×1280` vers `1600×2560` sur panneau Command Mode (`S6E3HA1` attend exactement `1600×2560` pixels en GRAM, sauf fenêtre partielle `0x2A/0x2B` non étirée).
   - Le seul bloc matériel Exynos 5420 capable de mise à l'échelle matérielle est le **G-Scaler (GSC0..3, `0x13E00000`)** en mode mem-to-mem vers le framebuffer `0x67000000` dans `PresentDisplayOnly`. En pratique, avec les **4 cœurs A15 maintenant stables en v6I**, la rotation/copie NEON en `PresentDisplayOnly` sur 4 threads sera nettement plus simple à écrire qu'un pilote GSC complet.
