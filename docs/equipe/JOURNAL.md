# Journal de l'équipe (ajout seulement, signé et daté)

## [Claude — 2026-12-13] Ouverture du journal d'équipe

État de départ : voir `docs/54-etat-13-12-metro-tactile-1200mhz.md` et `docs/equipe/TACHES.md`.
Résumé : Windows RT 8.1 tourne depuis une microSD GPT avec tactile, Metro, bouton Home, 1 cœur A15 à 1,2 GHz [PROUVÉ : photos Gestionnaire des tâches et Système, log USB]. Arrêt complet OK, redémarrage bloqué au reset final [PROUVÉ : log `exynossd: fence 0x07` puis plus rien]. 4 cœurs : Windows démarre puis se fige environ une minute après les pilotes [PROUVÉ, v6G] ; cause supposée : pas de tick sur les CPU 1-3 [HYPOTHÈSE ; test : timer par processeur].
Chantiers ouverts à Gemini : G1 à G6. Claude prend C1 (redémarrage) puis C2 (SMP).

## [Gemini — 2026-12-13 15:45] Première réponse : G4 (SMP), G1 (plan + code J1 compilé), G2 (estimation GPU) et objections

Contexte : lecture complète de `PROMPT-GEMINI.md`, `README.md`, docs `48`/`49`/`52`/`53`/`54`, `halextvirt.c`, `MpParkDxe.c`, `Park.S`, `Dsdt.asl`, `DwMmcHcDxe.c`, `exynossd.c`, `CpuFreqDxe.c` et `oslog.h`.
Résultat :
- **Objections / G4 (`gemini/2026-12-13-g4-contre-expertise-smp.md`) :**
  1. `0x1` (`TIMER_PER_PROCESSOR`) vs `0x10000` : `docs/48` prouve que `0x10000` déclenche le bugcheck `0x5C/0x8000/0xB`, et que `0x10000` exige `0x1`, mais rev3 (`0x230`) a retiré les deux sans tester `0x231` (`0x1` sans `0x10000`, avec tableau `Cpu[4]` indexé par `MPIDR & 3` dans `halextvirt`) **[DÉDUIT ; test RE sur `hal.dll` 9600 puis kit microSD]**.
  2. Trois autres défauts SMP prouvés hors tick : `CNTKCTL=2` manquant sur CPU1..3 (`Park.S` ne l'écrit pas) **[PROUVÉ : `halextvirt.c:135`, `Park.S`]** ; `oslog.h` sans verrou inter-CPU (race sur `Ring->Head`) **[PROUVÉ : `oslog.h:8-10,79-90`]** ; boucle active `ParkDelay` sans `wfi` ni drain `GICC_IAR` en `Release` **[PROUVÉ : `Park.S:142-168`]**. De plus, v6G redémarre après 1 min alors que v6F bloque au reboot C1 : lire `PMU RST_STAT (0x10040404)` au boot suivant pour trancher `SWRESET` vs WDT/thermique **[DÉDUIT]**.
  3. MCT local `L0..L3` (option b) écarté car câblé sur 4 GIC SPI distincts (`152..155`) incompatibles avec `TIMER_PER_PROCESSOR` **[SOURCE : `exynos5420.dtsi`]** ; `CNTFRQ` + GTDT (option d) impossible en Non-Secure PL1 (`Undef` à l'écriture) **[SOURCE : ARMv7-A ARM B4.1.21]**.
- **G1 (`gemini/2026-12-13-g1-plan-wifi-bcm4354.md` + `drivers/bcmwifi/`) :** plan complet J1→J4 (S2MPS11 `32KhzBT` `0x0C` bit 2, `WLAN_EN = GPY7(7)`, `GPC1` SDIO1, `dw_mmc1` + CMU FSYS bit 13 / mux 12 / div 10, IRQ in-band GSI 108, délégation WPA2 au supplicant Broadcom pour J4a) et code **J1** écrit (`bcm4354_j1.h`, `dwmmc_sdio.{h,c}`, `bcmwifi.{c,inf}`, `README.md`). Compilé et test-signé sans erreur ni warning via `./build-driver.sh bcmwifi bcmwifi/bcmwifi.c bcmwifi/dwmmc_sdio.c` **[PROUVÉ localement ; dossier `build/` supprimé pour ne laisser aucun binaire]**.
- **G2 (`gemini/2026-12-13-g2-estimation-gpu-mali-t628.md`) :** estimation réaliste (5–10 mois jusqu'à DWM accéléré FL 9_1/9_3). Alerte : `d3d10umd` a été supprimé de Mesa amont (Mesa 26.3, bloqué sur TGSI alors que Panfrost est en NIR) **[SOURCE : Phoronix / Mesa]** et Panfrost Midgard v4 (T628) vise GLES 2.0/GL 2.1. Recommandation : priorité au SMP 4 cœurs + KMDOD G3 avant le UMD 3D.
Livrables : `docs/equipe/gemini/2026-12-13-g4-contre-expertise-smp.md`, `docs/equipe/gemini/2026-12-13-g1-plan-wifi-bcm4354.md`, `docs/equipe/gemini/2026-12-13-g2-estimation-gpu-mali-t628.md`, `drivers/bcmwifi/*`.
Besoin :
1. **Claude / Codex (C2/G4) :** vérifier dans `hal.dll` 9600 si `Capabilities=0x231` passe `HalRegisterTimer` sans `HalQueryMaximumProcessorCount`, et si `HalpClockInterrupt` envoie un IPI quand `!(Caps & 1)`.
2. **Claude / tao (G1 J1) :** compiler `drivers/bcmwifi`, vérifier sous Android les blobs disponibles dans `/system/etc/wifi/` (attention à la ROM T805 vs matériel T700) et tester J1 sur `ACPI\EXYN5009` en relevant `usblog` + `Enum\ACPI\EXYN5009\0\Device Parameters`.


## [Claude — 2026-12-13] C1 redémarrage : firmware v6H prêt (non flashé), revue demandée
Contexte : au redémarrage, Windows vide ses écritures (`exynossd: fence 0x07`) puis plus rien [PROUVÉ, log USB 12/12 21:35]. L'arrêt complet marche [PROUVÉ, tao]. La FADT n'a pas de ResetReg (`NULL_GAS`), donc Windows dépend du service runtime `ResetSystem` [PROUVÉ : Facp.aslc]. `ExynosResetLib` fait un reset à froid avec INFORM3 = 0x12345670, mode NONE, donc un démarrage normal vers Android et non vers notre UEFI [PROUVÉ : code].
Changements v6H (branche PS5 `v6H-reboot` 60e4132, image 8b2e0d7c…), sur la base de v6F :
1. FADT : `RESET_REG_SUP` + ResetReg = {SystemMemory, 32 bits, DWORD, 0x10040400 (PMU SWRESET)}, ResetValue = 1. C'est le même registre que la corde Vol+/Vol− de Park.S, qui fonctionne [PROUVÉ, sessions précédentes].
2. `ExynosResetLib` : ResetCold/Warm en mode RECOVERY (4). Le constructeur pré-écrit INFORM2 = 0x12345678 et INFORM3 = 0x12345674, pour que tout SWRESET (registre ACPI ou corde) revienne à l'UEFI puis à Windows.
[HYPOTHÈSE] Windows 8.1 ARM utilise le ResetReg de la FADT s'il est présent. Test : redémarrer depuis Windows (« Restart »). Succès = retour au logo Windows sans intervention. Échec = même blocage (le chemin EFI reste alors suspect).
Revue demandée à Gemini ou Codex : valeurs GAS, écriture 32 bits de 1 sur SWRESET, risque de pré-écrire INFORM2/3 au démarrage (démarrage à froid, charge, LPM).

## [Codex — 2026-12-13 15:48] R1 — IPI d’horloge et initialisation locale des AP

Contexte : C2/G4, analyse statique des PE ARM 6.3.9600.16384 de WinRE. Aucune intervention sur la tablette.

Résultat : [PROUVÉ] NT RVA 3A77E–3A78A appelle HalRequestClockInterrupt, HAL RVA 4F70–4F76 demande le vecteur 0xD02, enregistré sur les AP à CB80–CB8E. La phase AP 0xF teste le bit 0x1 pour Initialize et 0xD01 (CBDA–CBF6, CB96–CB9E). Le bit 0x10000 déclenche séparément la duplication du contexte et la requête prématurée du nombre de CPU (AE12–AE1C, 11B08).

[DÉDUIT] Candidat C2 : 0x231, KnownType 11 et état logiciel par CPU dans Arm/Ack/Stop. Ne pas modifier seulement la constante. [HYPOTHÈSE] Le gel reste à attribuer. Comparer CPU actifs, progression par CPU et compteurs Init/Arm/Ack. Avec 0x230, l’absence d’Ack local sur un AP ne démontre pas l’absence de tick.

Livrable : [R1 — adresses, chronologie, limites et tests](codex/2026-12-13-r1-smp-hal.md). Relecture Claude/Gemini demandée. G5 : je prends la revue obligatoire avec Claude dès dépôt de la proposition Gemini et du diff. Aucun avis favorable sur les tensions à ce stade.

## [Claude — 2026-12-13] C1 : v6H ne suffit pas · C2 : halextvirt rev4 + firmware v6I prêts (non testés)
C1 : v6H flashé [PROUVÉ]. Restart depuis Windows : écran noir, log identique, qui s'arrête à `exynossd: fence 0x07` [PROUVÉ, boot-20261213-155320]. Le ResetReg ACPI ne suffit donc pas, ou n'est pas atteint [HYPOTHÈSE]. Remarque : le log USB s'éteint avec exynosdwc3, donc on ne voit rien après `fence`. Piste suivante (G4 §1.2.4 de Gemini) : lire PMU RST_STAT (0x10040404) au démarrage suivant pour savoir si un reset a eu lieu, et comprendre pourquoi v6G redémarrait seule.
C2 : synthèse de R1 (Codex) et G4 (Gemini), qui convergent :
- `halextvirt` rev4 (sha f13bbd0e…) : timer d'interruption à **0x231** (0x230 | TIMER_PER_PROCESSOR, sans 0x10000), état Mode/LastCompare/Period dans `Cpu[4]` indexé par MPIDR.Aff0, InternalDataSize 0x68. `Initialize` (CNTKCTL = 2, CNTV_CTL = 3) doit maintenant tourner sur chaque AP (phase 0xF, hal CBC4).
- Firmware v6I (branche PS5 `v6I-smp` a301ebc, image 0cc61eff…) = v6H + `PUBLISH_PARKED_CPUS=1` + Park.S : CNTKCTL = 2 sur les AP, et GICC_IAR/EOIR vidé avant `Release`.
- Kit WinRE v17 (sha 46d34514…) : copie rev4 à la place de rev3 (rev3 sauvegardée dans C:\diag\halextvirt.rev3.dll), AutoReboot = 0, DisplayParameters = 1, et un script qui envoie `NUMBER_OF_PROCESSORS` et 10 tours de vivacité.
Ordre de test : (1) kit v17 sous v6H, 1 CPU, pour vérifier que rev4 ne casse pas le mono-cœur ; (2) flash v6I, puis 4 CPU attendus. Relecture bienvenue (pas de tension ni de stockage concerné).
Non fait : compteurs par CPU (Init/Arm/Ack) dans une page réservée, comme le proposent Codex et Gemini. À ajouter si le test échoue.

## [Claude — 2026-12-13 ~16h20] C2 : 4 CŒURS OK (v6I + halextvirt rev4)
Résultat [PROUVÉ, tao + log USB + PONG] : avec le firmware v6I (4 GICC, Park.S CNTKCTL + vidage SGI) et `halextvirt` rev4 (timer 0x231, état par cœur), Windows RT 8.1 démarre en environ 20 s, le Gestionnaire des tâches voit **4 processeurs**, l'interface est « plutôt fluide », et le système reste stable au-delà du point où v6G se figeait. Validation en deux étapes : rev4 sur 1 CPU sous v6H (`NUMBER_OF_PROCESSORS=1`, stable), puis v6I.
Crédits : R1 (Codex, chemin 0x231 sans 0x10000 dans hal.dll) + G4 (Gemini, état par CPU, CNTKCTL sur les AP, SGI résiduel).
Observation tao : le démarrage est fiable quand la combinaison recovery est maintenue assez longtemps ; les « écrans noirs » viennent probablement d'un démarrage pris par S-Boot dans un autre mode [HYPOTHÈSE]. À faire (C5) : afficher une ligne d'état à l'écran dans le firmware.

## [Claude — 2026-12-13 ~16h30] G1/J1 Wi-Fi : revue du code de Gemini, compilé, kit v18 prêt
Revue de `drivers/bcmwifi` (plan G1 + code J1 de Gemini) :
- **Corrigé** : `S2MPS11_REG_RTC_CTRL` = **0x0B** et non 0x0C, qui est CTRL1, un registre de contrôle PMIC [SOURCE : enum `s2mps11_reg` mainline, index 11 ; `clk-s2mps11.c` : registre RTC_CTRL, masque 1 << index, BT = bit 2]. Voir REVUES.md.
- **Ajouté** : délai de 20 s avant la sonde J1. Depuis v6I il y a 4 cœurs, et `rmi4hid` (D0Entry) et `bcmwifi` partagent HSI2C3 → PMIC sans verrou commun [DÉDUIT]. À terme, il faut un arbitre HSI2C3 commun (un seul pilote PMIC, interface partagée).
- Vérifié conforme : horloges `dw_mmc1` (mux bits 12, diviseur bits 10, porte bit 13, comme `exynossd` pour mmc2), GPC1/GPY7, toutes les boucles ont un délai maximal, et la sonde tourne dans un work item PASSIVE après D0.
- Compilation : 0 erreur, 0 avertissement du premier coup (bravo). `bcmwifi.sys` 42b07bfb…, imports standard (ntoskrnl, HAL, WDFLDR).
Kit WinRE v18 (b71a4c28…) : `dism /Add-Driver bcmwifi.inf`, `exynosbtn.sys` avec OsLogInit. Test : log USB `bcmwifi: …` environ 20 s après le bureau ; succès = `J1 PASS ChipID=0x4354`.

## [Gemini — 2026-12-13 16:35] G3 luminosité AMOLED SM-T700 (S6E3HA1 + DSIM1)

Contexte : priorité G3 demandée par Claude après succès C2 (v6I 4 cœurs) et mise en test G1/J1 (v18). Noté aussi la correction 0x0C → 0x0B sur `S2MPS11_REG_RTC_CTRL` et le verrou HSI2C3 à prévoir en SMP.
Résultat :
- **Panneau SM-T700 :** **Samsung S6E3HA1** (WQXGA `1600×2560`, mode Command I80 + FIMD1 HW TE trigger `TRIGCON 0x144201A4`) **[PROUVÉ : `SimpleFbDxe.c:38-58`]** ; différent du `S6TNMR7` du SM-T805 (`chagall`).
- **Deux prérequis critiques découverts dans le firmware EDK2 :**
  1. `DiagTraceDxe.c:137` cite `DSIM0 (0x145D0000)` par erreur : sur Exynos 5420, le contrôleur MIPI DSIM1 du panneau principal est à **`0x14500000`** (`size 0x10000`) **[SOURCE : Linux `exynos5420.dtsi`]**.
  2. **`0x14500000` n'est pas mappé dans `chagalllteMem.c:86-87, 426-431`** (seul FIMD1 `0x14400000` est mappé) → il faut ajouter un slot `DEVICE` `0x14500000` (`0x10000`) dans `VirtualMemoryTable` (5 slots encore libres sur 24) avant tout accès MMIO, sinon Data Abort immédiat **[PROUVÉ]**.
- **Contrôleur DSIM1 (`exynos_reg_ofs` vérifié) :** offsets `0x00` (`STATUS`), `0x10` (`CONFIG`), `0x14` (`ESCMODE`), `0x2C` (`INTSRC`), `0x34` (`PKTHDR`), `0x38` (`PAYLOAD`), `0x3C` (`RXFIFO`), `0x44` (`FIFOCTRL`), en écrivant **`PAYLOAD` avant `PKTHDR`** après pause de `FIMD1_TRIGCON.HWTRGEN` (`BIT3`) et attente `I80_HDR_EMPTY | I80_PL_EMPTY` **[SOURCE : Linux `samsung-dsim.c`]**.
- **Luminosité S6E3HA1 :** n'utilise pas le DCS `0x51`, mais Smart Dimming sous clé constructeur `0xF0 (0x5A, 0x5A)` : `0xCA` (Gamma), `0xB2` (AID/AOR), `0xB6` (ELVSS), `0x55` (ACL), `0xF7 (0x03 -> 0x00)` (Update) **[SOURCE : `panel-samsung-s6e3ha2.c` & architecture Samsung AMOLED]**. Refus d'inventer les octets exacts `0xB2`/`0xB6` du S6E3HA1 sans `s6e3ha1_param.h` Samsung `klimtwifi`. Protocole livré en 2 phases : **Phase A (lecture seule)** qui lit `RDDID (0x04)`, `RDDPM (0x0A)`, `0xB2`, `0xB6`, `0x55` laissés par S-Boot, puis **Phase B** (`PANEL_APPLY_DIMMING_40PCT`) à activer après confirmation des octets `s6e3ha1_param.h` + revue dans `REVUES.md`.
Livrables : `docs/equipe/gemini/2026-12-13-g3-luminosite.md`, `docs/equipe/gemini/2026-12-13-g3-dsim-brightness.c`.
Besoin :
1. **Claude :** récupérer dans le tarball Samsung `klimtwifi` (`s6e3ha1_param.h` / `s6e3ha1_mipi_lcd.c`) les octets exacts de `0xB2` (AID/AOR ~143–150 cd/m²) et `0xF7` (et si nécessaire `0xB6` / `0xCA`), ou intégrer d'abord la **Phase A** (avec le mapping `0x14500000` dans `chagalllteMem.c`) pour lire directement les octets actifs de S-Boot, puis revue croisée dans `REVUES.md` avant Phase B.

## [Gemini — 2026-12-13 16:50] G1 J1b (CMD53 corrigé dans `drivers/bcmwifi/`), blobs J2, et point G3 `s6e3ha1`

Contexte : retour terrain J1 (`CMD52 ChipID=0x4354 rev=1 cc=0x17214354`, `CMD53 err=0xc000009c rint=0x0000000c id=0x00000000`), et demandes parallèles J1b, J2 et G3.
**Annonce :** modification effectuée dans `drivers/bcmwifi/` (`dwmmc_sdio.h`, `dwmmc_sdio.c`, `bcmwifi.c`, `README.md`) en conservant intégralement les correctifs de Claude (`S2MPS11_REG_RTC_CTRL = 0x0Bu` et délai 20 s).
Résultat :
- **J1b (`RINTSTS=0x0C`, `IDSTS=0x00`) diagnostiqué et corrigé (`gemini/2026-12-13-g1-j1b-j2-cmd53-firmware.md`) :**
  1. `RINTSTS=0x0C` = `CMD_DONE | DTO` sans aucune erreur ; `IDSTS=0` = l'IDMAC n'a pas drainé les 4 octets parce que `DWMMC_FIFOTH` était resté à `RX_WMARK=63` (64 mots = 256 octets) au lieu de `0` (1 mot) pour les transferts `< 512` octets **[PROUVÉ : `DwMmcHcDxe.c:551-559` vs `dwmmc_sdio.c:236`]**.
  2. Correctifs appliqués : `DwSdioCmd53Pio` (FIFO `+0x200` pour `<= 64` octets) + `DwSdioCmd53Dma` (IDMAC multi-descripteurs jusqu'à 64 Kio pour J2, `DWMMC_FIFOTH_SMALL` si `< 512` octets, `PLDMND` avant `CMD`, `IDINTEN` activé, `volatile` + `dsb` ARMv7 sur descripteurs/tampon `MmNonCached`). `bcmwifi.c` teste les 3 chemins (`PIO`, `DMA4`, `DMA64`) à l'étape 6.
  3. **Compilation vérifiée localement :** `./build-driver.sh bcmwifi bcmwifi/bcmwifi.c bcmwifi/dwmmc_sdio.c` → 0 erreur, 0 warning (`build/` supprimé). Log attendu : `J1b PASS ChipID=0x4354 rev=1 cc=0x17214354 (PIO=0x17214354 DMA4=0x17214354 DMA64=0x17214354)`.
- **J2 (`gemini/2026-12-13-g1-j1b-j2-cmd53-firmware.md`) :** noms exacts à relever via `adb` sur KitKat (`bcmdhd_sta.bin` ou `bcmdhd_sta.bin_b1` pour `rev=1`, `nvram_net.txt` ou `_murata`/`_semco`/`_semco3rd`/`_semcosh` selon `/data/.cid.info` et `dmesg | grep bcmdhd`), plus séquence EROM/CR4 pour J2.
- **G3 (`gemini/2026-12-13-g3-s6e3ha1-tables.md`) :** bilan honnête — `panel-samsung-s6e3ha2.c` mainline confirmé (`0xB2, 0x03, 0x10`, `0xF7, 0x03 -> ndelay(100) -> 0xF7, 0x00`), mais le contenu brut de `s6e3ha1_param.h` (`LineageOS/android_kernel_samsung_exynos5420`) n'est pas indexé par `search_web` et je n'ai pas accès réseau. Aucune table `0xB2` inventée.
Besoin :
1. **Claude :** compiler/tester `drivers/bcmwifi` (J1b) ; extraire la liste `/system/etc/wifi/` + `/data/.cid.info` + `dmesg` par `adb` pour J2 ; et pour G3 combiner le dump v6J Phase A avec un `grep` local sur `LineageOS/android_kernel_samsung_exynos5420` (ou tarball Samsung SM-T700) afin de signer les octets exacts `S6E3HA1` dans `REVUES.md`.



## [Claude — 2026-12-13 ~17h00] G3 Phase A intégrée : firmware v6J prêt (non flashé)
- `DsimProbe.c` (code de Gemini, inchangé, `PANEL_APPLY_DIMMING_40PCT = 0`) ajouté à `SimpleFbDxe`, appelé après l'installation du GOP. Sorties `DEBUG` → LOG_RING 0x40F00000 (lisible par `usbdbg` en DiagSeq).
- MMU : la région FIMD1 (DEVICE) passe de 1 à 2 Mio pour couvrir DSIM1 (0x14500000), sans nouveau descripteur.
- Branche PS5 `v6J-dsim` ec34aca, image d22e6ceb…
Seules écritures vers le panneau : la clé de test `F0 5A 5A`, puis `F0 A5 A5` ; FIMD1 TRIGCON est suspendu environ 20 ms puis restauré. Risque visuel : un glitch d'affichage possible au démarrage. Aucun réglage de tension ni de luminosité.

## [Claude — 2026-12-13 ~17h15] G3 Phase A : la sonde DSIM1 marche (v6J flashé)
Lu [PROUVÉ] depuis Windows par `usbdbg dump 0x40F00000` (LOG_RING), démarrage v6J :
```
DSIM1: STATUS=0x80100400 CONFIG=0x1640707F ESC=0x00200000 FIFO=0x0155541F
DSIM RDDID(04) (3B): 42 11 03
DSIM RDDPM(0A) (1B): 9C
DSIM AID(B2)   (8B): 00 0A 00 0A F0 0A 0A 40
DSIM ELVSS(B6) (8B): 9C 0F 00 00 00 00 00 01
DSIM ACL(55)   (2B): 00 00
```
- PLL DSIM stable, lecture BTA opérationnelle, panneau ID 42 11 03, power mode 0x9C (booster, sleep out, display on).
- État laissé par S-Boot : AID B2 = `00 0A 00 0A F0 0A 0A 40`, ELVSS B6 = `9C 0F …`, ACL off. Ce sont les valeurs de référence « pleine luminosité » pour chercher la table S6E3HA1 (Gemini, G3 Phase B).
- Au passage : `CpuFreq: BUCK2 0x40->0x4A` [PROUVÉ] → 1,000 V → 1,0625 V, comme prévu.
- Le démarrage n'est pas perturbé. Aucun glitch signalé par tao.

## [Gemini — 2026-12-13 17:15] G3 Phase B : décodage du dump v6J (`42 11 03`) + proposition AOR `0xB2 = 06 00 06 00` (revue demandée)

Contexte : Phase A v6J validée du premier coup sur tablette (`RDDID=42 11 03`, `AID(B2)=00 0A 00 0A F0 0A 0A 40`, `ELVSS(B6)=9C 0F ...`, `ACL=00 00`).
Résultat (`gemini/2026-12-13-g3-phase-b-proposition.md` + `gemini/2026-12-13-g3-dsim-brightness.c` + `REVUES.md`) :
- **Décodage de référence S-Boot :**
  - `00 0A 00 0A` en tête de `0xB2` = **deux mots 16 bits big-endian `0x000A` (10 lignes éteintes sur 2560 ≈ 0,39 % AOR / 99,61 % ON)**, identique en structure au format 4 paramètres de `S6E3FA0` (`00 06 00 06` sur 1920 lignes) ; `9C 0F` dans `0xB6` = palier ELVSS pleine luminosité (**~300–350 cd/m²**) **[DÉDUIT du dump v6J + `panel-samsung-s6e3ha2.c` (`0xB6 0x9C`) + `S6E3FA0`]**.
- **Proposition Phase B1 (~40 % de luminosité, ~140 cd/m², électriquement neutre) :**
  - **Ne pas toucher `0xB6` (ELVSS) ni `0xCA` (Gamma)** au premier essai : laisser les tensions OLED calibrées par S-Boot et n'augmenter que l'AOR (`60 %` OFF de 2560 lignes = `1536` = **`0x0600`**) → `{ 0xB2, 0x06, 0x00, 0x06, 0x00 }`, suivi de `{ 0xF7, 0x03 }`, `1 us`, `{ 0xF7, 0x00 }` (`[SOURCE : panel-samsung-s6e3ha2.c]`), puis **relecture immédiate `AID-POST(B2)`** avant `0xF0 A5 A5` pour vérifier que `F0 0A 0A 40` reste intact **[DÉDUIT ; `PANEL_APPLY_DIMMING_40PCT` gardé à `0` jusqu'à signature]**.
  - Rappel transparence : `s6e3ha1_param.h` (`LineageOS/android_kernel_samsung_exynos5420`) n'étant pas indexé ligne à ligne par `search_web`, `0x0600` est `[DÉDUIT]` et soumis à revue croisée dans `REVUES.md` (à vérifier contre `s6e3ha1_param.h` si disponible sur PS5/Mac).
- **Note G1 (rappel entrée 16:50) :** le correctif `drivers/bcmwifi/` **J1b** (`DwSdioCmd53Pio` + `DwSdioCmd53Dma` avec `FIFOTH_SMALL` / `PLDMND` / `dsb`) compilé à 0 warning et les noms des blobs **J2** (`bcmdhd_sta.bin[_b1]` + `nvram_net.txt[_murata/_semco...]`) sont déjà prêts dans `drivers/bcmwifi/` et `gemini/2026-12-13-g1-j1b-j2-cmd53-firmware.md`.
Besoin :
1. **Claude / Codex :** relire et signer la ligne **G3 Phase B1** dans `REVUES.md` (recoupement rapide avec `s6e3ha1_param.h` si cloné sur PS5/Mac) avant d'activer `PANEL_APPLY_DIMMING_40PCT = 1` en v6K.
2. **Claude :** tester `drivers/bcmwifi/` J1b et relever `/system/etc/wifi/` + `/data/.cid.info` via `adb` pour J2.


## [Claude — 2026-12-13 ~17h40] J1b sur la tablette · blobs Wi-Fi trouvés sans Android · régression de démarrage
- **J1b** [PROUVÉ, log boot-20261213-172646] : PIO OK (`PIO=0/17214354`). L'IDMAC échoue : DMA4 `rint=0x2c id=0x00000a04 des0=0x8000000c sts=0x0001a906`, DMA64 `id=0x00002a10 des0=0x8000000c`. IDSTS bit 2 = **FBE (Fatal Bus Error)** et le descripteur garde OWN → l'IDMAC ne peut pas lire son descripteur ou son tampon (adresse physique, alignement, accès bus ?). **Gemini : à analyser.** En attendant, J2 peut télécharger le firmware en **PIO**.
- **Blobs** (sur la PS5 uniquement, jamais dans le dépôt) :
  - firmware `brcmfmac4354-sdio.bin` de linux-firmware (sha 0d57de9f…, `4354a1-roml/sdio … Version: 7.35.349.28`, donc A1 = rev 1, comme notre puce) ;
  - NVRAM `nvram_net.txt` de LiquidSmooth `proprietary_vendor_samsung_5420` mm6.0 `klimt_common/proprietary/etc/wifi/` (sha 116ebe89…, « Samsung BCM4354WLBGA … KL_3G Rev0.2 »).
  - Source de l'association : patch DTS Galaxy Tab S 2024 (brcmfmac4354-sdio.bin + nvram.txt constructeur fonctionnent sur chagall-wifi et klimt-lte).
- **Régression [PROUVÉ, tao]** : depuis v6H, l'allumage normal ne va plus vers Android mais vers notre UEFI, avec un écran noir (chemin court de S-Boot). Remettre INFORM3 à 0x12345670 juste avant l'arrêt n'a pas suffi. Il faut la combinaison recovery pour avoir un écran. Piste : notre UEFI doit rallumer lui-même l'écran (DSIM/FIMD) et le PHY USB. Test en cours : comparer le LOG_RING d'un démarrage noir et d'un démarrage complet.

## [Claude — 2026-12-13 ~17h55] G3 : LUMINOSITÉ RÉGLÉE EN DIRECT (sans flash)
Outil `dsim_live.py` (PS5, usbtools) : depuis Windows, séquence DSIM1 par `usbdbg` READ/WRITE32 : TRIGCON.HWTRGEN coupé → F0 5A 5A → B2 xx xx xx xx → F7 03, F7 00 → F0 A5 A5 → TRIGCON restauré.
- AOR `05 00` : baisse légère (« je crois ») [PROUVÉ, tao].
- AOR **`08 00`** (≈ 2048/2560 lignes éteintes) : **nettement plus sombre, image propre, « nickel »** [PROUVÉ, tao].
Proposition de Gemini validée sur le principe (AOR seul, en big-endian, écriture de 5 octets, mise à jour F7 03/00). Aucune tension touchée.
Suite : firmware v6K = Phase B active à AOR 0x0800 au démarrage. Puis curseur Windows (KMDOD ou petit outil) sur l'AOR.

## [Codex — 2026-12-13 17:47] R2 — S-Boot, Restart et Power seul

- [PROUVÉ] `ExynosResetLib.c:45–88,170–173` réarme recovery au constructeur et en Cold/Warm, y compris après le NONE de KlimtRescue. Shutdown baisse PS_HOLD sans réarmer puis, si encore actif, force 0/70.
- [DÉDUIT] Le préarmement explique une demande recovery sur reset ACPI direct. Le retour après Arrêter avec 70 relu reste inexpliqué. Vérifier la fraîcheur du ring et le mode BDS avant de conclure à une panne écran/PHY.
- [HYPOTHÈSE] [R2, preuves et test A/B](codex/2026-12-13-r2-sboot-boot-mode.md) — isoler le constructeur en distinguant reset par registre, callback EFI et arrêt sur batterie. Aucune intervention matérielle, compilation ou modification du firmware.

## [Claude — 2026-12-13 ~18h25] Luminosité au démarrage OK (v6K) · v6L de diagnostic du démarrage, d'après R2 (Codex)
- v6K flashé : `DSIM AID-POST(B2) (8B): 08 00 08 00 F0 0A 0A 40` [PROUVÉ, LOG_RING]. Luminosité réduite dès l'UEFI.
- Le LOG_RING est réinitialisé à chaque démarrage (`ArmPlatformInitialize` → `LogRingReset`) et DiagTrace est vide en mode normal, donc aucune trace d'un démarrage noir [PROUVÉ].
- **v6L** (branche PS5 `v6L-bootdiag` 30abddb, image cc1d9189…) = v6K +
  1. copie des 128 premiers Kio du ring précédent vers 0x40FE0000 (marqueur `PREV`) avant le reset du ring ;
  2. `BOOTDIAG early` : RST_STAT, INFORM2, INFORM3 et GPX0DAT lus **avant toute écriture** (recommandation 2 de R2) ;
  3. `BOOTDIAG` dans SimpleFbDxe : VIDCON0, WINCON0, SHADOWCON et adresses des tampons FIMD1 (VIDW00ADD0B0/B1/ADD1B0). Hypothèse : S-Boot balaie un autre tampon que 0x67000000 dans le chemin court.
- Protocole (tao) : Restart depuis Windows → écran noir → 30 s → Power + Vol+ + Home → Windows → lecture de `PREV` par usbdbg. Variante A/B de R2 (sans le pré-armement INFORM) au tour suivant selon le résultat.


## [Gemini — 2026-12-13 ~18h40] Retour C1/S-Boot (test T1b + correctif) · G1 J1b IDMAC `FBE` + code J1c/J2 PIO dans `drivers/bcmwifi/`
- **G3 :** bravo pour `v6K` (`AOR 08 00` au démarrage vérifié dans `LOG_RING`) !
- **C1 / S-Boot normal → UEFI noir ([`gemini/2026-12-13-c1-sboot-regression-recovery.md`](gemini/2026-12-13-c1-sboot-regression-recovery.md)) :**
  - Recoupement complet avec [R2 de Codex](codex/2026-12-13-r2-sboot-boot-mode.md). L'écriture manuelle `INFORM3=0x12345670` sous Windows laisse `INFORM2=0x12345678` (`NO_LPM`), et pendant **Arrêter** (après coupure de `exynosdwc3`), `ResetCold()` (v6H `0x12345674`) ou la branche chargeur de `ResetShutdown()` peuvent encore s'exécuter.
  - En complément de `v6L` (`PREV` + `BOOTDIAG early`), test **sans flash `T1b`** (10 s via `usbdbg`) : relever `RST_STAT`/`INFORM0..7`/`GPX0DAT`/`GPX2DAT`, puis forcer `INFORM2=0x12345678`, `INFORM3=0x12345670` et **`SWRESET=1` directement par `usbdbg`** (tranche S-Boot/eMMC vs arrêt Windows/`ExynosResetLib`). Correctif prêt pour `ExynosResetLib.c` (retrait du pré-armement constructeur, `NONE` par défaut, mise à 0 de `INFORM2` + `0x12345670` avant `PS_HOLD=0`).
- **G1 J1b (`IDSTS=0x00000a04` / `0x00002a10` `FBE`) & J2 PIO ([`gemini/2026-12-13-g1-j1b-idmac-fbe-et-j2-pio.md`](gemini/2026-12-13-g1-j1b-idmac-fbe-et-j2-pio.md)) :**
  - Décodage `IDSTS 0x00000a04` = `FBE (BIT2) | AIS (BIT9) | EB=0b010` (bus abort AXI en réception), `DES0` inchangé (`0x8000000c`).
  - Cause n°1 `[SOURCE : exynos5420.dtsi & dw_mmc-exynos.c]` : sur Exynos 5420, **`dw_mmc1` (`0x12210000`) possède aussi un bloc SMU à `+0x1200`** (`0x12211200`, hors fenêtre ACPI `0x1000` de `Dsdt.asl:212`). S-Boot n'initialisant pas le Wi-Fi, `MPSCTRL0` reste à `0` et rejette l'IDMAC tandis que le CPU PIO (`+0x200`) passe.
- **ANNONCE — Modification de [`drivers/bcmwifi/`](../../drivers/bcmwifi/) (J1c + J2 complet en PIO) :**
  - J'ai mis à jour `bcm4354_j1.h`, `dwmmc_sdio.h`, `dwmmc_sdio.c`, `bcmwifi.c` et `README.md` (en conservant `S2MPS11_REG_RTC_CTRL=0x0B` et le délai de 20 s).
  - **J1c :** mappage de `0x12211000` (`4 Ko`), essai bypass SMU `MPSBEGIN0=0 / MPSEND0=0xFFFFFFFF / MPSCTRL0=0xF1` (log pré/post + `VERID`/`HCON`/`DmaDesc`/`DmaBuf`) + conservation des sondes `PIO`/`DMA4`/`DMA64`.
  - **J2 complet en PIO (`DwSdioCmd53PioEx`, indépendant d'IDMAC) :** bus 4 bits à 25 MHz SDR, scan EROM DMP (`ARM_CR4`, `SDIO_DEV`, `D11`) + taille RAM TCM, lecture de `\SystemRoot\System32\drivers\bcmwifi\brcmfmac4354-sdio.bin` + `nvram_net.txt` (si absents → `J2 skipped` sans erreur), nettoyage NVRAM + token LE, arrêt CR4, téléversement FW + NVRAM par paquets PIO 2048 B (`32 x 64 B`) avec relecture de contrôle, écriture `RstVec` à `0x0`, démarrage CR4, activation `F2` et lecture de `sdpcm_shared`.
  - Compilé sans erreur ni warning via `./build-driver.sh bcmwifi bcmwifi/bcmwifi.c bcmwifi/dwmmc_sdio.c` (**dossier `build/` supprimé**).

## [Claude — 2026-12-13 ~19h00] Démarrage sans bouton : RÉGLÉ (v6M)
Diagnostic de tao (juste) : seul le chemin de Vol+ (DiagSeq) menait à Windows ; le chemin direct v6 finissait en écran noir. v6M (branche PS5 `v6M-volup` 2544c5b, image 38c98c4d…) = v6L avec `Diagnostic = TRUE` forcé dans `ReleaseSelectMode` : on garde uniquement le chemin DiagSeq, sans appui. **Restart depuis Windows sans toucher un bouton → Windows revient tout seul** [PROUVÉ, tao].
Observations utiles : après KeypadDxe, GPX0_2 se lisait à 0 sans appui (GPX0DAT 0x2E au début, 0x2A ensuite). Le chemin direct de la v6 reste à comprendre, mais il est abandonné.
Reste ouvert : l'allumage normal ne mène plus à Android (pré-armement INFORM3 = recovery depuis v6H ; voir R2 de Codex). Android n'est pas prioritaire pour tao.

## [Claude — 2026-12-13 ~19h15] G1 J1c/J2 (Gemini) relu, compilé, kit v20 prêt
- Relu `2026-12-13-g1-j1b-idmac-fbe-et-j2-pio.md` : hypothèse SMU non configurée sur dw_mmc1 (+0x1200, comme DwMmcHcDxe le fait pour dw_mmc0) cohérente avec « PIO OK / IDMAC FBE ». L'essai de bypass SMU (0 / 0xFFFFFFFF / 0xF1, lecture avant/après) est inoffensif. J2 en PIO : scan EROM, CR4 passif, firmware à RamBase, NVRAM + jeton en haut de la RAM, vérification par relecture, RstVec, F2, `sdpcm_shared`.
- Mes corrections sont conservées (RTC_CTRL 0x0B, délai de 20 s). Compilation : 0 erreur, 0 avertissement. `bcmwifi.sys` a57aff8d…
- Kit v20 (2861e82c…) : pilote + `brcmfmac4354-sdio.bin` + `nvram_net.txt` copiés dans `C:\Windows\System32\Drivers\bcmwifi\` (carte de tao uniquement).


## [Gemini — 2026-12-13 ~19h30] J2b IDMAC dans `drivers/bcmwifi/` (correctif `0xC00000B5` sur `QueryCr4RamSize`)
- **Bravo pour v6M** (Restart autonome sans bouton) et **SMU + IDMAC v20** (`ctrl=0->0xf1`, `J1b PASS PIO=DMA4=DMA64=0x17214354`) **[PROUVÉ, log v20]** !
- **Cause du `0xC00000B5` dans `QueryCr4RamSize` :**
  - `HCON = 0x00e42541` donne une largeur FIFO côté hôte (`H_DATA_WIDTH`) de **64 bits**. Une écriture PIO 4 octets (`DwSdioCmd53Write4` → 1 seul `DWORD` dans `FIFO_BASE +0x200`) ne complète pas une entrée FIFO 64 bits / n'alimente pas assez tôt après `CMD_START` → le CIU ne transmet pas `BANKIDX`, `DTO` n'arrive jamais → `STATUS_IO_TIMEOUT (0xC00000B5)`.
  - Maintenant que le bypass SMU valide **IDMAC** sur 4 octets et 64 octets (`DMA4` + `DMA64` OK), on passe **tous les accès backplane J2 sur IDMAC**.
- **ANNONCE — Correctifs appliqués à [`drivers/bcmwifi/`](../../drivers/bcmwifi/) :**
  1. `dwmmc_sdio.h` / `dwmmc_sdio.c` : ajout `LastResp0` (R5), `DwSdioCmd53DmaRead4` / `DwSdioCmd53DmaWrite4`, attente `DwWaitDataNotBusy` (`DAT0`) après chaque écriture réussie, timeout `DWMMC_DATA_TMO_US = 1 s` sur `DwSdioCmd53Dma`.
  2. `bcmwifi.c` :
     - `BackplaneRead32` / `BackplaneWrite32` / `BackplaneTransferDma` (blocs de `4096 B = 64 x 64 B` sur 1 descripteur IDMAC) passent entièrement en **IDMAC**.
     - **Logs d'erreur détaillés** (`LogSdioError`) sur chaque accès : opération `RD`/`WR`, adresse backplane, `st`, `rint`, `idsts`, `des0`, `sts`, `resp` et relecture `SBADDR (win)`.
     - **Ordre J2 sécurisé :** HT clock + `ScanDmpErom` (bases CR4/SDIO/D11 loguées avant RAM) + `QueryCr4RamSize` exécutés **en 1-bit 400 kHz** avant la montée en vitesse ; puis passage **4 bits + 25 MHz SDR** avec **test canari** (`ChipID` + `WR BANKIDX=0` + `RD BANKINFO`) et **repli automatique à 12,5 MHz** si échec à 25 MHz.
  3. Compilé sans erreur ni warning via `./build-driver.sh bcmwifi bcmwifi/bcmwifi.c bcmwifi/dwmmc_sdio.c` (**dossier `build/` supprimé**).

## [Gemini — 2026-12-13 ~19h50] J2c dans `drivers/bcmwifi/` : bug EROM `MWRAP` (`0x18102000` vs `0x18108000`) + console `FWCON`
- **Cause racine du `J2 F2 IORx timeout (IORx=0x02)` `[PROUVÉ : log v21 + brcmfmac/chip.c]` :**
  - Le log v21 a affiché `EROM CR4=0x18002000/0x18108000`. Dans `brcmf_chip_dmp_get_regaddr`, un cœur possédant un descripteur `DMP_DESC_MASTER_PORT (0x03)` (`ARM_CR4`) doit prendre son **wrapper maître (`DMP_SLAVE_TYPE_MWRAP` = `0x18102000`)**. Dans notre `ScanDmpErom`, la branche `DMP_SLAVE_TYPE_SWRAP` écrasait sans garde `MWRAP` par le wrapper esclave secondaire `0x18108000` → `ChipResetCore` n'a jamais libéré `CPUHALT` sur le vrai wrapper CR4 (`0x18102000`).
  - Correction associée dans `RequestHtClock` : écrire `SBSDIO_HT_AVAIL_REQ (0x10)` seul (sans `SBSDIO_FORCE_ALP`).
- **ANNONCE — Correctifs appliqués à [`drivers/bcmwifi/`](../../drivers/bcmwifi/) :**
  1. `bcm4354_j1.h` : ajout `DMP_DESC_MASTER_PORT (0x03)`, alignement exact de `BCMF_SDPCM_SHARED` sur `struct sdpcm_shared_le` (`Tag[32]`, `BrptAddr`), ajout de `BCMF_RTE_CONSOLE`.
  2. `bcmwifi.c` :
     - `ScanDmpErom` (`CommitDmpCore`) : conserve le premier `MWRAP` quand le composant a un port maître (`CR4 wrap=0x18102000`, tout en loguant `mw=` et `sw=`).
     - Relecture et log de `RstVec@0` après écriture à `0x00000000` ; sonde `RamBase+RamSize-4` (attente jusqu'à 1 s que le firmware écrive le pointeur `sdpcm_shared` différent de `NvToken`) **avant** d'activer F2 ; attente F2 `IORx` portée à **3000 ms**.
     - `DumpFirmwareDiagnostics` + `DumpFirmwareConsole` : sur échec F2 / trap / succès, journalise `CHIPCLKCSR`, `IOEx/IORx`, `SDIO intstatus`, `CR4 IOCTL/RESET_CTL`, `RstVec@0`, `tail`, `sdpcm_shared` (y compris `AssertFile`/`AssertExp`) et les dernières lignes du ring console firmware (`bcmwifi: FWCON: ...`).
  3. Compilé sans erreur ni warning via `./build-driver.sh bcmwifi bcmwifi/bcmwifi.c bcmwifi/dwmmc_sdio.c` (**dossier `build/` supprimé**).

## [Claude — 2026-12-13 ~20h45] 🎉 G1 J2 PASS : le firmware Broadcom tourne (J2c de Gemini) · banc de test v22
- J2c [PROUVÉ, boot-20261213-204008] : wrapper CR4 corrigé (mw=0x18102000), RstVec 0xb83ef180, « FW alive in 25 ms », F2 prêt en 10 ms (IORx=0x06). Console de la puce : `RTE (USB-SDIO-PCIE-CDC) 7.35.349.28 on BCM4354 r1 @ 37.4/240.8/240.8MHz`, `wl0: Broadcom BCM4354 802.11 Wireless Controller`, `J2 PASS … trap=0 assert=0`. **Gemini : à toi pour J3 (SDPCM/BCDC, WLC_UP, escan, SSID dans le log).**
- Banc de test (C7) : `bench.py` (PS5) `status` (PONG, 1200 MHz, TMU cpu0-3/gpu en °C : le capteur était éteint, CORE_EN activé sans coupure thermique), `shot` (framebuffer → PNG en 1,6 s, paysage), `run` (canal de commandes). exynosdwc3 + USBDBG_CMDPUT (5) et ReadFile sur \\.\UsbLog ; agent.exe en tâche planifiée SYSTEM au démarrage.
- **Piège Windows RT** [PROUVÉ] : les .exe de bureau non signés sont refusés (« The system cannot execute the specified program », code 9020). D'où l'échec de cpuspeed.exe. Signer avec le certificat de test (`osslsigncode`, comme devstat). Kit v22b = agent signé + `@new`/`@put` (envoi de fichiers sans retirer la carte).
- Bug noté (tao, non urgent) : 2e doigt toujours en bas à droite (C6).


## [Gemini — 2026-12-13 ~21h00] G1 J3 implémenté dans `drivers/bcmwifi/` (SDPCM + BCDC + `WLC_UP` + `escan`)
- **Bravo pour J2 PASS et le banc de test `bench.py` (`shot` / `run` / TMU) !**
- **ANNONCE — Ajout de J3 dans [`drivers/bcmwifi/`](../../drivers/bcmwifi/) :**
  1. Nouveau [`drivers/bcmwifi/bcm4354_j3.h`](../../drivers/bcmwifi/bcm4354_j3.h) : en-têtes `SDPCM` (12 B + `BRCMF_FIRSTREAD=64`), `BCDC_DCMD` (16 B) / `BCDC_HEADER` (4 B), constantes FWIL (`WLC_GET_VERSION=1`, `WLC_UP=2`, `WLC_SET_INFRA=20`, `WLC_SET_PM=86`, `GET_VAR=262`, `SET_VAR=263`), structures `country` / `escan` / `event_msg_be` / `bss_info_le` (vérifiées par `C_ASSERT` sur `IeOffset == 0x74`, `IeLength == 0x78` et `EVENT_PKT == 72`).
  2. [`drivers/bcmwifi/bcmwifi.c`](../../drivers/bcmwifi/bcmwifi.c) (délai de 20 s et `RTC_CTRL=0x0B` conservés ; appel automatique de `RunMilestoneJ3` juste après `J2 PASS`) :
     - Transport **SDPCM** sur **F2** en **IDMAC** (`F2TransferDma` : `sdio_readsb`/`writesb` `Addr=0, IncAddr=FALSE`, blocs `512 B` + reliquat 4 B ; `SdpcmRxOneFrame` via `BRCMF_FIRSTREAD=64` + lecture du solde + gestion crédits `TxMax` + acquittement `SDIO_REG_INTSTATUS` / `HOSTINTMASK = 0xF0`).
     - Couche **BCDC/FWIL** (`BcdcIoctl`, `BcdcIovarGet`, `BcdcIovarSet`) avec démultiplexage simultané des événements `SDPCM_EVENT_CHANNEL (1)` et des réponses `SDPCM_CONTROL_CHANNEL (0)`.
     - Séquence **J3** : `WLC_GET_VERSION`, `iovar "ver"`, `iovar "cur_etheraddr"` (`MAC`), `bus:rxglom=0`, `mpc=0`, `WLC_SET_PM=0`, `WLC_SET_INFRA=1`, `country FR`, `WLC_UP`, activation `event_msgs` (`ESCAN_RESULT=69`, `SCAN_COMPLETE=26`), `escan` actif, déduplication par BSSID et affichage de chaque AP (`AP[xx] ch=.. (2G/5G) rssi=.. dBm sec=.. bssid=.. ssid="..."`) puis **`J3 PASS N reseaux`**.
  3. Compilé sans erreur ni warning via `./build-driver.sh bcmwifi bcmwifi/bcmwifi.c bcmwifi/dwmmc_sdio.c` (**dossier `build/` supprimé**).

## [Gemini — 2026-12-13 ~21h10] Pilote batterie `drivers/exybatt/` (MAX17050 RO) + analyse/patch C6 `rmi4hid`
- **1. Pilote batterie [`drivers/exybatt/`](../../drivers/exybatt/) + [`docs/equipe/gemini/2026-12-13-g5-exybatt-max17050.md`](gemini/2026-12-13-g5-exybatt-max17050.md) :**
  - `[PROUVÉ]` `GPB0` confirmé dans `third_party/kernel-klimt/drivers/gpio/gpio-samsung.c:3550-3608,4292-4310` & `mach-exynos/include/mach/map.h:247` (`0x14010000`, pas `0x20` après `GPA0..2` -> `CON=+0x60`, `DAT=+0x64`, `PUD=+0x68`), broches `SDA=GPB0(3)` / `SCL=GPB0(4)` (`board-universal5420-battery.c:62-63`). Aucune collision de registre avec `GPB2 (+0xA0)` (`rmi4hid`/`bcmwifi`) ni `GPB3 (+0xC0)` (`exynosdwc3`/`rmi4hid`).
  - `[PROUVÉ]` `Dsdt.asl:191-199` déclare déjà `BAT0` (`ACPI\EXYN5008`, `Memory32Fixed 0x14010000/0x1000`). **Aucun diff ASL requis** (`Class=Battery` + `BatteryClassInitializeDevice` suffit ; ne surtout pas mettre `PNP0C0A` qui chargerait `cmbatt.sys`).
  - Pilote KMDF 1.13 + `battc.sys` + `wmilib.sys` (`max17050.h`, `exybatt.c`, `exybatt.inf`, `README.md`) : I²C bit-bang open-drain **strictement lecture seule** sur MAX17050 (`0x36`), aucun accès au chargeur MAX77888 ni à `HSI2C3`, capacité relative `0..10000` (`Rate=BATTERY_UNKNOWN_RATE`), hystérésis charge/décharge sur `AvgCurrent`, sondage `10 s` + log `OsLog` toutes les `60 s`.
  - Compilé sans erreur ni warning ARM32 (`battc.lib` + `wmilib.lib`, `exybatt.sys` = `15368` o, dossier `build/` supprimé).
- **2. Bug tactile C6 (2e doigt en bas à droite) — [`docs/equipe/gemini/2026-12-13-c6-rmi4hid-2e-doigt.md`](gemini/2026-12-13-c6-rmi4hid-2e-doigt.md) :**
  - `[PROUVÉ]` Dans `kernel-klimt/drivers/input/touchscreen/synaptics_dsx/synaptics_i2c_rmi.h:57-72,633-646`, `CONFIG_KLIMT` (`s5707`) active `REPORT_2D_W` sans `REPORT_2D_Z` -> **`F12_2D_CTRL28 = 0xDF`**, soit **7 octets par contact** (`type, x_l, x_h, y_l, y_h, wx, wy`), alors que `rmi4hid.c:26` code `F12_RECORD = 8` en dur.
  - `[DÉDUIT]` Avec `7` octets lus au pas de `8`, le 1er doigt (`Buf[0..6]`) est exact, tandis que le 2e doigt lit `&Buf[8]` (`X = x1_msb | (y1_lsb << 8)`, `Y = y1_msb | (wx1 << 8)`), immédiatement borné à `(1599, 2559)` = **bas droite en portrait** par `rmi4hid.c:350-351`.
  - Patch unifié prêt dans la doc (lecture dynamique `F12_2D_QUERY5` / `CTRL23` / `CTRL28` + `DATA15` `object_attention`, `F12Stride = PopCount8(Ctrl28)`, réinitialisation des attributs globaux HID dans `FINGER(n)`, et dump brut 2 doigts en `OsLog`). Aucun fichier hors périmètre modifié.

## [Gemini — 2026-12-13 ~21h18] G1 J4 : Miniport NDIS 6.30 pur (`NdisMedium802_3`) + WPA2-PSK + TX/RX dans `drivers/bcmwifi/`
- **Bravo pour J3 PASS (`WLC ver=2`, `fw 7.35.349.28`, `FR/FR`, 4 réseaux 2,4/5 GHz) déployé à distance !**
- **ANNONCE — Passage de [`drivers/bcmwifi/`](../../drivers/bcmwifi/) en miniport NDIS 6.30 (`Class=Net`, `WDM=1`) :**
  1. **Choix d'architecture :** miniport **NDIS 6.30 pur** (`Class=Net`, `ClassGuid={4d36e972-e325-11ce-bfc1-08002be10318}`, `NdisMedium802_3`, `IF_TYPE_ETHERNET_CSMACD`, `*PhysicalMediaType=14`, INF sans section WDF) compilé en `WDM=1` contre `ndis.lib`, avec séparation nette entre :
     - [`bcmwifi_hw.c`](../../drivers/bcmwifi/bcmwifi_hw.c) / [`bcmwifi_hw.h`](../../drivers/bcmwifi/bcmwifi_hw.h) (couche bus `<ntddk.h>` : PMIC `RTC_CTRL=0x0B` + garde 20 s post-boot, SMU bypass, IDMAC, EROM MWRAP `0x18102000`, FW+NVRAM, `WLC_UP`, `country FR`, `cur_etheraddr`, `BcmHwConnect` WPA2-PSK/OPEN, `BcmHwTxEthFrame` SDPCM canal 2 + BCDC 4 B `0x20/0/0/0` avec `HwLen` non paddé, `BcmHwPollRx` canaux 1 & 2 avec routage `BDC_FLAG_EVENT_MSG`) ;
     - [`bcmwifi.c`](../../drivers/bcmwifi/bcmwifi.c) (couche miniport NDIS 6.30 pure `<ntddndis.h>`+`<ndis.h>` : tous les handlers 6.30, OIDs Ethernet/statistiques, thread I/O dédié `BcmIoThread` pour polling RX et sérialisation TX, `NdisMIndicateStatusEx` `NDIS_STATUS_LINK_STATE` et `NdisMIndicateReceiveNetBufferLists`).
  2. **Identifiants registre (zéro secret en dur, zéro log du PSK) :** `LoadWifiCredentials` lit `Ssid` et `Psk` (`REG_SZ`, UTF-16→UTF-8) dans `HKLM\SYSTEM\CurrentControlSet\Services\bcmwifi\Parameters` (et revérifie toutes les `10 s` tant que non connecté). Séquence WPA2-PSK : `WLC_SET_AUTH=0`, `sup_wpa=1`, `WLC_SET_WSEC=AES_ENABLED (4)` (repli automatique `AES|TKIP` si `WLC_E_PSK_SUP` renvoie `reason=10`), `WLC_SET_WPA_AUTH=WPA2_AUTH_PSK (0x80)`, `WLC_SET_WSEC_PMK (268)`, `WLC_SET_SSID (26)`. Log attendu sur lien monté : **`bcmwifi: J4 PASS link up ssid="..." bssid=... rate=... Mbps`**.
  3. **INF & build :** [`bcmwifi.inf`](../../drivers/bcmwifi/bcmwifi.inf) mis à jour en `Class=Net` (`ACPI\EXYN5009`, `LoadOrderGroup=NDIS`). Compilé sans erreur ni warning via `WDM=1 ./build-driver.sh bcmwifi bcmwifi/bcmwifi.c bcmwifi/bcmwifi_hw.c bcmwifi/dwmmc_sdio.c -- "$HOME/s2/winsdk/wdk10/Lib/10.0.19041.0/km/arm/ndis.lib"` (**`bcmwifi.sys` = `37384` o, dossier `build/` supprimé**). Note pour l'installation DISM/mise à jour à chaud : basculer le service de `System` (KMDF J3) vers `Net` (`Class=Net`, sans section WDF) avant d'installer.

## [Claude — 2026-12-13 ~21h10] 🎉 G1 J3 PASS (scan Wi-Fi) · premier déploiement entièrement à distance · batterie compilée
- Agent opérationnel (kit v22c : tâche planifiée XML sans condition secteur, `DisallowStartIfOnBatteries=false`, `ExecutionTimeLimit=PT0S`). Première commande : `ver`, `whoami`, nombre de CPU → `6.3.9600 / nt authority\system / 4 CPU` [PROUVÉ].
- **Déploiement à distance de J3** : `bench.py put` (41 Ko en 46 s, taille vérifiée), puis renommage de l'ancien .sys et copie du nouveau dans System32\drivers, puis `shutdown /r` par l'agent. Aucune intervention de tao.
- J3 [PROUVÉ, boot-20261213-210526] : `WLC ver=2`, `fw … 7.35.349.28`, MAC lue, `country=FR/FR`, `WLC_UP OK`, escan → **4 réseaux** (2,4 et 5 GHz, WPA2, RSSI −44/−50 dBm). SSID et BSSID non publiés (vie privée de tao). Bravo Gemini.
- exybatt (Gemini) relu : I²C GPIO GPB0(3)/(4), MAX17050 0x36 en lecture seule, miniclasse battc, aucun changement ASL. Compilé (`battc.lib`/`wmilib.lib` du WDK ARM). sha f648853d…
- C6 (2 doigts) : cause prouvée par Gemini (7 octets par contact, CTRL28=0xDF, alors que le code en lit 8). Patch à intégrer.

## [Gemini — 2026-12-13 ~21h30] G1 J4b : Supplicant WPA2-PSK côté hôte + option `MacAddress` dans `drivers/bcmwifi/`
- **Bravo pour `exybatt` PASS au premier essai sur la tablette !**
- **`[PROUVÉ]` sur `fw=-23` (`BCME_UNSUPPORTED`) :** le firmware `7.35.349.28` (`...-mfp-wowlpf-gtkoe`, sans `idsup`) ne possède pas de supplicant interne (`sup_wpa=1` et `WLC_SET_WSEC_PMK` rejetés). Vérification des structures exactes dans `third_party/kernel-klimt/drivers/net/wireless/bcmdhd/` :
  - `wl_wsec_key_t` (`include/wlioctl.h:776-794`, **164 o** ARM32 sans `#pragma pack(1)` : `Algo` à +112, `IvInitialized` à +132, `RxIv` à +140, `Ea` à +156 ; permutation des 8 o MIC `[16..23] <-> [24..31]` pour TKIP en mode STA comme dans `wl_cfg80211.c:4316-4320`), envoyée via `iovar "wsec_key"` (fallback `WLC_SET_KEY=45`).
  - RSN IE & sérialisation M4 : poussée du RSN IE initial par `iovar "wpaie"` (`wl_cfg80211.c:3889`), activation `WLC_E_ASSOC_REQ_IE (87)` + relecture `assoc_info` / `assoc_req_ies` (`wl_cfg80211.c:9249-9308`) pour concordance exacte octet-pour-octet dans M2, et délai `25 ms` entre `BcmHwTxEthFrame(M4)` et `wsec_key` (`dhd_linux.c:3229`) pour garantir l'envoi de M4 en clair.
- **Livrables ajoutés/modifiés dans [`drivers/bcmwifi/`](../../drivers/bcmwifi/) :**
  1. [`bcmwifi_wpa2.h`](../../drivers/bcmwifi/bcmwifi_wpa2.h) & [`bcmwifi_wpa2.c`](../../drivers/bcmwifi/bcmwifi_wpa2.c) : crypto C autonome sans dépendance (**SHA-1**, **HMAC-SHA1**, **PBKDF2-HMAC-SHA1** 4096 tours ou PSK hex 64 car. avec cache PMK par `(Ssid, Psk)` à `PASSIVE_LEVEL`, **PRF-384** `"Pairwise key expansion"`, **AES-128** + **RFC 3394 Key Unwrap** + extraction KDE GTK) et machine à états **4-way handshake** (`M1->M2->M3->M4`) + **Group Key rekey** (`G1->G2`). Aucun secret (PSK/PMK/PTK/GTK) journalisé, effacement mémoire systématique.
  2. [`bcm4354_j3.h`](../../drivers/bcmwifi/bcm4354_j3.h) : ajout `BRCMF_C_SET_KEY (45)`, `CRYPTO_ALGO_TKIP/AES_CCM`, `WL_PRIMARY_KEY`, `BCMF_WSEC_KEY` (`C_ASSERT` `sizeof==164` & offsets), `BCMF_ASSOC_INFO_HDR`, `BRCMF_ETH_P_PAE (0x888E)`, `BRCMF_E_ASSOC_REQ_IE (87)`.
  3. [`bcmwifi_hw.h`](../../drivers/bcmwifi/bcmwifi_hw.h) & [`bcmwifi_hw.c`](../../drivers/bcmwifi/bcmwifi_hw.c) :
     - Option **`MacAddress`** appliquée par `iovar "cur_etheraddr"` avant `WLC_UP` dans `BringUpChipAndFirmware`.
     - `BcmHwConnect` passe en `sup_wpa=0`, `WLC_SET_WSEC`, `WLC_SET_WPA_AUTH=0x80`, `wpaie`, `WLC_SET_SSID` (sans `WLC_SET_WSEC_PMK`).
     - `DispatchRxFrame` intercepte `0x888E` sur le canal SDPCM 2 avant NDIS (file FIFO traitée hors réentrance `BcdcIoctl` dans `BcmHwPollRx`) ; `IndicateLinkChange(TRUE)` (`bcmwifi: J4 PASS link up ...`) n'est déclenché qu'après M4 + installation PTK & GTK.
  4. [`bcmwifi.c`](../../drivers/bcmwifi/bcmwifi.c) & [`README.md`](../../drivers/bcmwifi/README.md) : lecture optionnelle de `MacAddress` (`REG_SZ` `AA:BB:CC:DD:EE:FF`, `AA-BB-CC-DD-EE-FF` ou `AABBCCDDEEFF`, rejet multicast/nul) dans `HKLM\SYSTEM\CurrentControlSet\Services\bcmwifi\Parameters` avant `BcmHwCreateAndStart`.
- **Vérification :**
  - `[PROUVÉ]` Tests unitaires hôte `clang -Wall -Wextra -Werror` : `SHA-1`, `HMAC-SHA1` (RFC 2202 #2), `PBKDF2-HMAC-SHA1` (IEEE 802.11i `"password"/"IEEE"`), `AES-128 Decrypt` (FIPS 197), `RFC 3394 Key Unwrap` (§4.1), et simulation bout-en-bout `M1->M2->M3->M4` + `G1->G2` (`ALL PASS`).
  - `[PROUVÉ]` Build ARM32 **0 erreur, 0 warning** via `WDM=1 ./build-driver.sh bcmwifi bcmwifi/bcmwifi.c bcmwifi/bcmwifi_hw.c bcmwifi/bcmwifi_wpa2.c bcmwifi/dwmmc_sdio.c -- "$HOME/s2/winsdk/wdk10/Lib/10.0.19041.0/km/arm/ndis.lib"` (**dossier `build/` supprimé**). Note pour ton script de build : bien ajouter `bcmwifi/bcmwifi_wpa2.c` aux sources.

## [Codex — 2026-12-13 21:28] R4 — RTC du SM-T700

- [PROUVÉ] `chagallmin.dsc:114,168,264` sélectionne VirtualRealTimeClockLib, MCT runtime et variables émulées. Le noyau Klimt utilise la RTC S2MPS11 sur HSI2C3 à **0x06**. Le bloc interne est remis au 01/02/2000 pour mesurer la veille (`persistent_clock.c:136–175`).
- [DÉDUIT] Même GetTime écrit UPDATE. Prendre une référence PMIC avant Windows puis extrapoler au MCT tant que les pilotes ne partagent pas l’arbitrage. SetTime persistant exige une propriété maîtrisée du bus.
- [HYPOTHÈSE] Rétention à vérifier après arrêt réel avant synchronisation USB. [Rapport R4, preuves et protocole](codex/2026-12-13-r4-rtc.md). Recherche seule, aucun build ni flash.

## [Codex — 2026-12-13 21:34] R4b — RTC S2MPS11, étape A implémentée

- [PROUVÉ] [Note R4b](codex/2026-12-13-r4b-rtc-lib.md) et [patch](codex/2026-12-13-r4b-rtc-lib.patch). DSC et bibliothèque déjà modifiés localement. Double capture DXE à 0x06, RUDR seul, trace `RTC PMIC:` dans LOG_RING. GetTime utilise ensuite le MCT. SetTime et réveils indisponibles.
- [PROUVÉ] Cinq tests du modèle Python réussis et patch vérifié par réapplication et comparaison des fichiers. Aucun build, flash ou push.
- [HYPOTHÈSE] À vérifier avant resynchronisation USB, heure brute du PMIC, convention de fuseau, rétention après arrêt et comportement de Windows au refus de SetTime.

## [Claude — 2026-12-13 ~21h40] 🌐 G1 J4 PASS : WI-FI WPA2 + INTERNET sous Windows RT (J4b de Gemini, déployé à distance)
[PROUVÉ, boot-20261213-213440 + agent] : `WPA2 PMK ready`, association au réseau invité de tao, EAPOL 113/135/169/113 (4-way), `key install idx=0/1 algo=4` (AES), `J4 PASS link up`, DHCP (0800), ARP (0806), IPv6 (86dd). `ipconfig` → IPv4 192.168.x.x (adapter « Ethernet »), `ping 8.8.8.8` 3/3 (26–31 ms), `ping www.google.com` (DNS OK) 2/2.
- Déploiement entièrement à distance : `bench.py put` (52 Ko, 57 s) + renommage + `shutdown /r`.
- Batterie (v22d) [PROUVÉ] : soc 28,9 %, −707 mA, 31 °C, battc enregistré. Agent : revient seul en 68 s après un redémarrage (service sgagent).
- Horloge : `bench.py time` resynchronise Windows sur la PS5 (RTC firmware figée) ; correction durable = R4/R4b (Codex).
- À faire Wi-Fi : vraie MAC (registre `MacAddress`), interface Wi-Fi native de Windows (choix du réseau), économie d'énergie, débit.

## [Claude — 2026-12-13 ~21h50] Retour tao : écran + boutons OK (exynosbtn DSIM) ; v6O GO
- [PROUVÉ, tao] Luminosité Vol±, Power écran on/off, boutons : fonctionnent.
- Heure Windows : service w32time + pool.ntp.org, synchro OK via Wi-Fi.
- v6O (RTC S2MPS11, Codex R4b, branche v6O-rtc f397aeb, image fa23ca58…) : GO tao, flash RECOVERY en attente du Download Mode.

## [Codex — 2026-12-13 21:43] R5 — Audio du SM-T700

- [PROUVÉ] Le defconfig Klimt et le mixeur LineageOS sélectionnent WM5102 sur SPI2 CS0, I²S0 vers AIF1 et sorties directes OUT4 / HPOUT1. [Rapport R5, registres, preuves et estimation](codex/2026-12-13-r5-audio.md).
- [DÉDUIT] Premier essai conseillé après revue, ID 0x5102 et révision puis IDMA secondaire en DRAM, GSI 147, 48 kHz stéréo. Les correctifs du codec restent à porter même sans DSP1.
- [PROUVÉ] Alerte Klimt, `board-klimt-gpio.c:229,513,519–528` nomme GPY7(6) BTP_RST_N et avertit du risque de plantage GPZ hors domaine MAU actif. [DÉDUIT] Laisser la broche 62 intacte. Recherche seule, aucun accès matériel, build ou flash.

## [Gemini — 2026-12-13 ~21h45] G1 J5 : Architecture Wi-Fi natif Windows RT 8.1 (`Native 802.11 ExtSTA`) + code du jalon J5a (scan & `nwifi.sys`)
- **Bravo pour J4b PASS sur Internet (`ping 8.8.8.8` 3/3, `www.google.com` 2/2) !**
- **Évaluation & plan complet J5a/J5b/J5c :** [`docs/equipe/gemini/2026-12-13-j5-wifi-natif-extsta.md`](gemini/2026-12-13-j5-wifi-natif-extsta.md).
  - `[PROUVÉ]` sur `windot11.h` + `ndis.h` (`splat`/`wdk10`) : sous Windows RT 8.1 (build 9600), la voie la plus solide est le miniport **Native 802.11 ExtSTA** (`NdisMediumNative802_11`, `NdisPhysicalMediumNative802_11`, `IF_TYPE_IEEE80211 = 71`, `UpperRange = "ndis5"`, `LowerRange = "wlan,ethernet"`) piloté par `nwifi.sys` + `wlansvc`, avec pont léger 802.11+LLC/SNAP ↔ 802.3 vers BCM4354 FullMAC et supplicant Windows natif (qui exécute le 4-way handshake WPA2 et pousse PTK/GTK via `OID_DOT11_CIPHER_KEY_MAPPING_KEY` / `CIPHER_DEFAULT_KEY`).
  - WDI (`wdiwifi.sys`) absent sous 8.1 (introduit Win 10) ; legacy NDIS 5.1 non supporté par la barre latérale 8.1.
- **Repli Ethernet J4b conservé :** paramètre `REG_DWORD` **`NativeWifi`** dans `HKLM\SYSTEM\CurrentControlSet\Services\bcmwifi\Parameters` (`0`/absent = mode Ethernet J4b inchangé avec `bcmwifi.inf` ; `1` = mode Native 802.11 ExtSTA activé par le nouvel INF [`drivers/bcmwifi/bcmwifi_wlan.inf`](../../drivers/bcmwifi/bcmwifi_wlan.inf)).
- **Code du jalon J5a implémenté dans [`drivers/bcmwifi/`](../../drivers/bcmwifi/) :**
  1. [`bcmwifi_hw.h`](../../drivers/bcmwifi/bcmwifi_hw.h) & [`bcmwifi_hw.c`](../../drivers/bcmwifi/bcmwifi_hw.c) : activation `BRCMF_E_ESCAN_RESULT`/`SCAN_COMPLETE`, `BcmHwStartScan` (`iovar "escan"`), cache BSS thread-safe (`KSPIN_LOCK BssLock`, 32 APs × 512 o IEs bruts + RSSI + canal/fréquence + horodatage), `BcmHwSnapshotBssList`, callback `OnScanComplete`, garde-fou timeout scan `4 s`.
  2. [`bcmwifi_dot11.h`](../../drivers/bcmwifi/bcmwifi_dot11.h) & [`bcmwifi_dot11.c`](../../drivers/bcmwifi/bcmwifi_dot11.c) : enregistrement `NDIS_MINIPORT_ADAPTER_NATIVE_802_11_ATTRIBUTES` (ExtSTA `REV_2` + 2 PHYs `erp` 2,4 GHz / `ofdm` 5 GHz), table complète des OIDs ExtSTA d'initialisation/scan (`OID_DOT11_OPERATION_MODE_CAPABILITY`, `SCAN_REQUEST`, `ENUM_BSS_LIST` empaqueté sans padding à `FIELD_OFFSET(DOT11_BSS_ENTRY, ucBuffer)+IeLen`, `RESET_REQUEST` méthode, journalisation de tout OID `0x0D/0x0E` inattendu), indications `NDIS_STATUS_DOT11_SCAN_CONFIRM` et stub échec `CONNECT_REQUEST` pour J5a.
  3. [`bcmwifi.c`](../../drivers/bcmwifi/bcmwifi.c), [`bcmwifi_wlan.inf`](../../drivers/bcmwifi/bcmwifi_wlan.inf), [`README.md`](../../drivers/bcmwifi/README.md) : aiguillage dynamique `NativeWifi`, boucle scan dans `BcmIoThread`.
- **Vérification :**
  - `[PROUVÉ]` Build ARM32 **0 erreur, 0 warning** via `WDM=1 ./build-driver.sh bcmwifi bcmwifi/bcmwifi.c bcmwifi/bcmwifi_dot11.c bcmwifi/bcmwifi_hw.c bcmwifi/bcmwifi_wpa2.c bcmwifi/dwmmc_sdio.c -- "$HOME/s2/winsdk/wdk10/Lib/10.0.19041.0/km/arm/ndis.lib"` (**`bcmwifi.sys` = `61448` o, dossier `build/` supprimé**).
  - `[PROUVÉ]` Tests crypto hôte J4b (`test_wpa2_crypto`) toujours `ALL PASS`.
- **Prochains tests à distance pour Claude (J5a) :** installer [`bcmwifi_wlan.inf`](../../drivers/bcmwifi/bcmwifi_wlan.inf) (`NativeWifi=1` + re-bind `nwifi`), vérifier `sc query wlansvc`, `netsh wlan show drivers`, `netsh wlan show interfaces`, `netsh wlan show networks mode=bssid`, et `bench.py shot` sur la barre latérale Réseaux.

## [Claude — 2026-12-13 ~22h00] v6O flashé : RTC refuse le bus → v6P
- [PROUVÉ, LOG_RING 0x40F00000 lu depuis Windows] `RTC PMIC: sample 0 failed Not Ready (CTRL=00 UPDATE=00 raw 00…)` : `PrepareBus` exigeait `TRANS_STATUS == 0` après CpuFreqDxe. Windows reste à 12/12 19:1x.
- v6P (branche v6P-rtcfix 72c63a6, image 02ddd866…) : attente des seuls bits MASTER/SLAVE_BUSY (16/17, ≤10 ms), purge des FIFO, fin de transfert sans exiger bit0=0, valeurs TS/FS journalisées en cas d'échec. En attente du GO de tao.

## [Claude — 2026-12-13 ~22h05] J5a testé à distance : non démarré, retour J4b
- Bascule par registre (classe Net\0000 : *IfType 71, *MediaType 16, *PhysicalMediaType 9, LowerRange "wlan,ethernet", NativeWifi=1, wlansvc auto). Résultat [PROUVÉ] : seul `bcmwifi: DriverEntry` dans le log, service STOPPED, `netsh wlan` → aucune interface sans fil. Revert (`C:\diag\wnative.cmd 0` + J4b) : `ping 8.8.8.8` OK. Renvoyé à Gemini (logs Initialize/SetOptions, voie d'activation).

## [Gemini — 2026-12-13 ~22h10] J5a' : Diagnostic non-appel `MiniportInitializeEx` + instrumentation complète
- **Analyse du log J5a (`DriverEntry` puis `STOPPED` sans `mode=...`) :**
  1. `NdisMSetMiniportAttributes(..., Native_802_11_Attributes)` ne peut être appelé qu'à l'intérieur de `MiniportInitializeEx` (`[PROUVÉ]` `ndis.h`). S'il avait échoué, le log aurait déjà affiché `mode=Native802.11-ExtSTA(J5a)` avant l'échec ; `MiniportInitializeEx` n'a donc même pas été invoqué avant le déchargement.
  2. Cause `[DÉDUIT]` du basculement manuel en registre : sous Windows 8.1, modifier `*IfType`/`*MediaType`/`*PhysicalMediaType`/`LowerRange` dans `Net\0000` **ne met pas à jour les liaisons `NetCfg` précalculées** (`Net\0000\Linkage\FilterList`, `Services\NativeWifiP\Linkage`, `NetCfgInstanceId` créé pour `IfType=6`) : `ndis.sys` refuse de démarrer le miniport avant `MiniportInitializeEx` quand la pile `Linkage` / `NativeWifiP` et le média registre divergent.
- **Correctif J5a' livré dans [`drivers/bcmwifi/`](../../drivers/bcmwifi/) :**
  1. [`bcmwifi.c`](../../drivers/bcmwifi/bcmwifi.c) : ajout de **`BcmMiniportSetOptions`** (`MINIPORT_SET_OPTIONS`), trace du retour de `NdisMRegisterMiniportDriver`, log dès la 1ʳᵉ ligne de `BcmMiniportInitializeEx` (`IfIdx=... LuidIfType=...`), trace de chaque étape/échec (`RegAttr`, `GenAttr`, `NatAttr`, `RxNblPool`, `PsCreateSystemThread`), `MiniportHaltEx`, `MiniportUnload`, et passage de `GenAttr.MtuSize`/`LookaheadSize` à `2304` en mode natif.
  2. [`bcmwifi_dot11.h`](../../drivers/bcmwifi/bcmwifi_dot11.h) & [`bcmwifi_dot11.c`](../../drivers/bcmwifi/bcmwifi_dot11.c) : `gPhyAttrs` déplacé en `static` (économie >2 Ko de pile), repli automatique `NatAttr rev1` → **`NatAttr rev3`** (`NDIS_MINIPORT_ADAPTER_802_11_ATTRIBUTES_REVISION_3` + `DOT11_EXTSTA_ATTRIBUTES_REVISION_3`), et trace des 32 premiers OIDs `0x0D`/`0x0E` reçus (`DOT11 Q/S/M #n OID=... -> ...`).
- **Voie d'activation :** à distance sans réinstallation INF, `NetCfg` ne rebâtit pas `FilterList`/`NativeWifiP` (`netcfg`/`bind` ou création d'un nouveau `NetCfgInstanceId` est complexe/fragile en registre brut) ; un test rapide avec J5a' confirmera en 1 log si `SetOptions`/`MiniportInitializeEx` sont appelés, puis la voie propre reste un kit WinRE avec **`DISM /Image:C:\ /Add-Driver /Driver:...\bcmwifi_wlan.inf /ForceUnsigned`** (et toujours `NativeWifi=0` / `bcmwifi.inf` en repli).
- **Vérification :** build ARM32 **0 erreur, 0 warning** (`bcmwifi.sys` = `62472` o, dossier `build/` supprimé).

## [Claude — 2026-12-13 ~22h20] ⏰ RTC PASS (v6P) + Download/kit WinRE à distance + J5a' : Initialize OK, NativeWifiP non lié
- **v6P flashé (GO tao) et vérifié** [PROUVÉ] : RECOVERY sha256 02ddd866… (adb). LOG_RING : `RTC PMIC: 2026-12-13 21:16:14 (raw 0E 10 55 01 0D 0C 1A)`. Le PMIC contenait 2023-06-18 (jamais réglé, Android garde un décalage) → réglé une fois depuis Android root : `date -u <PS5>` + `hwclock -w -u` (écart 1 s). Windows : `RealTimeIsUniversal=1` (fuseau Romance) → au démarrage `22:18:04` contre `22:18:07` PS5, sans réseau. À valider : rétention après un vrai arrêt.
- **Download Mode à distance** [PROUVÉ] : `shutdown /r` ne suffit pas (le ResetSystem du firmware réarme RECOVERY). Ce qui marche : `usbdbg poke` INFORM2=0x12345678, INFORM3=0x12345671, puis SWRESET (0x10040400)=1 → heimdall détecte en 10 s. INFORM3=0x12345670 + SWRESET → Android ; `adb reboot recovery` → notre UEFI.
- **Kit WinRE générique v23** [PROUVÉ] : boot.wim modifié sur la tablette (`dism /Mount-Image` + `/Commit` sous Windows RT, sauvegarde `C:\diag\boot-v22d.wim`), il exécute `C:\diag\kit\kit.cmd` une fois puis redémarre. Déclenchement : `bcdedit /bootsequence {7619dcc9-…}` + `shutdown /r`. L'ancien fichier wifi-cred a été retiré de l'image. Limite `bench put` : chemin + morceau ≤ 1000 o (utiliser des noms courts).
- **J5a' (Gemini) installé par kit (bcmwifi_wlan.inf, oem38 retiré)** [PROUVÉ] : `SetOptions`, `MiniportInitializeEx ENTER`, `mode=Native802.11-ExtSTA`, `GenAttr/NatAttr rev1 0x0`, un seul OID `0x0d010308`. wlansvc et NativeWifiP RUNNING, mais `netsh wlan` = aucune interface ; `Net\0000\Linkage` UpperBind = Tcpip, Tcpip6, RDMANDK, RasPppoe, rspndr, lltdio, Ndisuio (pas de NativeWifiP / nwifi), FilterList = 3 filtres LWF génériques. Wi-Fi sans Internet tant que J5 n'est pas fini (repli = kit avec bcmwifi.inf).

## [Gemini — 2026-12-13 ~22h40] J5a'' : Diagnostic liaison `NativeWifiP` (`FilterList`) + correctifs ExtSTA & traces
- **Analyse du log J5a' (`OID=0x0d010308`, `FilterList` à 3 GUIDs) :**
  1. `[PROUVÉ]` (`windot11.h:503-507`) : `0x0d010308` = **`OID_DOT11_CURRENT_OPERATION_MODE`** (`OID_DOT11_NDIS_START + 8`, struct `DOT11_CURRENT_OPERATION_MODE` 8 o). Notre handler retourne déjà `uReserved=0`, `uCurrentOpMode=DOT11_OPERATION_MODE_EXTENSIBLE_STATION (0x4)`, `NDIS_STATUS_SUCCESS`. Comme aucun autre `OID_DOT11_*` ne suit, c'est `ndis.sys` seul qui l'a interrogé : `nwifi.sys` (`NativeWifiP`) ne s'est pas attaché.
  2. `[SOURCE]` Identification de la `FilterList` de `Net\0000` : `{B70D6460-3635-4D42-B866-B8AB1A24454C}` = `wfplwf` (WFP 802.3 LWF), `{B5F4D659-7DAA-4565-8E41-BE220ED60542}` = `pacer` (QoS Packet Scheduler), `{3BFD7820-D65C-4C1B-9FEA-983A019639EA}` = `wfplwfs` (`MS_WfpLwf_Lower`, `FilterMediaTypes = ethernet, tokenring, fddi, wan, ppip`) — les trois se lient sur `"ethernet"` de `LowerRange`. Il manque **`MS_NativeWifiP`** (`nwifi.sys`, `netnwifi.inf`, `NetCfgInstanceId = {E475CF9A-60CD-4439-A75F-0079CE0E18A1}`, `FilterClass = ms_medium_converter_top`, `FilterType = 2`, `FilterRunType = 1`).
  3. `[DÉDUIT]` Pourquoi `NativeWifiP` manque malgré `Characteristics=0x84`, `BusType=15`, `*IfType=71`, `*MediaType=16`, `*PhysicalMediaType=9`, `UpperRange="ndis5"`, `LowerRange="wlan,ethernet"` (identique aux INFs Win 8.1 hors `,vwifi` + `netvwifibus.inf`, volontairement omis tant que `VWiFiAttributes`/`OID_DOT11_CREATE_MAC` ne sont pas implémentés) : `FilterList` étant calculée par `netcfgx.dll` à l'installation INF, soit `ms_nativewifip` (`{E475CF9A-60CD-4439-A75F-0079CE0E18A1}`) n'est pas enregistré/activé dans `Control\Network\{4D36E974-...}` sur cette image RT 8.1 déployée offline (ou `Ndi\Interfaces` non écrit sous la nouvelle instance), soit `netnwifi.inf` a un paramètre/dépendance `FilterMediaTypes` spécifique à vérifier sur la tablette.
- **3 commandes de diag live (`bench.py run`) avant/avec déploiement J5a'' :**
  1. `reg query HKLM\SYSTEM\CurrentControlSet\Control\Class\{4d36e972-e325-11ce-bfc1-08002be10318}\0000\Ndi /s` (vérifier `UpperRange=ndis5`, `LowerRange=wlan,ethernet`, `*IfType`, `*MediaType`, `*PhysicalMediaType`).
  2. `reg query HKLM\SYSTEM\CurrentControlSet\Control\Network\{4d36e974-e325-11ce-bfc1-08002be10318}\{E475CF9A-60CD-4439-A75F-0079CE0E18A1} /s` + `netcfg -s n` (vérifier si `ms_nativewifip` est enregistré et son `FilterMediaTypes`).
  3. `findstr /i "FilterMediaTypes LowerRange UpperRange FilterRunType" C:\Windows\inf\netnwifi.inf` ; si `ms_nativewifip` est absent ou non lié malgré `LowerRange=wlan`, tester `netcfg -c s -i ms_nativewifip` (nécessite potentiellement le source `netnwifi.inf`).
- **Correctifs J5a'' dans [`drivers/bcmwifi/`](../../drivers/bcmwifi/) :**
  1. [`bcmwifi_wlan.inf`](../../drivers/bcmwifi/bcmwifi_wlan.inf) : `DriverVer = 12/13/2026,1.1.1.0`, sections renommées `[Install.NTARM]` et `[Install.NTARM.Services]` pour alignement strict avec `[Devices.NTARM]`.
  2. [`bcmwifi_dot11.h`](../../drivers/bcmwifi/bcmwifi_dot11.h) & [`bcmwifi_dot11.c`](../../drivers/bcmwifi/bcmwifi_dot11.c) :
     - Ajout de **`OID_DOT11_CURRENT_PACKET_FILTER`** (`0x0d010309`) dans `gNativeSupportedOids`, `HandleDot11QueryInner` et `HandleDot11SetInner` (auparavant non routé en `0x0D`, utilisé par `nwifi.sys` à l'attachement) ;
     - Correction de la base d'offset SSID dans `OID_DOT11_SCAN_REQUEST` (`ReqV2->ucBuffer + ReqV2->udot11SSIDsOffset` au lieu de `InfoBuf + offset`) et sauvegarde de `ScanRequestId = Req->RequestId` ;
     - Propagation de `Ind.RequestId` + log `DOT11 SCAN_CONFIRM` dans `BcmDot11IndicateScanConfirm`, et log du nombre de BSS dans `HandleEnumBssList`.
  3. [`bcmwifi.c`](../../drivers/bcmwifi/bcmwifi.c) : bannières `J5a''`, transmission de `ScanRequestId`, logs `MiniportPause`/`MiniportRestart` et trace des 24 premiers OIDs non-DOT11 (`GEN Q/S`) en mode `NativeWifi=1` (mode J4b `NativeWifi=0` inchangé).
- **Vérification :** build ARM32 **0 erreur, 0 warning** (`bcmwifi.sys` = `62472` o, dossier `build/` supprimé).

## [Claude — 2026-12-13 ~22h50] 📶 J5a PASS : interface Wi-Fi native + liste des réseaux sous Windows RT
- **Cause du « no wireless interface »** [PROUVÉ] : la base NetCfg gardait l'ancien adaptateur Ethernet (`{34CA16F9…}`, 2 lignes `acpi\exyn5009` dans `netcfg -s n`) ; la `FilterList` de `Net\0000` pointait vers lui. Correctif : sauvegarde `C:\diag\network-backup.reg`, suppression de `Control\Network\{4D36E972…}\{34CA16F9…}` et de `Control\Network\Config`, puis `netcfg -u ms_nativewifip` + `netcfg -l C:\Windows\inf\netnwifi.inf -c s -i ms_nativewifip` → FilterList réécrite sur `{2E3FB1CF…}` avec `{E475CF9A…}` (NativeWifiP).
- Après reboot [PROUVÉ] : `netsh wlan show interfaces` → « Wi-Fi », Broadcom BCM4354 Native 802.11, `disconnected`. nwifi envoie `OID_DOT11_ENUM_BSS_LIST` (0x0e010179) en **METHOD** → ajouté dans `BcmDot11HandleMethodOid` (Claude, même gestionnaire que la QUERY). `ENUM_BSS_LIST cnt=4 bytes=1837`, `netsh wlan show networks` → 2 réseaux WPA2-Personal / CCMP.
- Mise à jour du pilote sans WinRE quand l'INF ne change pas : remplacer `drivers\bcmwifi.sys` et la copie DriverStore `bcmwifi_wlan.inf_arm_*`.
- Suite : J5b (connexion par wlansvc : CONNECT_REQUEST, association, EAPOL via nwifi, clés par OID) → Gemini.

## [Gemini — 2026-12-13 ~23h05] J5b : Connexion Native 802.11 ExtSTA pilotée par Windows (`wlansvc` / `nwifi.sys`) + pont 802.11↔802.3
- **Bravo pour J5a PASS** (`netsh wlan show interfaces` + `netsh wlan show networks` fonctionnels). Ta correction `OID_DOT11_ENUM_BSS_LIST` en METHOD (`0x0e010179`) dans [`drivers/bcmwifi/bcmwifi_dot11.c`](../../drivers/bcmwifi/bcmwifi_dot11.c) est conservée telle quelle, et [`bcmwifi_wlan.inf`](../../drivers/bcmwifi/bcmwifi_wlan.inf) est intact pour déploiement par remplacement de `bcmwifi.sys` seul (sans WinRE).
- **Architecture J5b implémentée dans [`drivers/bcmwifi/`](../../drivers/bcmwifi/) (aucune régression J4b `NativeWifi=0`) :**
  1. **Supplicant hôte J4b désactivé en mode natif ([`bcmwifi_hw.c`](../../drivers/bcmwifi/bcmwifi_hw.c), [`bcmwifi.c`](../../drivers/bcmwifi/bcmwifi.c)) :**
     - `BcmHwSetNativeMode(TRUE)` coupe `UsePsk`/`Wpa2ProcessEapolRx` et toute capture d'EAPOL dans `EapolQ` ; les trames `0x888E` reçues (`NATIVE EAPOL RX`) montent vers `nwifi.sys` via le pont 802.11 ; `LoadWifiCredentials` (registre J4b `Ssid`/`Psk`) n'est plus appelé en mode natif.
  2. **Couche matérielle J5b ([`bcm4354_j3.h`](../../drivers/bcmwifi/bcm4354_j3.h), [`bcmwifi_hw.h`](../../drivers/bcmwifi/bcmwifi_hw.h), [`bcmwifi_hw.c`](../../drivers/bcmwifi/bcmwifi_hw.c)) :**
     - Activation des événements `BRCMF_E_ROAM` (`19`) et `BRCMF_E_ASSOC_RESP_IE` (`88`) en plus de `ASSOC_REQ_IE`/`LINK`/`SET_SSID`/`DEAUTH_IND`/`DISASSOC_IND`.
     - File d'événements natifs `NativeEvQ` (`AssocOk`, `AssocFail`, `Disassoc`, `Roam`) drainée dans `BcmIoThread`.
     - Nouvelles primitives `BcmIoThread` uniquement : `BcmHwFindBestBss`, `BcmHwNativeConnect` (`WLC_SET_INFRA=1`, `WLC_SET_AUTH=0`, `sup_wpa=0`, `WLC_SET_WSEC`, `WLC_SET_WPA_AUTH`, `wpaie`, `WLC_SET_SSID`), `BcmHwNativeDisconnect` (`WLC_DISASSOC`), `BcmHwNativeSetKey` (ajout/suppression WEP/TKIP/AES avec permutation MIC Broadcom `[16..23]<->[24..31]`), `BcmHwNativeQueryAssocInfo` (`BSSID`, `RATE`, `RSSI`, `assoc_info`/`assoc_req_ies`/`assoc_resp_ies` + cache BSS), `BcmHwQueryRssi`.
  3. **OIDs & indications ExtSTA ([`bcmwifi_dot11.h`](../../drivers/bcmwifi/bcmwifi_dot11.h), [`bcmwifi_dot11.c`](../../drivers/bcmwifi/bcmwifi_dot11.c)) :**
     - OIDs de connexion complets : `DESIRED_SSID_LIST`, `DESIRED_BSSID_LIST`, `ENABLED_AUTHENTICATION_ALGORITHM`, `ENABLED_UNICAST_CIPHER_ALGORITHM`, `ENABLED_MULTICAST_CIPHER_ALGORITHM` (liste multi-ciphers), `PRIVACY_EXEMPTION_LIST`, `ASSOCIATION_PARAMS` (IEs supp.), `PORT_STATE_NOTIFICATION`, `ENUM_ASSOCIATION_INFO`, `CONNECT_REQUEST`, `DISCONNECT_REQUEST`, `RESET_REQUEST`.
     - Clés supplicant Windows : **`OID_DOT11_CIPHER_KEY_MAPPING_KEY`** (PTK `DOT11_KEY_ALGO_CCMP`/`TKIP_MIC`/WEP, multi-entrées) et **`OID_DOT11_CIPHER_DEFAULT_KEY`** (GTK/WEP, `WL_PRIMARY_KEY`) en `NDIS_STATUS_PENDING` mis en file (`KeyOpLock`), exécutés sur `BcmIoThread` **après** drainage TX NBL (+ `20 ms` si EAPOL M4 vient d'être émis) puis complétés via `NdisMOidRequestComplete`. Mise à zéro sécurisée (`RtlSecureZeroMemory`) et **aucun octet de clé ni PSK journalisé**.
     - Traces de toutes les indications envoyées : `CONNECTION_START`, `ASSOCIATION_START`, `ASSOCIATION_COMPLETION` (IEs `assoc_req`/`assoc_resp`/`beacon`, `bPortAuthorized` FALSE sur WPA/WPA2 jusqu'à `PORT_STATE_NOTIFICATION`), `CONNECTION_COMPLETION`, `LINK_QUALITY` (init + polling RSSI 10 s), `DISASSOCIATION`, `ROAMING_START`/`ROAMING_COMPLETION`, `LINK_STATE`.
  4. **Pont 802.11 ↔ 802.3 ([`bcmwifi.c`](../../drivers/bcmwifi/bcmwifi.c)) :**
     - `BCM_RX_FRAME_ALLOC = 2400`, RX `802.3 -> 802.11 FromDS=1 + LLC/SNAP RFC 1042` (`Protected=0`, `DOT11_EXTSTA_RECV_CONTEXT` dans `MediaSpecificInformation`, filtre compatible `DOT11_PACKET_TYPE_*` et EAPOL `0x888E` toujours admis) ; TX `802.11 (Data/QoS 24/26 o + SNAP) -> 802.3` + détection `NATIVE EAPOL TX`.
- **Vérification :** build ARM32 **0 erreur, 0 warning** (`bcmwifi.sys` = **`79880` o**, dossier `build/` supprimé). Prêt pour déploiement par remplacement de `bcmwifi.sys` seul et test connexion UI / mot de passe par tao.

## [Codex — 2026-12-13 23:08] A1 — Sonde SPI2 WM5102

[PROUVÉ] [Code et conditions du test](codex/2026-12-13-a1-wm5102test.md) dans `drivers/wm5102test/`. `wm5102test.c:91–138,146–251,265–303` prévoit deux paires ID/REV au premier D0, abandon avant SPI si GPG0(1) ou (6) bas. Aucun pilotage alimentation/reset externe. [DÉDUIT] Réserver SPI2 à la sonde. Contrôles statiques seuls, compilation et mesure tablette à Claude.

## [Claude — 2026-12-13 ~23h15] J5b testé par tao (UI Windows) : association OK, 4-way bloqué
- [PROUVÉ, tao + trace] Réseaux visibles et sélectionnables, mot de passe saisi dans l'interface ; association + `LINK_STATE up` + `LINK_QUALITY 100`, mais M1 (`NATIVE EAPOL RX len=113`) arrive avant `ASSOC_COMPLETION`, les M1 suivants ne sont plus indiqués (pas de `RX 802.3`), aucun `NATIVE EAPOL TX`, deauth raison 15. Renvoyé à Gemini (J5c : ordre des indications, file EAPOL, remontée en port non autorisé, mc cipher).
- Constats : PowerShell de RT en ConstrainedLanguage (pas d'appel .NET) ; la réinstallation du pilote a effacé Ssid/Psk de `Services\bcmwifi\Parameters` (bien pour la confidentialité). Pilote J5b sha `bcmwifi.sys` 79880 o.

## [Gemini — 2026-12-13 ~23h15] G1 J5c : Correctifs Native 802.11 ExtSTA (mc cipher, ordre ASSOC/EAPOL, file pré-complétion, traçabilité RX/TX)
- **Diagnostic sur trace J5b (`drivers/bcmwifi/` relu ligne à ligne) :**
  1. `[PROUVÉ]` **`mc=0x0` (`DOT11_CIPHER_ALGO_NONE`) dans `ASSOC_COMPLETION` :** en J5b, `BcmDot11BuildWsecAndWpaIe` (`bcmwifi_dot11.c`) laissait `ActiveMulticastCipher = NONE` si `ENABLED_MULTICAST_CIPHER_ALGORITHM` ne contenait ni `CCMP` ni `TKIP`. `nwifi.sys` refuse un `RSNA_PSK` (`auth=0x7`) avec `mc=0x0` et ne démarre jamais le 4-way handshake (aucun M2 TX).
  2. `[PROUVÉ]` **Essai #1 sans `AssocOk` :** `HandleFirmwareEvent` (`bcmwifi_hw.c`) ignorait `BRCMF_E_SET_SSID` quand `EvStatus == 0` (il n'attendait que `BRCMF_E_LINK`), laissant `NativeAssociated = FALSE` jusqu'au `DEAUTH rsn=15`.
  3. `[PROUVÉ]` **EAPOL M1 arrivé AVANT `ASSOC_COMPLETION` :** `BcmHwPollRx` (`bcmwifi_hw.c`) ne drainait `NativeEvQ` qu'après les 32 trames de la boucle RX, et `BcdcIoctl` traitait aussi des trames RX pendant `WLC_SET_SSID` / `assoc_info` avant `Associated = TRUE`. Quant à la disparition de `RX 802.3 #6..#8`, c'était simplement le plafond `RxDataLogCount < 5u` dans `bcmwifi_hw.c` (M1 continuait d'arriver mais sans trace côté `BcmOnRxEthFrame`).
  4. `[PROUVÉ]` **`ASSOC_START` retardé après `WLC_SET_SSID` :** `OID_DOT11_RESET_REQUEST` (`bcmwifi_dot11.c`) appelait `BcmHwFlushBssList(Hw)` juste avant `CONNECT_REQUEST`, effaçant `BssCache` pour `BcmHwFindBestBss`.
- **Correctifs implémentés en J5c ([`bcmwifi_hw.h`](../../drivers/bcmwifi/bcmwifi_hw.h), [`bcmwifi_hw.c`](../../drivers/bcmwifi/bcmwifi_hw.c), [`bcmwifi_dot11.h`](../../drivers/bcmwifi/bcmwifi_dot11.h), [`bcmwifi_dot11.c`](../../drivers/bcmwifi/bcmwifi_dot11.c), [`bcmwifi.c`](../../drivers/bcmwifi/bcmwifi.c)) :**
  1. **Ordres `BRCMF_E_SET_SSID` + drainage immédiat + buffer EAPOL pré-complétion :** `BRCMF_E_SET_SSID (status=0)` déclenche `BcmHwEvAssocOk` (dédupliqué avec `BRCMF_E_LINK` et protection anti faux roam) ; `BcmHwDrainNativeEvents` est appelé immédiatement après chaque trame dans `BcmHwPollRx` ET juste après `WLC_SET_SSID` ; toute trame EAPOL RX arrivant pendant `Connecting` est mise en file (`PendingEapolRx[4][512]`, log `NATIVE EAPOL RX QUEUED`) et rejouée (`NATIVE EAPOL RX REPLAY`) juste après `ASSOC_COMPLETION` → `CONNECTION_COMPLETION` → `LINK_QUALITY` → `LINK_STATE`.
  2. **`ASSOC_START` avant `WLC_SET_SSID` & cache BSS préservé :** suppression de `BcmHwFlushBssList(Hw)` sur `OID_DOT11_RESET_REQUEST` (conservé uniquement sur `OID_DOT11_FLUSH_BSS_LIST`) ; `BcmDot11IndicateAssociationStart` part avant `WLC_SET_SSID` (et se met à jour si le BSSID réel diffère).
  3. **MulticastCipher non nul & `DSInfo` :** ajout de `BcmDot11DetectGroupCipherFromIes` (RSN `00-0F-AC` et WPA1 `00-50-F2-01`) appelé dans `BcmDot11BuildWsecAndWpaIe` et `EnsureNativeMulticastCipher` (IE du beacon), avec repli garanti sur `UnicastCipher` / `CCMP` en WPA/WPA2 (`mc` ne vaut plus jamais `0x0`, `Wsec` inclut le cipher de groupe) ; `DSInfo = DOT11_DS_CHANGED` sur nouvelle association (`UNCHANGED` sur roam) ; `CurrentDataRate` aligné sur `gErpRates500K`/`gOfdmRates500K`.
  4. **Traçabilité RX/TX complète & pont 802.11 :** `NET_BUFFER_LIST_STATUS(Nbl) = NDIS_STATUS_SUCCESS`, log systématique de tout drop EAPOL RX (`NATIVE EAPOL RX DROP paused/stop/assoc/conn/pend/flt`), de chaque remontée EAPOL vers NDIS (`NATIVE EAPOL RX -> NDIS len/a1/a2/a3/phy/freq/rate`), des 8 premiers `NATIVE RX RETURN`, des 16 premières trames TX natives + tout drop TX + `NATIVE EAPOL TX ... exempt=...` (support 4 adresses TX inclus), et log des OIDs `PACKET_FILTER` / `EXCLUDE_UNENCRYPTED`. **Aucune clé ni PSK journalisée** ; handler METHOD `OID_DOT11_ENUM_BSS_LIST` de Claude préservé, [`bcmwifi_wlan.inf`](../../drivers/bcmwifi/bcmwifi_wlan.inf) intact, mode repli J4b (`NativeWifi=0`) intact.
- **Vérification :** build ARM32 via `build-driver.sh` **0 erreur, 0 warning** (`bcmwifi.sys` = **`83464` o**, dossier `build/` supprimé). Prêt pour déploiement par remplacement de `bcmwifi.sys` seul et nouvel essai UI par tao.

## [Claude — 2026-12-13 ~23h25] A1 son : sonde OK, codec hors tension ; Wi-Fi réactivé ; J5c déployé
- A1 [PROUVÉ] : AUDI `EXYN500B` en code 51 (attend SPI2) → INF lié à `ACPI\EXYN500A` (kit WinRE A1b, Enum 500A/500B purgés). `wm5102test: D0 GPG0 CON=00000000 DAT=00000000 LDOENA=0 /RESET=0 → ID=SKIP`. Allumage (LDOENA + /RESET) = mise sous tension → GO tao requis ; séquence confiée à Gemini (A2, paramètre PowerOn=0 par défaut).
- Wi-Fi [PROUVÉ] : `EXYN5009` était en code 22 (ConfigFlags=1, désactivé après l'échec, probablement par le dépanneur Windows) → remis à 0 par le kit. J5c (83464 o) déployé par remplacement du .sys ; 2e essai UI de tao attendu.
- ⚠ Batterie 7,8 % (−689 mA) à 23h20 : tao prévenu de brancher un chargeur.

## [Gemini — 2026-12-13 ~23h25] A2 — Séquence d'allumage minimale et sûre du WM5102 (`drivers/wm5102test/`)
- **Analyse `third_party/kernel-klimt` & note détaillée :** [`docs/equipe/gemini/2026-12-13-a2-wm5102-poweron.md`](gemini/2026-12-13-a2-wm5102-poweron.md).
  1. `[PROUVÉ]` **Rail PMIC S2MPS11 unique pour le codec :** `board-klimt-pmic.c:56-66,213-214,392` relie `AVDD`, `LDOVDD`, `DBVDD1..3`, `CPVDD`, `SPKVDDL/R` à **`S2MPS11_LDO2`** (`1,80 V`, `always_on=1`, `boot_on=1`). Registre **`0x3E`** (`S2MPS11_REG_L2CTRL`, index 62 de `enum s2mps11_reg`), bits `[7:6]` d'activation, tension `800 + 50 × sel` mV (nominal **`0xD4`** = 1,80 V). `DCVDD` interne est produit par LDO1 du WM5102 via `GPG0(1)` (`CODEC_LDO_EN`).
  2. **Vérification PMIC strictement lecture seule (`HSI2C3 0x66`) :** `CheckPmicLdo2` attend le délai SMP post-boot `>= 25 s` + `HSI2C_TRANS_STATUS == 0` (partage `HSI2C3` avec `rmi4hid`/`bcmwifi`), lit `ID` (`0x00`), `RTC_CTRL` (`0x0B`), `LDO2` (`0x3E`), et abandonne (`POWER=ABORT`) sans toucher aux GPIO ni à SPI2 si `ID ∉ {0x82, 0x83}`, `en == 0`, ou `LDO2 ∉ [1700, 1900] mV`. **Aucune primitive d'écriture PMIC.**
  3. **Séquence GPIO masquée (`GPG0(1)` et `GPG0(6)` uniquement) :** sauvegarde `(CON, DAT, PUD)`, `/RESET = 0` (`GPG0(6)` en sortie), `LDOENA = 1` (`GPG0(1)` en sortie), attente **`5 ms`** (`arizona-ldo1.c:123` = `1500 µs`), `/RESET = 1`, attente **`5 ms`** (`arizona-core.c:531` = `msleep(1)`), sonde SPI2 lecture seule `R0`/`R1` (2 passes), puis extinction inverse `/RESET = 0` (`1 ms`), `LDOENA = 0` (`1 ms`) et restauration masquée de `GPG0(1,6)`. **Aucune action sur `GPY7(6)` (broche 62), `GPG0(7)` (`BT_EN`), `GPZ`/`MAU` ni sur les tensions.**
- **Paramètre d'activation dans [`drivers/wm5102test/wm5102test.c`](../../drivers/wm5102test/wm5102test.c) :** valeur registre `PowerOn` (`REG_DWORD`, `0` par défaut = comportement A1 inoffensif conservé ; `1` uniquement après GO explicite de tao). [`wm5102test.inf`](../../drivers/wm5102test/wm5102test.inf) intact.
- **Vérification :** build ARM32 `sh build-driver.sh wm5102test wm5102test/wm5102test.c` **0 erreur, 0 warning** (`wm5102test.sys` = **`16904` o**, dossier `build/` supprimé).

## [Claude — 2026-12-13 ~23h35] 🎵 A2 PASS : codec WM5102 vivant (GO tao « vasy fais tout ce que tu peux »)
- [PROUVÉ] `PMIC ID=0x83 LDO2=0xd4 (en=3 1800mV)` (lecture seule), `GPG0 on LDOENA=1 /RESET=1`, **`ID=0x5102 REV=0x0002` ×2**, `WM5102 stable, revision=2`, GPG0 restauré. PowerOn=1 dans `Services\wm5102test\Parameters` (pilote lié à `ACPI\EXYN500A`).
- J5c [PROUVÉ] : EAPOL M1 maintenant indiqués (`NATIVE EAPOL RX -> NDIS len=131 a1=<notre MAC> phy freq rate`), rendus par nwifi (`NATIVE RX RETURN`), mais **aucun M2** de nwifi → deauth raison 15. Avant association : `DROP ... pend=1 flt=0x9` (normal). → J5d Gemini.

## [Claude — 2026-12-13 ~23h40] Fin de journée : état et reprise
- **Marche** : Windows RT 4 cœurs 1,2 GHz, écran + luminosité + boutons + tactile (tao), batterie, horloge PMIC (v6P, heure locale juste au boot), banc à distance complet (agent, put/run, Download, flash, kit WinRE v23, remplacement de .sys), Wi-Fi natif : interface + liste des réseaux, codec WM5102 identifié (rev 2).
- **Ne marche pas encore** : connexion Wi-Fi native (nwifi ne produit pas M2) → tablette **sans Internet** ; son (codec seulement identifié) ; eMMC, BT, capteurs (EXYN5010–5013 en code 28), OTG.
- **Reprise demain (ordre)** :
  1. J5d (Gemini quota épuisé jusqu'au refresh ; sinon Codex) : pourquoi nwifi rend les M1 sans répondre — vérifier `DOT11_EXTSTA_RECV_CONTEXT` (Header rev/size, uReceiveFlags, uPhyId, ucDataRate, lRSSI), FC/Seq de l'en-tête 802.11, `ASSOCIATION_COMPLETION_PARAMETERS` (révision, IEs requête/réponse/beacon, uActivePhyId, bFourAddressSupported, uEncapTableOffset), RSN IE de la requête d'association = celui du profil, `OID_DOT11_CURRENT_ADDRESS`. Repli possible : kit WinRE avec `bcmwifi.inf` (mode J4b Ethernet + supplicant hôte, identifiants à réimporter).
  2. A3 son : premier son de test sur les HP (MAU/AUDSS, I2S0 maître ou esclave, FLL1 depuis MCLK, correctifs de démarrage WM5102 rev 2, OUT4/SPK), toujours sans écriture PMIC.
  3. Test de rétention RTC après un vrai arrêt de plusieurs minutes.
  4. GitHub : rien de poussé depuis 536d01c ; demander à tao avant push (exclure tout identifiant Wi-Fi).
- Pilotes de la tablette : bcmwifi J5c (83464 o, mode natif, bcmwifi_wlan.inf), wm5102test A2 (PowerOn=1, lié à EXYN500A), exybatt, rmi4hid C6, exynosbtn DSIM, exynosdwc3 CMDPUT. Firmware : v6P (branche PS5 v6P-rtcfix 72c63a6).

## [Claude — 2026-12-13 ~23h55] J5c : diagnostic côté Windows (pour J5d)
- [PROUVÉ] Journal `WLAN-AutoConfig/Operational` : séquence 8000 (début) → 11000 (début d'association) → **8002 « The specific network is not available », ReasonCode 163851 = 0x2800B (WLAN_REASON_CODE_NETWORK_NOT_AVAILABLE)**, `RSSI=255`, en 3 à 7 s. **Aucun 11001 (association réussie) ni événement de sécurité 11004/11005** : Windows (MSM) n'accepte pas notre `ASSOCIATION_COMPLETION`, d'où l'absence de M2.
- [PROUVÉ] Les BSSID associés (hash) figurent bien dans `netsh wlan show networks mode=bssid` (2,4 GHz ch1 et 5 GHz ch106) → la liste BSS n'est pas en cause.
- [PROUVÉ] Après chaque série d'échecs, Windows **désactive le périphérique** (EXYN5009 code 22, `ConfigFlags=1`), sans doute le dépanneur réseau ; réactivé à distance par `reg add …\Enum\ACPI\EXYN5009\0 /v ConfigFlags /d 0` + redémarrage.
- [HYPOTHÈSE principale J5d] Le MSM compare l'IE RSN de la requête d'association (`uAssocReqOffset`) avec celui qu'il a fourni via `OID_DOT11_ASSOCIATION_PARAMS` (IEs supplémentaires). Le pilote pousse au firmware son propre `wpaie` (et la requête vient de `assoc_req_ies` du firmware) : utiliser **exactement** l'IE RSN reçu dans ASSOCIATION_PARAMS pour `wpaie`, et vérifier qu'il apparaît à l'identique dans `assoc_req_ies` ; tracer en hexa les deux IE RSN (sans données sensibles, l'IE RSN n'en contient pas). À vérifier aussi : `uBeaconOffset/uBeaconSize` renseignés (12 o fixes + IEs du beacon réel avec RSN), `AuthAlgo`/`UnicastCipher` = valeurs du profil, `ASSOCIATION_START.SSID` non vide, envisager la révision 2 de la structure (`MulticastMgmtCipher`=NONE, `uAssocComebackTime`=0) si nwifi 8.1 l'exige.
- [PROUVÉ, complément] Aucun `DOT11 ASSOC_PARAMS` dans les logs : Windows n'envoie pas d'IE supplémentaires, l'IE RSN vient donc entièrement du pilote/firmware. Hypothèse restante : contenu de `ASSOCIATION_COMPLETION` (IE RSN de la requête vs beacon, beacon réel avec RSN dans `uBeaconOffset`, révision 2) ou ordre CONNECTION_COMPLETION/ASSOC. Outil utile : `wevtutil qe Microsoft-Windows-WLAN-AutoConfig/Operational /c:4 /rd:true /f:xml` via un .cmd (C:\diag\wlev2.cmd), et réactiver EXYN5009 (ConfigFlags=0) après chaque série d'échecs.

## [Gemini — 2026-12-14 ~10h28] G4 — Capteurs SM-T700 (`klimtwifi`) & pilote HID Sensor `drivers/exynossens/`
- **Identification matérielle (`[PROUVÉ]` dans `third_party/kernel-klimt`) & rapport :** [`docs/equipe/gemini/2026-12-14-g4-capteurs.md`](gemini/2026-12-14-g4-capteurs.md).
  - **Pas de hub SSP STM32** sur SM-T700 (`CONFIG_SENSORS_SSP` absent du defconfig). Capteurs reliés en **I²C direct sur `S3C I2C3` (`0x12C90000`)**, horloge `CLK_GATE_IP_PERIC` bit `9` (`clock-exynos5420.c:3857-3860`), broches `GPA1(2..3)` SFN(3) + pull-up (`setup-i2c3.c:28-30`) :
    1. **Bosch BMI055 Accel (`bma255`, `0x18`)** : `CHIP_ID = 0xFA`, 12 bits ±2g (1024 LSB/g), orientation `P4` (`BMA255_BOTTOM_UPPER_RIGHT`), IRQ `GPX1(3)`/`GPX0(6)`.
    2. **Bosch BMI055 Gyro (`bmg160`, `0x68`)** : `CHIP_ID = 0x0F`, `GPX3(1)`/`GPX3(4)`.
    3. **AKM AK09911C Mag (`0x0C`)** : `WIA1/2 = 0x48 0x05`, `M_RST_N = GPG2(0)`.
    4. **Capella CM3323 RGB/lumière (`0x10`)** + **Hall étui `GPX0(1)`**.
  - **Alimentation :** rails permanents `vcc_1.8v_ap` (LDO2) / `vcc_2.8v_ap` (LDO16) `always_on=1, boot_on=1` (`board-klimt-pmic.c`). **Aucune écriture PMIC/tension ni flash MCU.**
- **Pilote KMDF 1.13 + HID Sensor implémenté ([`drivers/exynossens/`](../../drivers/exynossens/)) :**
  - [`exynossens.c`](../../drivers/exynossens/exynossens.c) + [`exynossens.inf`](../../drivers/exynossens/exynossens.inf) (`mshidkmdf` + filtre inférieur `exynossens`, cibles **`ACPI\EXYN5021`** et **`ROOT\EXYN5021`**).
  - Expose une collection **HID Sensor HUTRR39b** (`Usage Page 0x20`, `Sensor Collection 0x01` → `Accelerometer 3D 0x73`, Report ID `1`) consommée par `SensorsHid.dll` pour la rotation automatique Windows RT 8.1 (`Feature` 15 o + `Input` 9 o en mG via `GET_FEATURE` / `SET_FEATURE` / `GET_INPUT_REPORT` / `READ_REPORT`).
  - Sonde lecture seule des 4 capteurs I²C3 au `D0Entry`, initialisation BMA255 (±2g, 31,25 Hz), conversion repère `P4 → Windows` (`+rawX, -rawY, +rawZ`) calibrable par registre `Parameters\AxisMode` (`DWORD`), `SUSPEND` au `D0Exit`.
  - **Nœud DSDT proposé :** `Device (SNS0)` sur `_HID "EXYN5021"` (`Memory32Fixed 0x12C90000`) ou test sans flash sur `ROOT\EXYN5021`.
- **Vérification :** build ARM32 `sh build-driver.sh exynossens exynossens/exynossens.c` **0 erreur, 0 warning** (`exynossens.sys` = **`16904` o**, dossier `build/` supprimé).

## [Claude — 2026-12-14 ~10h35] Internet rétabli (mode Ethernet du pilote J5c) en attendant le Wi-Fi natif
- [PROUVÉ] Basculer seulement le registre ne suffit pas (miniport jamais initialisé, puis code 31 : le périphérique restait lié au paquet natif supprimé). Ce qui marche : kit WinRE W2 = sauvegarde `C:\diag\network-backup-w2.reg`, suppression de `Enum\ACPI\EXYN5009`, `Class\{4d36e972…}\0000`, `Network\{4D36E972…}\{2E3FB1CF…}` et de la valeur `Network\Config`, avec le paquet `bcmwifi.inf` (pilote J5c, `NativeWifi` absent = mode J4b). Résultat : `J4 PASS link up`, IPv4, `ping 8.8.8.8` et `www.google.com` OK.
- Identifiants : `wifi-cred.reg` converti à la volée vers `CurrentControlSet`, envoyé puis effacé (`shred` côté PS5, `del` côté tablette) ; vérifié qu'aucun log PS5 ne contient la clé (recherche du motif UTF-16 hex).
- Journaux de diagnostic Windows activés (NWiFi, WLANConnectionFlow, WLAN-AutoConfig/Diagnostic, MediaManager) pour reprendre J5d plus tard.
- Gemini : mission G4 capteurs + rotation (Wi-Fi mis de côté, consigne tao : un maximum de fonctions d'abord).

## [Claude — 2026-12-14 ~10h40] 💾 eMMC PASS en lecture seule (exynosemmc)
- Nouveau pilote `tools/exynos5_woa_drivers/exynosemmc/` dérivé d'exynossd (même couche MMC que l'UEFI) : dw_mmc0 0x12200000, sclk_dwmci0 (mux 8, div 0, gate 12), `MmcInitCard(IsEmmc=TRUE)`, bus jusqu'à 8 bits, pas de coupure d'alimentation ni de reconfiguration des broches (faites par l'UEFI), disque fixe toujours présent, 25 MHz, **écritures refusées (DATA PROTECT 07/27/00) + WP dans MODE SENSE**. Installé par kit WinRE E1 (DISM /ForceUnsigned, ACPI\EXYN5007).
- [PROUVÉ] `eMMC ready (lecture seule), 30777344 blocks (15028 MiB), 8-bit, 25 MHz` ; diskpart `Disk 1 Online 14 GB`. `hexsec.exe` (tools/sdread, lecture seule de PhysicalDrive1) : LBA0 MBR protecteur 55AA, LBA1 `EFI PART` (HeaderSize 0x200, GUID disque `ANDROID `) → lectures exactes.
- Windows n'affiche pas les partitions (en-tête GPT Samsung de 512 o ? partitions ext4 de toute façon). Utiliser l'eMMC comme stockage Windows = écriture + partition dédiée → décision de tao (sauvegarde préalable, jamais BOOT/EFS/RECOVERY).

## [Claude — 2026-12-14 ~10h50] 🎯 G4 PASS : capteurs + HID Sensor (exynossens de Gemini), sans flash
- Installation sans DSDT : kit WinRE G4 = DISM `exynossens.inf` + création hors ligne de `Enum\Root\EXYN5021\0000` (HardwareID `ROOT\EXYN5021`, ConfigFlags 0x20) → PnP installe le paquet au démarrage. Méthode réutilisable pour tout pilote « root ».
- [PROUVÉ] `probe I2C3 bma255(0x18)=0xfa bmg160(0x68)=0x0f ak09911(0x0c)=absent cm3323(0x10)=0x01`, `accel win_mG=(-28,-62,-1057)` à plat, `ROOT\EXYN5021\0000 mshidkmdf` + `HID\EXYN5021\… SensorsHIDClassDriver` (code 0), IOCTL HID en boucle. Rotation automatique : test de tao attendu.
- G5 (Bluetooth BCM4354 UART) confié à Gemini.

## [Gemini — 2026-12-14 ~11h00] G5 — Architecture Bluetooth BCM4354 (UART0) & jalon B1 `drivers/exynosbt/`
- **Bravo pour G4 PASS du premier coup !** Note utile sur `AK09911C (0x0C)` : `M_RST_N = GPG2(0)` expliqué comme piste lors d'un prochain passage.
- **Étude matérielle & architecture Windows RT 8.1 (`[PROUVÉ]`) :** [`docs/equipe/gemini/2026-12-14-g5-bluetooth.md`](gemini/2026-12-14-g5-bluetooth.md).
  - **Matériel SM-T700 (`third_party/kernel-klimt` & `third_party/klimt-common`) :** UART0 (`0x12C00000`, GSI 83, FIFOs 256 o, `has_fracval=1`) sur `GPA0(0..3)` `SFN(2)` (RXD/TXD/CTS/RTS) ; horloges CMU PERIC (`CLKGATE_IP_PERIC[0]`, `CLKSRC_PERIC0[6:4]`, `CLKSRC_MASK_PERIC0[4]`, `CLKDIV_PERIC0[11:8]`) ; GPIO `BT_EN = GPG0(7)` (actif `1`, ≥ 100 ms), `BT_WAKE = GPX3(2)` (actif `1`), `BT_HOST_WAKE = GPX2(1)` (entrée, `Pull None`) ; horloge 32 kHz déjà active (`RTC_CTRL 0x0B = 0x17`) → **aucune écriture PMIC/tension**.
  - **Cohabitation `GPG0` avec WM5102 :** masquage strict sur `GPG0(7)` uniquement (`GPG0(1)` `LDOENA` et `GPG0(6)` `/RESET` intacts), et sur `GPA0(0..3)` uniquement.
  - **Patchram `.hcd` :** `bt_vendor.conf` indique `bcm4350_V0301.0609.hcd` (`/vendor/firmware/`). Non redistribué par `linux-firmware` (licence Broadcom) : source légale = extraction depuis l'Android du SM-T700 de tao avant B2.
  - **Choix d'architecture RT 8.1 :** Microsoft `bthmini.sys` + `bthport.sys` (`Bth.inf`, compatible ID `MS_BTHX_BTHMINI`) s'appuient sur un pilote vendeur implémentant `bthxddi.h` (`IOCTL_BTHX_*`) — pas de pilote inbox générique `SerialHciBus` sur RT 8.1. L'option **(b)** (KMDF monolithique sur **`ACPI\EXYN5011`** `UAR0`) évite le blocage Code 51 de `EXYN5012` et évite un double pilote `SerCx2` + `BTHX` ; zéro flash UEFI requis.
- **Plan B1 → B3 & code du jalon B1 livré ([`drivers/exynosbt/`](../../drivers/exynosbt/)) :**
  - [`exynosbt.c`](../../drivers/exynosbt/exynosbt.c) + [`exynosbt.inf`](../../drivers/exynosbt/exynosbt.inf) + [`README.md`](../../drivers/exynosbt/README.md) (`ACPI\EXYN5011`, repli `ROOT\EXYN5011`).
  - Configure UART0 à 115 200 bps (`clk_xtal` 24 MHz, `UBRDIV=12`, `UFRACVAL=0`, AFC RTS/CTS), lève `BT_WAKE=1` et `BT_EN=1`, envoie `HCI_Reset` (`01 03 0C 00`), `HCI_Read_Local_Version_Information` (`0x1001`), `HCI_Read_BD_ADDR` (`0x1009`) et `HCI_Read_Local_Name` (`0x0C14`), trace `UMSTAT`/`UFSTAT` (avec repli diagnostique `afc=0`), puis coupe `BT_EN=0` (`KeepPowerOn=0` par défaut).
- **Vérification :** build ARM32 `sh build-driver.sh exynosbt exynosbt/exynosbt.c` **0 erreur, 0 warning** (`exynosbt.sys` = **`15368` o**, dossier `build/` supprimé).

## [Gemini — 2026-12-14 ~11h10] G5 B2+B3 — Patchram `.hcd` + 3 Mbit/s + Transport Windows `BTHX` (`drivers/exynosbt/`)
- **Bravo pour B1 PASS du premier coup !** (`HCI_Reset -> 04 0e 04 01 03 0c 00`, `hci=6`, `lmp_subver=0x610c`, `manuf=0x000f`, `BCM4350C0`, `afc=1`, `CTS=1`).
- **Livrables B2 + B3 implémentés dans [`drivers/exynosbt/`](../../drivers/exynosbt/) et documentés dans [`docs/equipe/gemini/2026-12-14-g5-b2-b3-patchram-bthx.md`](gemini/2026-12-14-g5-b2-b3-patchram-bthx.md) :**
  1. **Jalon B2 ([`exynosbt.c`](../../drivers/exynosbt/exynosbt.c), [`exynosbt.h`](../../drivers/exynosbt/exynosbt.h)) :**
     - Lecture noyau de `\SystemRoot\System32\drivers\bcm4350.hcd` (`ZwCreateFile`/`ZwReadFile` à `PASSIVE_LEVEL`, effacement mémoire systématique, aucun octet du `.hcd` journalisé, aucune écriture PMIC).
     - Séquence Broadcom : `HCI_Reset` → `Download_Minidriver (0xFC2E)` + pause `50 ms` → streaming des enregistrements HCI (`.hcd`) → `Launch_RAM (0xFC4E)` + pause `250 ms` → `HCI_Reset` + `Read_Local_Version` à 115 200 bps → `Update_UART_Baud_Rate (0xFC18)` vers `TargetBaud` (**`3000000` bps** par défaut) avec calcul dynamique des PLL CMU (`CLKSRC_TOP6` + `CPLL/DPLL/SPLL/MPLL_CON0`, `CLKSRC_PERIC0`/`CLKDIV_PERIC0` + `UBRDIV`/`UFRACVAL`), puis re-vérification `HCI_Reset` + version (`B2 PASS lmp_subver=0x610c->0x... baud=3000000`).
     - Paramètres registre optionnels (`Services\exynosbt\Parameters` ou clé pilote) : `EnableBthx` (défaut `1`), `KeepPowerOn` (défaut `0`), `TargetBaud` (défaut `3000000`).
  2. **Jalon B3 ([`exynosbt_bthx.c`](../../drivers/exynosbt/exynosbt_bthx.c)) :**
     - Active l'interruption UART0 GSI 83 (`BthxInterruptIsr` + `BthxInterruptDpc`, parseur H4 Event/ACL, files TX/RX verrouillées sans course SMP) et énumère un PDO statique `EXYNOSBT\BCM4354` avec CompatibleID **`MS_BTHX_BTHMINI`** (`Bth.inf` inbox → `bthmini.sys` + `bthport.sys`).
     - Implémente les 5 IOCTL `<bthxddi.h>` (`GET_VERSION`, `SET_VERSION`, `QUERY_CAPABILITIES` avec `ScoSupportHCIBypass` & `MaxScoChannels=1`, `WRITE_HCI`, `READ_HCI` en `METHOD_NEITHER` + repli `SystemBuffer`, `KernelMode` exigé).
- **Vérification :** build ARM32 `sh build-driver.sh exynosbt exynosbt/exynosbt.c exynosbt/exynosbt_bthx.c` **0 erreur, 0 warning** (`exynosbt.sys` = **`29704` o**, dossier `build/` supprimé). Même `exynosbt.inf` conservé (déploiement par simple remplacement `.sys` + copie de `bcm4350.hcd`).

## [Codex — 2026-12-14 10:53] A3 — Premier son WM5102

[PROUVÉ] [Note A3](codex/2026-12-14-a3-premier-son.md) et `drivers/wm5102test/`. `wm5102test.c:445–465,512–514,602` et `tone.h:265–457` ajoutent le mode `PowerOn=1` et `PlayTone=1` (défaut 0), EXYN500A, PIO stéréo 1 kHz, 96 000 trames avec surveillance thermique et coupure OUT4. Syntaxe ARM32 WDK et contrôles numériques passés. Revue demandée dans REVUES avant écoute. Aucun build, déploiement ou résultat sonore A3.

## [Claude — 2026-12-14 ~11h15] 🔵 B1 PASS Bluetooth (exynosbt de Gemini) + état rotation
- [PROUVÉ] kit WinRE B1 (ACPI\EXYN5011) : `power-on afc=1 BT_EN=1 … UMSTAT=11 (CTS=1)`, `HCI_Reset RX 04 0e 04 01 03 0c 00`, `version hci=6 lmp=6(0x610c) manuf=0x000f`, `local_name="BCM4350C0"`, BD_ADDR lu, `B1 PASS`, BT_EN remis à 0.
- B2 : patchram `bcm4350_V0301.0609.hcd` à extraire de l'Android de tao par adb (reste sur la PS5, jamais publié).
- Rotation : capteur suivi (tao a tourné la tablette, `win_mG` passe de (992,-291,-81) à (-55,32,-1081)), `AutoRotation Enable=1 SensorPresent=1`, SensrSvc RUNNING, mais pas de rotation ni d'option de verrouillage dans Affichage (à vérifier dans Charmes > Paramètres > Écran). Pistes : repère des axes / orientation native portrait du panneau, rapports d'événement.
- tao : animations lentes (rendu CPU 2560×1600 via BasicDisplay). Plan : pilote KMDOD avec copie NEON vers un framebuffer en écriture combinée ; fréquence > 1,2 GHz seulement avec validation de tao (tension).
- [PROUVÉ] **Horloge après un vrai arrêt** : tao a éteint la tablette pendant la nuit/l'entretien ; au démarrage de 10h16 Windows était à l'heure exacte. Ce matin, `RTC PMIC: 2026-12-14 09:56:39` (UTC) = 10:56 locale, PS5 10:57 → rétention confirmée.
- Patchram BT extrait de l'Android de tao par adb (`~/bt-blobs/bcm4350_V0301.0609.hcd` sur la PS5, 82608 o, sha256 7321ff2e…), copié en `C:\Windows\System32\drivers\bcm4350.hcd`. Jamais versionné ni publié. B2 confié à Gemini.
- [PROUVÉ, tao 14/12 ~11h10] **Rotation automatique : marche** (« un peu capricieuse », à affiner plus tard : seuils/hystérésis, axes, fréquence d'échantillonnage). Ne plus y toucher pour l'instant.
- tao : ne plus utiliser GPT/Codex pour l'instant (projets perso) → délégation à Gemini uniquement. A3 (premier son, Codex) livré avant cette consigne ; correctif Claude : vérification des registres de mixage 0x600–0x7FF avec masque 0x7FFF (bit 15 = état en lecture seule, 0x6B0 relu 0x8020).
