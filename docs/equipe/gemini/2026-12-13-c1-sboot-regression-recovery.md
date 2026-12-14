# C1 / S-Boot — Analyse urgente : allumage Power seul démarre l'UEFI en écran noir depuis v6H

**Date :** 13 décembre 2026  
**Auteur :** Gemini (analyse indépendante + recoupement avec [R2 de Codex](../../../docs/equipe/codex/2026-12-13-r2-sboot-boot-mode.md))  
**Statut :** Bloquant pour la coexistence Android / Windows RT — test discriminant `T1b` sans flash proposé avant toute modification de firmware.

---

## 1. Diff exact de v6H (`[PROUVÉ : git show 536d01c]`)

La régression est apparue dès `v6H` (puis conservée dans `v6I`, `v6J`). Par rapport à `v6F`, `v6H` ne modifie que deux fichiers :

1. [`firmware/Exynos5420Pkg/AcpiTables/Facp.aslc#L54-L58`](../../../firmware/Exynos5420Pkg/AcpiTables/Facp.aslc#L54-L58) :
   - Active `EFI_ACPI_6_0_RESET_REG_SUP` (`ResetReg = SystemMemory 32-bit DWORD @ 0x10040400` PMU `SWRESET`, `ResetValue = 1`).
2. [`firmware/Exynos5420Pkg/Library/ExynosResetLib/ExynosResetLib.c`](../../../firmware/Exynos5420Pkg/Library/ExynosResetLib/ExynosResetLib.c) :
   - Lignes `62` et `71` : `ResetCold()` et `ResetWarm()` appellent désormais `ExynosSwReset(INFORM2_NO_LPM, REBOOT_MODE_RECOVERY)` (`INFORM2 = 0x12345678`, `INFORM3 = 0x12345674`).
   - Lignes `172–173` : **`ExynosResetLibConstructor()`** pré-écrit à chaque démarrage :
     ```c
     MmioWrite32 (mPmuBase + EXYNOS_PMU_INFORM2, INFORM2_NO_LPM);                      // 0x12345678
     MmioWrite32 (mPmuBase + EXYNOS_PMU_INFORM3, REBOOT_MODE_PREFIX | REBOOT_MODE_RECOVERY); // 0x12345674
     ```
   - Lignes `76–88` : `ResetShutdown()` baisse `PS_HOLD_CONTROL` (`0x1004330C`, bit 8 = 0), attend `POWER_OFF_SPINS = 200000000`, puis si le CPU tourne encore (câble USB / chargeur), exécute `ExynosSwReset(INFORM2_LPM = 0, REBOOT_MODE_NONE = 0x12345670)`.

> **[PROUVÉ]** `ExynosResetLibConstructor` annule directement l'effacement fait plus tôt en PEI/SEC par [`chagalllteLib.c#L189`](../../../firmware/Exynos5420Pkg/Library/chagalllteLib/chagalllteLib.c#L189) (`INFORM3 = 0x12345670`), et rend obsolète [`KlimtRescue.c#L49-L57`](../../../firmware/Exynos5420Pkg/Applications/KlimtRescue/KlimtRescue.c#L49-L57) (qui écrit `0x12345670` puis appelle `ResetCold`, qui réécrit `0x12345674` !).

---

## 2. Comment S-Boot décide Normal (`BOOT` p9) vs Recovery (`RECOVERY` p10) sur Samsung Exynos 5420

D'après le noyau Samsung SM-T700 / Exynos 5420 (`arch/arm/mach-exynos/sec-reboot.c` et `include/mach/regs-pmu.h`) `[SOURCE]` et l'historique du projet `[PROUVÉ]` :

| Signal / Registre | Rôle exact dans S-Boot & le noyau Samsung | Adresse / Valeurs |
|---|---|---|
| **Boutons physiques** | Prioritaires sur `INFORM` si maintenus au démarrage : `Power+Vol++Home` = Recovery complet (écran + USB initialisés), `Power+Vol-+Home` = Download. | `GPX0DAT (0x13400C04)` bits 2/3/5 (`0` = appuyé), `GPX2DAT (0x13400C44)` bit 2 |
| **PMU `INFORM3`** | Mot de commande reboot (`sec-reboot.c`) `[SOURCE]`. | `0x1004080C` : `0x12345670` = NONE (normal), `0x12345671` = DOWNLOAD, `0x12345674` = RECOVERY |
| **PMU `INFORM2`** | Inhibe ou autorise le mode charge hors-ligne (LPM) `[SOURCE]`. | `0x10040808` : `0x12345678` = `NO_LPM` (démarrer l'OS), `0x00000000` = `LPM` (si chargeur branché) |
| **PMU `RST_STAT`** | Cause matérielle du dernier reset (`resetreason.c`) `[SOURCE]`. | `0x10040404` : bit 29 `SWRESET`, bit 28 `WRESET`, bit 20 `SYS_WDTRESET`, bit 16 `PINRESET` (cold boot) |
| **`PS_HOLD_CONTROL`** | Bit 8 maintenu à 1 par le SoC pour garder le PMIC `S2MPS11` allumé ; le passage à 0 coupe l'alimentation `[SOURCE]`. | `0x1004330C` bit 8 |
| **`param` / `misc` BCB** | Le chemin `sec_reboot(..., "recovery")` Samsung écrit **uniquement `INFORM3 = 0x12345674`** (aucune écriture `param`/`misc`), mais S-Boot peut aussi consulter un BCB `misc` ou un compteur d'échec `BOOT` s'il existe `[DÉDUIT / HYPOTHÈSE]`. | eMMC partitions `param` / `misc` (non modifiées par nous) |

---

## 3. Pourquoi la contre-preuve `INFORM3=0x12345670` + Arrêter → Power (toujours UEFI noir) n'innocente PAS v6H

Claude a constaté qu'en réécrivant `INFORM3 = 0x12345670` sous Windows par `usbdbg`, puis en faisant **Arrêter**, puis en appuyant sur **Power**, la tablette montre brièvement le logo Samsung puis lance encore **notre UEFI en écran noir**. Pourquoi est-ce encore explicable — et que faut-il trancher ?

### Hypothèse H1 (`[DÉDUIT]`, très probable) : `INFORM2=0x12345678` non remis à 0 et/ou `ResetCold`/`SWRESET` tardif après fermeture USB
1. Par `usbdbg`, seul `INFORM3` a été remis à `0x12345670`. **`INFORM2 (0x10040808)` est resté à `0x12345678`** (`NO_LPM`) écrit par `ExynosResetLibConstructor()`.
2. Lors de **Arrêter** sous Windows, deux choses peuvent se produire **après** la fermeture de `exynosdwc3` (donc invisibles dans le log USB) :
   - **H1a :** Si le câble USB/chargeur est branché ou si `S2MPS11` met plus de `POWER_OFF_SPINS` (~0,5 s) à couper `PS_HOLD`, `ResetShutdown()` sort de sa boucle et appelle `ExynosSwReset(0, 0)` (puis reboot immédiat).
   - **H1b :** Si un pilote/ACPI déclenche `ResetCold()` (ou un bugcheck/watchdog à l'arrêt) pendant la phase finale après l'arrêt USB, **`ResetCold()` dans `v6H` réécrit silencieusement `INFORM3 = 0x12345674` (RECOVERY) !** En `v6F` (avant `v6H`), `ResetCold()` écrivait `0x12345670` (NONE), donc tout crash ou reset à l'arrêt repartait sur Android au lieu de boucler dans UEFI.
3. Enfin, sur Exynos 5420, tant que la batterie est connectée et que `VDD_ALIVE` du `S2MPS11` reste alimenté (ou s'il y a eu warm reset au lieu d'une vraie coupure PMIC), **les registres `PMU INFORM0..7` survivent**. En recovery logiciel (reset via `INFORM3 = 0x12345674` sans touche `Vol+`), il est déjà documenté dans [`docs/49-HANDOFF-REPRISE-COMPLETE.md#L46`](../../../docs/49-HANDOFF-REPRISE-COMPLETE.md#L46) et `JOURNAL.md:55` que **S-Boot emprunte le chemin court et laisse notre UEFI avec un écran noir**.

### Hypothèse H2 (`[HYPOTHÈSE]`, à vérifier si T1b échoue) : S-Boot lance p10 même avec `INFORM3 = 0x12345670`
Il existe une autre possibilité si même un `SWRESET` direct avec `0x12345678 / 0x12345670` atterrit sur UEFI :
- Soit une partition eMMC (`misc` BCB `boot-recovery`, ou `param`) contient désormais un drapeau `recovery` résiduel (p. ex. posé par S-Boot / Android lors d'un échec antérieur),
- Soit `BOOT` (p9) a échoué à démarrer (vérification ou timeout) et S-Boot se rabat automatiquement sur `RECOVERY` (p10),
- Soit un autre registre PMU (`INFORM0/1/4..7`) ou le PMIC force S-Boot en p10.

---

## 4. Test discriminant unique `T1b` (10 secondes, ZERO flash, tranche H1 vs H2)

Depuis une session Windows en cours où `usbdbg` répond (`PONG`) :

### Étape A — Lire l'état réel avant tout reset
Lire ces registres via `usbdbg` :
- `0x10040404` (`RST_STAT`)
- `0x10040800` .. `0x1004081C` (`INFORM0` .. `INFORM7`)
- `0x13400C04` (`GPX0DAT` : bit 2 = `Vol+`, bit 3 = `Vol-`, bit 5 = `Home` — doivent être à `1` = relâchés)
- `0x13400C44` (`GPX2DAT` : bit 2 = `Power` — doit être à `1` = relâché)

### Étape B — Court-circuiter totalement Windows et `ExynosResetLib`
Écrire et relire via `usbdbg` :
1. `WRITE32 0x10040808 0x12345678` (`INFORM2 = NO_LPM`)
2. `WRITE32 0x1004080C 0x12345670` (`INFORM3 = REBOOT_MODE_NONE`)
3. `WRITE32 0x10040400 0x00000001` (`SWRESET = 1`) — immédiat, aucun passage par Windows ou `ExynosResetLib`.

### Lecture binaire du résultat
- **Résultat 1 — La tablette démarre sur Android (ou l'écran de charge) :**  
  **[PROUVE H1]** S-Boot, `BOOT` (p9) et `param`/`misc` sont intacts. L'entrée en UEFI venait exclusivement de la séquence d'arrêt Windows + `ExynosResetLib` de `v6H` (réarmement `0x12345674` ou persistance `INFORM2`/`INFORM3`).
- **Résultat 2 — La tablette affiche brièvement le logo Samsung puis redémarre sur notre UEFI en écran noir :**  
  **[PROUVE H2]** Même avec `INFORM2=0x12345678`, `INFORM3=0x12345670` et aucune touche maintenue, S-Boot choisit `RECOVERY` (p10). Dans ce cas seulement, vérifier en **lecture seule** depuis Windows/Android `INFORM0..7`, l'état de `misc`/`param` (BCB), ou l'intégrité de `BOOT` (p9).

### Test complémentaire `T2` (si `T1b` démarre Android — vérification du vrai arrêt à froid)
Sous Windows via `usbdbg` :
1. `WRITE32 0x10040808 0x00000000` (`INFORM2 = 0`)
2. `WRITE32 0x1004080C 0x00000000` (`INFORM3 = 0`)
3. **Débrancher physiquement le câble USB** (important : évite la branche chargeur / fallback `ExynosSwReset` de `ResetShutdown` !)
4. Faire **Arrêter** dans Windows, attendre 10 s que l'écran et la tablette soient coupés.
5. Appuyer brièvement sur **Power seul** (sans `Vol+` ni `Home`).

Si `T2` démarre Android mais **Arrêter avec USB branché** ou **Power après un boot normal `v6H/v6I`** démarre UEFI, la cause est à 100 % la combinaison `ExynosResetLibConstructor (0x12345674)` + `ResetCold/ResetShutdown`.

---

## 5. Correctif concret proposé (pour `v6K` / `v6L`, **uniquement après validation `T1b` et GO explicite de tao**, flash `RECOVERY` p10 seul)

1. **`firmware/Exynos5420Pkg/Library/ExynosResetLib/ExynosResetLib.c` :**
   - **Supprimer le pré-armement dans `ExynosResetLibConstructor()`** (lignes `170–173`) : ne plus forcer `INFORM2 = 0x12345678` et `INFORM3 = 0x12345674` à chaque démarrage ! Laisser `chagalllteLib.c:189` (`0x12345670`) nettoyer `INFORM3`.
   - **`ResetCold()` et `ResetWarm()` :** revenir à `REBOOT_MODE_NONE` (`0x12345670`) par défaut (comportement `v6F` et contrat de `KlimtRescue`). Si un reboot vers UEFI depuis Windows est voulu plus tard, l'exposer uniquement via un drapeau dédié ou `ResetPlatformSpecific(L"recovery")`, **jamais** comme valeur par défaut au boot.
   - **`ResetShutdown()` :** avant de baisser `PS_HOLD_CONTROL` (`~BIT8`), effacer explicitement `INFORM2 = 0x00000000` et `INFORM3 = 0x12345670` (avec `MemoryFence()`), puis couper `PS_HOLD`. Même si `VDD_ALIVE` conserve les registres PMU batterie connectée, S-Boot ne verra jamais `0x12345674`.
2. **Instrumentation diagnostique non intrusive (`firmware/Exynos5420Pkg/Library/chagalllteLib/chagalllteLib.c`) :**
   - Dans `ArmPlatformInitialize()`, **avant** `LogRingReset()` et avant `MmioWrite32(0x1004080C, 0x12345670)`, lire `RstStat = MmioRead32(0x10040404)`, `Inf2 = MmioRead32(0x10040808)`, `Inf3 = MmioRead32(0x1004080C)`, `Gpx0 = MmioRead32(0x13400C04)` et les écrire dans le ring juste après `LogRingReset()`. On saura ainsi dès le premier mot du `LOG_RING` quel chemin exact S-Boot a pris et pour quelle raison, même sur écran noir.
3. **Plan de repli :** garder l'image de référence `v6F` (ou `v5C`) prête pour un re-flash sur `RECOVERY` (p10) uniquement si besoin ; aucune écriture sur `BOOT` (p9), `PARAM`, `EFS`, ni aucune autre partition eMMC.
