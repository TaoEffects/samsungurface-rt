# 46 — halextvirt : extension HAL timer virtuel (PPI 27, 24 MHz fixes) — build report

## 0. Contexte

Run v5B : bugcheck **0x5C (0x110, 0x05250631, 0x14, 0xC0000001)** VISIBLE, localisé par RE Claude dans hal.dll 9600 : le sélecteur du 2e rôle (0x8001c3b8) ne trouve AUCUN timer type 0xB cap 0x200 — le pilote Generic Timer intégré (0x80020ad8) ne s'enregistre que si GTDT existe ET CNTFRQ≠0 (nous : ni l'un ni l'autre). PPI 27 prouvé utilisable par la sonde v5A-fix3 (CNTVCT 24,0 MHz, ISTATUS=1, IAR=27).

Arbitrage ChatGPT : **VIRTUAL_TIMER_HAL_EXTENSION** — implémenter une extension HAL qui enregistre le timer virtuel avec fréquence fixe 24 MHz (jamais lue de CNTFRQ : le chemin per-CPU du HAL compare CNTFRQ à la fréquence enregistrée, 0xC00000A3 si écart), GSIV 27, type 0xB, capacités reproduites de la RE (pas seulement le type). Base : **v5B inchangé** (aucun flash — l'extension se déploie sur le kit microSD).

## 1. Artefacts

| Artefact | sha256 |
|---|---|
| `tools/halext/ExynosNtHalExts/halextvirt/build/halextvirt.dll` (ARMv7 Thumb, signée testsign EKU code-signing + 1.3.6.1.4.1.311.61.5.1) | **rev2 : `2e9847bacaac224d2444389623b7b7b2e026413c9a4644abe21779f87d63bb7c`** (rev1 b235bfb5… : init CTX2 CTL=0) |
| `halextvirt.inf` | `185927cf88aa54c0c06ffd5c9feb98a8341a41fe53e683bd8ae0ddfb6f94138c` |
| `halextvirt.reg` (hive : `OSExtensionDatabase\VEN_SAMS&DEV_5420` → `HALExtension` = `halextvirt.dll`) | — |
| Sources | `halextvirt.c` (nouveau), `halextapi.c` (copie halextmct, INIT_TRACE), headers Wack0 |

Modèle : `halextgit` (Wack0) — MÊME structure d'enregistrement — avec les valeurs RE 9600 de Claude et **zéro lecture de CNTFRQ**.

## 2. Blocs enregistrés (conformes RE hal.dll 9600, 0x80020ad8-0x80020b94)

**(1) COMPTEUR** : TableVersion 1, TableSize 0x68, Initialize (CNTKCTL=2 ; CTX2 : CNTV_CTL=**3** activé+masqué, miroir de l'init per-CPU intégrée 0x80022b2c — relecture Claude, vérifié binaire `moveq r0,#0x3/mcreq` ; PAS de comparaison de fréquence), QueryCounter = CNTVCT (mrrc p15,1), InternalDataSize 0x18, CounterBitWidth 64, **CounterFrequency = 24 000 000 (0x16E3600, fixe)**, MaxDivisor 1, **Capabilities 0x8002** (ALWAYS_ON|COUNTER_READABLE, pas de per-processor — RE), KnownType 0xB, Identifier 0, contexte[0]=1. Fallback si ALWAYS_ON refusé : caps 0x2, KnownType TimerUnknown (0x1000) — motif halextgit.

**(2) TIMER D'INTERRUPTION (per-CPU)** : QueryCounter NULL, ArmTimer (CVAL=CNTPCT+ticks, CNTV_CTL=ENABLE), AcknowledgeInterrupt (pseudo-périodique, halextgit), Stop (CNTV_CTL=0), SetInterruptVector (no-op win8m3-), **Capabilities 0x10231** (per-processor|pseudo-periodic|one-shot|line-based|0x10000 9600 — 0x18231 réservé au flag GTDT always-on, jamais publié ici : **0x10231 fixe**), Gsi **27**, Polarity ActiveLow, Mode LevelSensitive (Gtdt.aslc : level, actif bas ; cohérent avec la sonde PPI27), KnownType 0xB, Identifier 1, contexte[0]=2.

Interrupt : GTDT/EGIT consultés si présents, sinon valeurs fixes (27/level/actif-bas). Le firmware n'en publie aucune (arbitrage v5).

## 3. Vérifications binaires (objdump ARM PE)

- `mrrc p15, #0x1, …, c14` ×3 (CNTVCT) ; `mcrr p15, #0x3, …, c14` ×3 (CNTV_CVAL) ; `mcr p15, c14, c3, #0x1` (CNTV_CTL) ; `mcr c14, c1, #0x0` (CNTKCTL=2).
- **AUCUN `mrc`** dans tout le binaire : **aucune lecture de CP15 — CNTFRQ ne peut pas être lu** (l'exigence critique est satisfaite mécaniquement).
- Constantes vues : 0x68, 1, 0x40, 0xB, 0x16E3600 (24 MHz), 0x1 (MaxDivisor), 0x8002, 0x10231, 0x2/0x1000 (fallback), 27 (0x1b, Gsi), contexte 1/2, callbacks en adresses Thumb (bit 0).
- PE : machine 0x1c4 (ARM Thumb), entry RVA 0x137b (HalExtensionInit), table certificats présente (signée).

## 4. Divergences/constats pour la relecture Claude

1. **Ordre TIMER_FUNCTION_TABLE — TRANCHÉ par la RE des callbacks** (Claude, désassemblage hal.dll 9600) : [0x10]=AcknowledgeInterrupt (0x80023c58, recharge CVAL += période avec rattrapage 10 périodes), [0x14]=ArmTimer (0x8001e500 : mode→ctx+4, période→+0x10/0x14, CVAL=CNTVCT+ticks, CTL=1), [0x18]=Stop (0x8001e4ec : **CTL=2**), [0xC]=QueryCounter (0x8001e4d8). ntsoc.h (Wack0) est le BON ordre — confirmé.
2. **[0x58]/[0x5C]** : ntsoc.h TIMER_INTERRUPT = {LegacyIrq[0x50], Gsi[0x54], Polarity[0x58], Mode[0x5C]} — je pose : Polarity(0x58)=ActiveLow, Mode(0x5C)=Level. (Étiquettes du message relecture ambiguës — tranchées avec le point 1.)
   NOTE Stop : ma rev2 laisse Stop=CTL=0 (halextgit) alors que l'intégré fait CTL=2 — inert avec ENABLE=0 (IMASK ne compte que si ENABLE=1) ; à aligner en CTL=2 si Claude le préfère au prochain build.
3. **0x10000** : absent de ntsoc.h (Wack0 ≤ 0x8000, VALID_CAPABILITIES 0x7FFF) — bit 9600 reproduit brut (0x10231) : confirme l'écart d'API signalé par Wack0. `VIRT_CAP_9600_EXTRA` en #define dédié.
4. **Intrinsics 64 bits** : `_MoveFromCoprocessor64/_MoveToCoprocessor64` n'existent que côté MSVC (non déclarés dans le kit de headers, clang ne les fournit pas) → CNTVCT/CNTV_CVAL via **asm GNU inline** (`mrrc p15,1` / `mcrr p15,3`), accepté par clang sur cible thumbv7-pc-windows-msvc.
5. **Counter caps** : RE = 0x8002 (sans PER_PROCESSOR) ; halextgit poserait 0x8003. Suivi RE.

## 5. Observabilité (INIT_TRACE toujours ON)

Slots HEI 0x9E07F000 (doc 40) : slot 0 TRACE-INIT, 1 INIT (Interface/Imports), 2 IFOK/NOIF, **3 ARG** (AddResourceGroup atteint : VendorId/DeviceId/Handle), **4 CNT** (statut enregistrement compteur + caps), **5 TIM** (statut timer + caps + Gsi). Attention run v5B : la zone est écrasée si on repasse par Android — règle doc 45 §5.5 (retour DIRECT recovery).

## 6. MATRICE D'INTERPRÉTATION (trois issues, ChatGPT)

| Observation au run | Interprétation | Action |
|---|---|---|
| Écran bugcheck 0x5C identique (0x110, 0x05250631, 0x14) + AUCUN slot HEI | **Extension non chargée** (winload n'a pas lu la ruche/la DLL/la signature) | Vérifier ruche (kit), DLL présente dans System32 du kit, testsigning, photo erreur winload si visible |
| Slots HEI 1-3 présents, 4/5 = échec HextRegisterTimer (statut ≠ 0) | **Chargée mais timer refusé** — le HAL n'accepte pas l'enregistrement | Le statut dans le slot 4/5 dit pourquoi (bad caps/known type) |
| Slots 4/5 = statut 0 puis **bugcheck DIFFÉRENT** ou (joker) progression du noyau | **Timer accepté** — le noyau dépasse le 2e rôle | Analyser le nouveau code (matrice 0x5C param1 Claude / 0xA5 / 0xAC) ; si logo puis spinner →SUCCÈS |

## 7. Déploiement (microSD uniquement, aucun flash) — FAIT 9 déc. soir

1. Ruche `work-virt/SYSTEM` (copie de work/SYSTEM, `.bak-pre-virt` conservé) : les DEUX clés fmt3/fmt4 mises à jour (ruche pristine d'origine : seules VEN_ARMH&DEV_0310 et VEN_NVDA* existaient ; les deux clés SAMS sont nôtres depuis doc 37) :
   - `ControlSet001\Control\OSExtensionDatabase\VEN_SAMS&DEV_5420\HALExtension` = `\SystemRoot\System32\halextvirt.dll` (REG_SZ, 72 octets UTF-16LE+NUL)
   - `ControlSet001\Control\OSExtensionDatabase\VEN_SAMS&DEV_5420&REV_0000\HALExtension` = idem
   - Écriture hivexsh -w (setval 1 hex:1:…), vérifié en relecture par DEUX parseurs (hivex + regipy). Chaque clé n'avait qu'une seule valeur → rien d'écrasé.
2. `work-virt/boot.wim` reconstruit DEPUIS orig/boot.wim (f6f6234a…) via wimlib-imagex update : `add halextvirt.dll → /Windows/System32/halextvirt.dll` + `add work-virt/SYSTEM → /Windows/System32/config/SYSTEM`. halextmct.dll absent de orig/ → kit contient UNIQUEMENT halextvirt.dll (delta minimal). `wimlib-imagex verify` OK.
   - DLL extraite du WIM : sha 2e9847bacaac… = rev2 validée par Claude (byte-identique).
   - Ruche extraite du WIM : valeurs relues par regipy = conformes.
   - **boot.wim sha256 = `1a3003c8a656267d67fa2852453abc4338e32512a1f3bac656e1f5d66bde8417`** (215 410 641 o).
3. CSRT : inchangé (firmware v5B) — groupe `SAMS`/0x5420, ring 0x9E000000/512K, MCT 0x101C0000, 24 MHz, INTID 55 ; cohérence docs 41/42.
4. Poussé vers la carte : scp PS5 `/tmp/kitwork-push/` → `adb push /sdcard/kitwork/` → su cp `/mnt/kit/sources/boot.wim` (tout-en-un). **sha256 carte = 1a3003c8… = sha Mac** (contrôle OK, 9 déc. ~22:47).
5. Archives : DJ_b01_08.BIN (82666ddc…, déjà décodé par Claude) et DJ_b69_01.BIN (b5b3ad52…, non décodé) récupérés vers `firmware/v4h-analysis/dumps/`.
6. Constat pré-run : DJ_b01_08, zone slots HEI (offset 0x7F000 = 0x9E07F000) = tous zéros → halextmct.dll ne s'est PAS exécutée au run v5B, MAIS ce dump est contaminé par le passage sous Android (cf. b13/b15, userspace dans le ring) : non concluant. Le run halextvirt avec retour DIRECT recovery (doc 45 §5.5) sera la preuve propre.
7. GO tao requis pour le run (doc 45 §5 + §5.5, photos rapprochées : écran 1600×2560 natif).

## 8. Run rev2 + cause racine + kit corrigé (9-10 déc. nuit)

**Run rev2 (kit sha 1a3003c8…) : bugcheck 0x5C IDENTIQUE. Dump DJ_b01_09 (285 records, BuildId 0x561442xx, retour direct recovery propre) : slots HEI tous zéros.**

Preuves de validité de l'observation :
- rev2 EST construite avec INIT_TRACE=1 (build.sh) ; HalExtensionInit écrit slot 0+1 immédiatement à l'entrée (avant tout check), via HalMapIoSpace 0x9E07F000.
- DiagTraceDxeEntry (DiagTraceDxe.c 510+) capture le snapshot brut des 512 Ko **AVANT toute modification** (« état post-reset exact ») et ne remet le ring à zéro **que si le magic est absent** (premier boot). Le dump = l'état exact post-run. Les records DRJ n'atteignent jamais 0x7F000 (285 × 32 o).
- ⟹ **HalExtensionInit n'a jamais été appelée** : winload n'a pas chargé halextvirt.dll. Branche (A).

**CAUSE RACINE (mon erreur de build) : acpitabl.dat manquant.** Le walker OsExtensionDatabase de winload (0x40a9c4) lit le blob `[ctx+0x74]+0x3c` = acpitabl.dat (`\Windows\acpitabl.dat`, doc 42 §1) pour construire les clés fmt3/fmt4 AVANT le fallback firmware. Le kit doc-42 (work/boot.wim 8573f0e2…) = orig + halextmct.dll + **acpitabl.dat** ; mon work-virt/boot.wim (1a3003c8…) reconstruit depuis orig/ n'avait que halextvirt.dll + SYSTEM — **le fichier clé du mécanisme manquait** (diff des listes wimlib : les seuls ajouts du kit doc-42 vs orig sont halextmct.dll et acpitabl.dat). Le run rev2 était donc non concluant pour halextvirt : le walker était muet par construction.

**Kit corrigé (10 déc.) : work-virt/boot.wim = orig + halextvirt.dll (2e9847ba…) + SYSTEM (ruche fmt3+fmt4 → halextvirt.dll) + `\Windows\acpitabl.dat` (648e5e27…, byte-identique au blob validé doc 42, extrait de work/boot.wim et comparé).**
- `wimlib-imagex verify` OK ; extraction des 3 fichiers du WIM : shas conformes ; ruche relue regipy = OK.
- **sha256 = `76781a7e09489a104058b6a00f47e4e89b6f93539837c075206838a22a89e0ad`** (215 410 809 o).
- Carte : cp + sync, **sha carte = 76781a7e… = Mac** (10 déc. ~00:05).
- GO tao pour le rerun (retour DIRECT recovery, doc 45 §5.5). Matrice §6 inchangée : slots présents (même partiels) = première exécution prouvée ; slots 4/5 ≠ 0 = timer refusé (statut exact) ; slots 4/5 = 0 + bugcheck différent/progression = timer accepté. Si toujours AUCUN slot avec acpitabl.dat présent : l'échec est en amont chez winload (signature/gate testsigning/lookup) → RE ciblée winload 0x40a8c0-0x40a9c4.

Note : DJ_b00_02 (c99ab27f…) et DJ_b217_01 (039e3a34…) du cycle rev2 restent non identifiés (profils b00/b217 déjà vus sans décodeur) — archives dans dumps/.
