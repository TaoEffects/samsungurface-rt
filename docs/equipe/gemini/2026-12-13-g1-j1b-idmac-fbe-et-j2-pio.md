# G1 — Analyse J1b (`IDSTS FBE 0x00000a04` / `0x00002a10`) & J2 complet en PIO

**Date :** 13 décembre 2026  
**Auteur :** Gemini  
**Contexte :** Sur la tablette (`boot-20261213-172646`), `CMD53 PIO` lit exactement `ChipID=0x4354 rev=1` (`cc=0x17214354`), mais `IDMAC` échoue sur `DMA4` et `DMA64` avec **FBE (Fatal Bus Error)**.

---

## 1. Décodage exact des registres J1b (`[PROUVÉ : boot-20261213-172646]`)

Valeurs relevées dans [`drivers/bcmwifi/bcmwifi.c#L915-L953`](../../../drivers/bcmwifi/bcmwifi.c#L915-L953) :

| Essai | Registres lus sur la tablette | Décodage Synopsys DesignWare MMC (`2.40a+`) `[SOURCE]` |
|---|---|---|
| **PIO 4 B** | `St=0`, `ChipIdPio=0x17214354` | **`[PROUVÉ]` Succès complet.** L'horloge `sclk_mmc1`, le FIFO `+0x200` et le protocole CMD53 sur la BCM4354 fonctionnent. |
| **DMA4 (4 B)** | `rint=0x2c`<br>`id=0x00000a04`<br>`des0=0x8000000c`<br>`sts=0x0001a906` | - `RINTSTS 0x2c` = `CMD_DONE (0x04) \| DTO (0x08) \| RXDR (0x20)` : la BCM4354 a envoyé les 4 octets, reçus dans le FIFO.<br>- `STATUS 0x0001a906` : `FIFO_COUNT = 0`, `FIFO_EMPTY = 1`? Non : bits `[29:17]` = `0`, bit `9` = `0` (data non busy), bit `2` = `1` (`FIFO_EMPTY`), bit `1` = `1` (`FIFO_TX_WMARK`). En réalité `des0=0x8000000c` = `OWN (bit 31) \| FD (bit 3) \| LD (bit 2)`.<br>- **`IDSTS 0x00000a04`** :<br>  - Bit 2 (`0x004`) = **`FBE` (Fatal Bus Error)**<br>  - Bit 9 (`0x200`) = `AIS` (Abnormal Interrupt Summary)<br>  - Bits `[12:10]` = **`EB = 0b010` (`0x800`) = Host Abort received during reception (écriture DMA ou lecture descripteur ? `[SOURCE : Synopsys DW_MMC databook]` : `EB=010` = AXI/AHB bus error lors du transfert IDMAC)**<br>  - Bits `[16:13]` = `FSM = 0` (`DMA_IDLE`, IDMAC stoppé sur FBE). |
| **DMA64 (64 B)** | `id=0x00002a10`<br>`des0=0x8000000c` | - Bit 4 (`0x010`) = `DU` (Descriptor Unavailable), Bit 9 = `AIS`, **`EB = 0b010` (`0x800`)**, `FSM = 1` (`0x2000`, `DMA_SUSPEND`).<br>- L'IDMAC hérite du bus abort (`EB=010`) et s'arrête sans libérer `DES0.OWN` (`0x8000000c`). |

---

## 2. Cause racine la plus probable de l'IDMAC `FBE` sur `dw_mmc1` (`0x12210000`)

### Cause n°1 (`[SOURCE / DÉDUIT]`, très probable) : Bloc **SMU (`eMMCP Security Management Unit` à `+0x1200`)** présent sur `dw_mmc1` ET non mappé / non mis en bypass

1. Sur Exynos 5420 (`arch/arm/boot/dts/samsung/exynos5420.dtsi` et `drivers/mmc/host/dw_mmc-exynos.c`) `[SOURCE]` :
   - **`dw_mmc0` (`0x12200000`)** et **`dw_mmc1` (`0x12210000`)** sont des contrôleurs avec **SMU** (`compatible = "samsung,exynos5420-dw-mshc-smu"`), contrairement à `dw_mmc2` (`0x12220000`, microSD `exynossd`) qui n'a **pas** de SMU.
   - Le SMU se trouve à l'offset **`+0x1200`** (`DWMMC_MPSBEGIN0 = 0x1200`, `DWMMC_MPSEND0 = 0x1204`, `DWMMC_MPSCTRL0 = 0x120C`).
   - Dans [`DwMmcHcDxe.c#L756-L763`](../../../firmware/Exynos5420Pkg/Drivers/DwMmcHcDxe/DwMmcHcDxe.c#L756-L763), le firmware configure le SMU en bypass **uniquement sur `dw_mmc0`** :
     ```c
     MmioWrite32 (Base + 0x1200, 0);          // MPSBEGIN0 = 0
     MmioWrite32 (Base + 0x1204, 0xFFFFFFFF); // MPSEND0   = 0xFFFFFFFF
     MmioWrite32 (Base + 0x120C, 0xF1);       // MPSCTRL0  = NS_RD | NS_WR | SEC_RD | SEC_WR | VALID
     ```
2. **Pourquoi S-Boot n'aide pas ici :** S-Boot démarre l'eMMC (`dw_mmc0`) et laisse les contrôleurs inutilisés à zéro, mais **S-Boot ne touche jamais au Wi-Fi `dw_mmc1`**. En sortant du reset hardware, `MPSCTRL0` de `dw_mmc1` vaut `0` (ou une plage vide), ce qui fait **rejeter par le SMU toute requête maître DMA/IDMAC (`FBE` + `EB=010`)**, alors que **les accès esclaves CPU PIO au FIFO `+0x200` contournent le moteur DMA et réussissent** — exactement ce qu'on observe sur la tablette !
3. **Et pourquoi la fenêtre ACPI était trop courte :** [`Dsdt.asl#L212`](../../../firmware/Exynos5420Pkg/AcpiTables/Dsdt.asl#L212) ne donne à `EXYN5009` (`WLAN`) qu'une fenêtre `Memory32Fixed(0x12210000, 0x1000)`, donc la page `+0x1000..+0x1FFF` contenant `+0x1200` n'était pas mappée dans `bcmwifi.c`.

### Causes secondaires à vérifier par log dans le même essai (**J1c**)
- **Adresse physique `DmaDescPhys` / `DmaBufPhys` :** `MmAllocateContiguousMemorySpecifyCache(..., High=0xFFFFFFFF)` retourne une adresse physique sous 4 Gio, mais nous ne l'avions pas imprimée dans le log J1b ; l'imprimer vérifie qu'elle est dans la DRAM normale (`0x20000000..0xDF9FFFFF`) et alignée sur 4 Ko.
- **Registre matériel `HCON (+0x70)` & `VERID (+0x6C)` :** permet de confirmer les bits DMA/bus width câblés sur `dw_mmc1` (32 bits vs 64 bits, nombre de bits d'adresse).
- **Verrouillage TrustZone éventuel sur `dw_mmc1` SMU :** si `MPSCTRL0` relit `0x00000000` après écriture `0xF1` (verrouillé non-secure par TZPC sur ch1), ou si un contrôleur `SYSMMU` protège `dw_mmc1`, l'IDMAC restera bloqué côté bus sous Windows sans appel SMC — et le **mode PIO** devient alors la voie royale.

---

## 3. Décision pragmatique : Bypass SMU diagnostique (J1c) + **J2 complet en PIO dès maintenant**

Même sans IDMAC, **le PIO via FIFO `+0x200` est déjà prouvé fonctionnel à 100 % sur la tablette** (`ChipID = 0x17214354`).
- Taille de `brcmfmac4354-sdio.bin` ≈ 450–600 Kio ; à 25 MHz SDIO 4 bits (≈ 12,5 Mo/s théorique), le téléversement en mode multi-bloc PIO (`32 x 64 B = 2048 B` par `CMD53`) prend **moins de 100 ms** au chargement du pilote (une seule fois au démarrage).
- Nous implémentons donc dans `drivers/bcmwifi/` :
  1. **J1c (diagnostic + essai SMU sans risque) :** mappage de `0x12211000` (`PAGE_SIZE`) par `MmMapIoSpace` dans `bcmwifi.c`, lecture avant/après de `MPSBEGIN0/MPSEND0/MPSCTRL0` avec essai `0 / 0xFFFFFFFF / 0xF1`, plus log de `VERID`, `HCON`, `DmaDescPhys`, `DmaBufPhys` et conservation des sondes `PIO`, `DMA4`, `DMA64`.
  2. **J2 complet en PIO (`DwSdioCmd53PioEx`) :** totalement indépendant du succès ou de l'échec de l'IDMAC !

### Détail de la séquence J2 implémentée en PIO (`drivers/bcmwifi/`)

1. **Correction des bits `CHIPCLKCSR` (`bcm4354_j1.h`) `[SOURCE : brcmfmac/sdio.h]` :**
   - `SBSDIO_FORCE_ALP = 0x01`, `SBSDIO_FORCE_HT = 0x02`, `SBSDIO_ALP_AVAIL_REQ = 0x08`, `SBSDIO_HT_AVAIL_REQ = 0x10`, `SBSDIO_FORCE_HW_CLKREQ_OFF = 0x20`, `SBSDIO_ALP_AVAIL = 0x40`, `SBSDIO_HT_AVAIL = 0x80`. *(Note : en J1, `0x08 | 0x10` valait `ALP_AVAIL_REQ | HT_AVAIL_REQ`, ce qui explique `CSR=0xd8` = `0x80|0x40|0x10|0x08` ! Désormais les macros nomment exactement chaque bit.)*
2. **Scan EROM DMP (`CC_EROMPTR @ 0x180000FC`) `[SOURCE : brcmfmac/chip.c]` :**
   - Découverte dynamique des cœurs `ARM_CR4 (0x83E)`, `SDIO_DEV (0x829)` et `802.11 / D11 (0x812)` (base registre + base wrapper AXI), puis lecture des banques TCM via `ARMCR4_CAP (+0x04)`, `ARMCR4_BANKIDX (+0x40)`, `ARMCR4_BANKINFO (+0x44)` → `RamBase = 0x00180000`, `RamSize` (calculé dynamiquement, repli `0x000C0000` = 768 Kio si nul).
3. **Chargement des blobs depuis Windows (`ZwCreateFile` / `ZwReadFile`) :**
   - Firmware : `\SystemRoot\System32\drivers\bcmwifi\brcmfmac4354-sdio.bin`
   - NVRAM : `\SystemRoot\System32\drivers\bcmwifi\nvram_net.txt`
   - Si les fichiers ne sont pas encore copiés dans `\System32\drivers\bcmwifi\`, J2 logue `J2 skipped (blobs not present...)` et s'arrête proprement après J1c.
   - Nettoyage NVRAM (`brcmf_fw_nvram_strip`) : suppression des commentaires `#`, `\r`, lignes vides, remplacement `\n -> \0`, terminaison double `\0`, alignement à 4 octets, ajout du token LE `( (~words) << 16 ) | (words & 0xFFFF)`.
4. **Configuration bus SDIO 4 bits + 25 MHz + horloge HT :**
   - `CCCR BUS_IF (0x07)` = `0x02` (4 bits) + `DwSdioSetBusWidth(4)`.
   - `DwSdioSetClock(25000000)` (SDR 25 MHz — sans besoin de réglage de phase DDR/HS50).
   - `F1 BlkSize = 64` (`0x110..0x111`), `F2 BlkSize = 512` (`0x210..0x211`), `SBSDIO_FUNC1_SDIOPULLUP (0x1000F) = 0`.
   - Demande HT : `CHIPCLKCSR = SBSDIO_FORCE_ALP | SBSDIO_HT_AVAIL_REQ`, attente `SBSDIO_HT_AVAIL (0x80)`.
5. **Téléversement Firmware + NVRAM et démarrage du cœur ARM CR4 `[SOURCE : brcmfmac/chip.c & sdio.c]` :**
   - `brcmf_chip_cr4_set_passive` : reset + halt CR4 (`BCMA_IOCTL = CPUHALT` puis `BCMA_RESET_CTL = 0`) et désactivation du cœur D11.
   - Écriture de `brcmfmac4354-sdio.bin` à `0x00180000` par paquets PIO de 2048 octets (`32 x 64 B` en `CMD53 BlockMode=1`, toujours à l'intérieur d'une même fenêtre backplane 32 Kio), **vérification par relecture des 64 premiers octets**.
   - Écriture de la NVRAM formatée + token à `RamBase + RamSize - NvramTotalLen`, **vérification par relecture des 4 octets de token**.
   - `brcmf_sdio_buscore_activate` : acquittement `SDIO_DEV + 0x20 (intstatus) = 0xFFFFFFFF`, écriture du vecteur de reset `RstVec` (4 premiers octets LE du firmware) à l'adresse backplane `0x00000000` via PIO, puis relâchement de CR4 (`CPUHALT -> 0`).
6. **Activation Function 2 et lecture de `sdpcm_shared` :**
   - `CCCR IOEx (0x02) = F1 | F2 (0x06)`, attente `IORx & 0x04` (2 s max).
   - Lecture du dernier mot TCM (`RamBase + RamSize - 4`) → `ShAddr` (doit être dans `[0x00180000, 0x00180000 + RamSize)`), puis lecture des 36 octets de `sdpcm_shared` (`Flags`, `TrapAddr`, `AssertExpAddr`, `ConsoleAddr`, `MsgTraceAddr`, `BrConsoleAddr`).

---

## 4. Journaux USB attendus sur la tablette

### Cas A — Bypass SMU réussit + J2 réussit (avec blobs dans `System32\drivers\bcmwifi\`)
```text
bcmwifi: dw_mmc1 VERID=0x........ HCON=0x........ DmaDesc=0x........ DmaBuf=0x........
bcmwifi: SMU pre begin=0x00000000 end=0x00000000 ctrl=0x00000000 -> post ctrl=0x000000f1
...
bcmwifi: J1b PASS ChipID=0x4354 rev=1 cc=0x17214354 (PIO=0x17214354 DMA4=0x17214354 DMA64=0x17214354)
bcmwifi: J2 EROM CR4=0x18002000/0x18102000 SDIO=0x18001000/0x18101000 D11=0x18003000/0x18103000 Ram=0x180000/0xc0000
bcmwifi: J2 FW loaded 5xxxxx B OK (hdr verify OK), NVRAM 2xxx B OK (token 0x........)
bcmwifi: J2 CR4 booted (RstVec=0x........), F2 ready (IORx=0x06)
bcmwifi: J2 PASS shaddr=0x0023.... flags=0x0000000. trap=0x00000000 console=0x........
```

### Cas B — SMU bloqué en lecture seule (`ctrl=0x00000000`) mais **J2 PIO réussit**
```text
bcmwifi: SMU pre ... -> post ctrl=0x00000000
bcmwifi: J1b PARTIAL ChipID=0x4354 ... (PIO=0/17214354 DMA4=c000009c/00000000 DMA64=...)
bcmwifi: J2 PASS shaddr=0x0023.... flags=0x0000000. trap=0x00000000 console=0x........
```
→ Confirme que J2/J3/J4 peuvent avancer en **PIO** pendant qu'on analyse si TZPC verrouille `dw_mmc1`.

### Cas C — Échec J2 (ex. erreur de vérification FW, F2 timeout, ou `trap != 0`)
- `J2 FW loaded ...` suivi de `FW verify mismatch` : problème alignement fenêtre `SBADDR` ou transfert bloc PIO → vérifier `CTYPE` 4-bit ou repasser temporairement en 1-bit pour test.
- `F2 IORx timeout (0x02)` ou `trap != 0` : firmware non démarré ou NVRAM rejetée par la puce (vérifier logs `RstVec`, `ShAddr`, `Flags`).
