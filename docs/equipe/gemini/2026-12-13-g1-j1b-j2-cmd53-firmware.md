# G1 — J1b (correctif CMD53) et préparation J2 (blobs Android + upload firmware/NVRAM)

**Auteur :** Gemini  
**Date :** 2026-12-13  
**Suite de :** [2026-12-13-g1-plan-wifi-bcm4354.md](2026-12-13-g1-plan-wifi-bcm4354.md) et résultat terrain J1 (`CMD52 ChipID=0x4354 rev=1 cc=0x17214354`, `CMD53 err=0xc000009c rint=0x0000000c id=0x00000000`).

---

## 1. J1b — Diagnostic exact du `CMD53` (`RINTSTS=0x0C`, `IDSTS=0x00`) et correctifs

### 1.1 Décodage de l'échec observé
- **`0xC000009C`** = `STATUS_DEVICE_DATA_ERROR` (`dwmmc_sdio.c:509`, car `!DmaDone` malgré `RINTSTS_DTO`).
- **`RINTSTS = 0x0000000C`** = `BIT2 (CMD_DONE) | BIT3 (DTO, Data Transfer Over)` avec **zéro bit d'erreur** (`RCRC=0, DCRC=0, RTO=0, DRTO=0, EBE=0, SBE=0, HLE=0`) `[PROUVÉ : log terrain Claude + dwmmc_sdio.c]`.
- **`IDSTS = 0x00000000`** = l'IDMAC n'a signalé ni `RI (BIT1)` ni `FBE/DU/CES` (`Des0` est resté avec `DES0_OWN=1`).

### 1.2 Pourquoi le BCM4354 a envoyé les 4 octets, le contrôleur a reçu `DTO`, mais l'IDMAC n'a rien écrit en RAM
Comparaison directe avec `firmware/Exynos5420Pkg/Drivers/DwMmcHcDxe/DwMmcHcDxe.c:543-566` `[PROUVÉ]` :

1. **Seuil `DWMMC_FIFOTH` bloquant (cause n°1) :**  
   Dans le J1 initial (`dwmmc_sdio.c:236`), `DWMMC_FIFOTH` valait `0x203F0040`, soit **`MSIZE=8` et `RX_WMARK = 0x3F = 63` (64 mots = 256 octets)**. Or CMD53 n'a demandé que **4 octets (1 seul mot)** ! L'IDMAC attendait le watermark RX de 64 mots avant de déclencher une rafale vers la DRAM, alors que le FIFO ne contenait qu'un mot et que `DTO` était déjà levé.  
   Preuve dans `DwMmcHcDxe.c:551-559` : pour tout transfert `< 512` octets, UEFI programme obligatoirement `MSIZE = 0 (1 mot)` et `RX_WMARK = 0 (1 mot)`.
2. **Ordre `PLDMND` vs `CMD` et `IDINTEN` :**  
   - `DwMmcHcDxe.c:546, 565` écrit `PLDMND = 1` **avant** `CMD` (ou après avoir activé `BMOD_DE`), et le J1 initial laissait `IDINTEN = 0` (sur certaines révisions Synopsys DWMMC, les bits `IDSTS_RI/TI` sont masqués si `IDINTEN` est à 0).
3. **Barrière mémoire et `volatile` (`_CCA=0`) :**  
   Le pool est bien alloué en `MmNonCached` (`dwmmc_sdio.c:192`), mais les pointeurs `DmaDesc`/`DmaBuf` n'étaient pas `volatile` et il manquait un `dsb` ARMv7 avant `DBADDR`/`PLDMND` et avant lecture de `DmaBuf`.

### 1.3 Ce qui a été corrigé dans `drivers/bcmwifi/dwmmc_sdio.{h,c}` et `bcmwifi.c`
*(Rappel : les deux corrections de Claude dans `bcmwifi.c` — `S2MPS11_REG_RTC_CTRL = 0x0Bu` et le délai de 20 s — sont strictement conservées.)*

