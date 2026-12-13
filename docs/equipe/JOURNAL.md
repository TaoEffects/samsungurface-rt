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