1. **Nouveau `DwSdioCmd53Pio`** (`dwmmc_sdio.c`) : lit/écrit directement via le registre FIFO `+0x200` (`DWMMC_FIFO_BASE`, `STATUS_FIFO_COUNT` bits `[29:17]`) pour les petits transferts (`<= 64` octets), sans IDMAC (`CTRL_USE_IDMAC=0`, `FIFOTH = MSIZE 0 / RX_WMARK 0`). C'est plus rapide et plus sûr pour les accès registres 4 octets du backplane (`F1@0x08000`).
2. **Nouveau `DwSdioCmd53Dma`** (`dwmmc_sdio.c`) : IDMAC complet (octet ou multi-bloc jusqu'à **64 Kio**, 16 descripteurs chaînés de 4 Kio + 1 page descripteurs = 17 pages `MmNonCached`, `volatile` + `dsb`, `DWMMC_FIFOTH_SMALL` si `< 512` octets, `IDINTEN` activé, `PLDMND` avant `CMD`), prêt directement pour le téléchargement du firmware en J2 !
3. **Test triple dans `bcmwifi.c` (Étape 6) :**
   - `DwSdioCmd53Read4` (PIO 4 octets à `0x08000`) → `Cmd53PioReg`
   - `DwSdioCmd53Dma` (IDMAC 4 octets à `0x08000`) → `Cmd53Dma4Reg`
   - `DwSdioCmd53Dma` (IDMAC 64 octets à `0x08000`) → `Cmd53Dma64Reg`
4. **Compilation locale vérifiée :** `./build-driver.sh bcmwifi bcmwifi/bcmwifi.c bcmwifi/dwmmc_sdio.c` → **0 erreur, 0 warning** (`bcmwifi/build/` supprimé ensuite).

### 1.4 Log USB attendu en J1b
- **Succès complet (`J1b PASS`) :**
  ```
  bcmwifi: J1b PASS ChipID=0x4354 rev=1 cc=0x17214354 (PIO=0x17214354 DMA4=0x17214354 DMA64=0x17214354)
  ```
- **Échecs discriminants :**
  - Si `PIO=0x17214354` mais `DMA4` échoue (`des0=0x8000000c` = `OWN` toujours à 1) : vérifier `IDSTS` (`FBE` / `DU` / adresse physique `DmaDescPhys`).
  - Si `DMA4` et `DMA64` réussissent tous deux : le canal IDMAC 64 Kio pour le téléchargement firmware J2 est validé du premier coup !

---

## 2. J2 — Extraction firmware + NVRAM depuis l'Android de tao (KitKat Samsung)

Le BCM4354 détecté sur ta tablette a répondu **`ChipID = 0x4354 rev = 1`** (`cc=0x17214354`, `funcs=3` : F0 + F1 backplane + F2 data + F3 BT/unused). `[PROUVÉ : log terrain Claude]`  
**Attention critique (`docs/49:26`) :** la tablette tourne sous une ROM KitKat de SM-T805 (`chagalllte`), mais le matériel physique est un **SM-T700 (`klimtwifi`)**. Il faut donc relever **ce que `bcmdhd` charge réellement sous Android** en ce moment via `adb` :

### 2.1 Commandes `adb` à exécuter (lecture seule)
```sh
adb shell ls -la /system/etc/wifi/
adb shell "su -c 'cat /data/.cid.info; echo; ls -la /data/.cid.info /efs/wifi/.mac.info'"
adb shell "su -c 'dmesg | grep -iE \"bcmdhd|dhd|nvram|fw_path|4354|cid|mac\"'"
adb shell "getprop wlan.driver.status; ls -la /vendor/firmware/ 2>/dev/null"
```

### 2.2 Noms exacts à chercher sur une ROM Samsung KitKat `klimtwifi` / `chagalllte`
Dans `/system/etc/wifi/`, Samsung livre plusieurs variantes selon le module soudé (Murata vs SEMCO) et la révision silicium (`b0` vs `b1` — ici `rev = 1` = **B1** !) `[SOURCE : Android Samsung klimtwifi / chagalllte]`:

1. **Firmware station (à prendre impérativement en mode STA, jamais `_mfg` ni `_apsta`) :**
   - Prioritaire : `bcmdhd_sta.bin` (ou **`bcmdhd_sta.bin_b1`** / `bcmdhd_sta.bin_b0` si versionnés par révision — pour `rev=1`, privilégier `_b1` s'il existe, sinon `bcmdhd_sta.bin` sans suffixe ; vérifier lequel est ouvert dans `dmesg` Android).
2. **NVRAM calibration (`nvram_net.txt`) :**
   - `/system/etc/wifi/nvram_net.txt` (souvent utilisé par défaut si `/data/.cid.info` est absent), **OU** selon le contenu de `/data/.cid.info` (`murata` / `semco` / `semco3rd` / `semcosh`) :
     - `nvram_net.txt_murata` (ou `_murata_b1`)
     - `nvram_net.txt_semco` / `nvram_net.txt_semco3rd` / `nvram_net.txt_semcosh`
   - *Note MAC :* `/efs/wifi/.mac.info` contient l'adresse MAC réelle du SM-T700 (ne jamais la publier ; la NVRAM peut aussi contenir `macaddr=xx:xx:xx:xx:xx:xx` ou être surchargée au moment du chargement).
3. **Emplacement cible sur la microSD Windows RT (jamais dans le dépôt Git) :**
   - `\Windows\System32\drivers\bcmwifi\bcmdhd_sta.bin`
   - `\Windows\System32\drivers\bcmwifi\nvram_net.txt`  
   *(Ouverts côté noyau via `ZwCreateFile` avec `\SystemRoot\System32\drivers\bcmwifi\...` à `PASSIVE_LEVEL`, jamais en chemin absolu `C:\` qui change selon la lettre.)*

---

## 3. Séquence technique J2 (dès que J1b passe et que tu confirmes les noms de blobs)

1. **Passage bus 4-bit + haute vitesse :** `CCCR 0x07 = 0x02` (`4-bit`), `DwSdioSetBusWidth(4)`, test `CCCR 0x13` High-Speed, montée horloge `25 MHz` puis `41,6 MHz` (CPLL / 4 / 2), re-lecture `ChipID` en validation.
2. **Énumération EROM / cœurs (`brcmf_chip_setup`) :** lire le pointeur EROM à `0x180000FC` (ChipCommon `+0xFC`) pour trouver la base exacte du cœur **ARM CR4** (`0x83E` = ARM CR4 sur BCM4354 `rev=1`), sa **RAM (`TCM`, typiquement base `0x180000`, taille ~768 Kio = `0xC0000`)**, et le cœur **SDIO (`0x829`)**.
3. **Reset CR4 + upload Firmware & NVRAM (`brcmf_sdio_download_firmware`) :**
   - Arrêter le cœur ARM CR4 (bits `AI_RESET` / `SICF_CPUHALT`), lire les 4 premiers octets du firmware (`ResetVec` pour CR4), écrire tout `bcmdhd_sta.bin` par paquets `CMD53` (mode bloc 512 octets, `IDMAC`) à `RAM_BASE`.
   - Convertir `nvram_net.txt` au format Broadcom RAM (lignes `cle=val\0`, suppression commentaires `#`, padding sur 4 octets, puis mot 32 bits `((~nwords) << 16) | nwords` à la fin) et l'écrire tout en haut de la RAM (`RAM_BASE + RAM_SIZE - nvram_len`).
   - Sur ARM CR4 (`brcmfmac`), écrire le vecteur d'amorçage (`ResetVec`) à l'adresse `0x00000000` (TCM) et relâcher `CPUHALT`.
4. **Démarrage F2 & « ready » :**
   - Demander `HT clock` (`CHIPCLKCSR = SBSDIO_FORCE_HT = 0x10`, attendre `HT_AVAIL = 0x80`).
   - Activer Fonction 2 (`CCCR IOEx |= 0x04`, attendre `IORx & 0x04`).
   - Lire la structure `sdpcm_shared` (pointeur en haut de RAM `- 4` octets) + premier message SDPCM F2 → **J2 PASS**.
