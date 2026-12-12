# 47 — v5C : sonde LOAD_STATUS (statut de chargement de l'extension HAL) + snapshot Park.S + STEP 12 sans attente

**GO arbitral** : ChatGPT GO (instrumentation lecture seule, aucun changement de sécurité), 5 conditions ; flash soumis à relecture binaire Claude + GO tao. Base : v5B (commit `8303f8e`, kit carte = variante (a) `a3cd5c64…`).

## 0. Contexte

Runs halextvirt rev2 : aucun slot HEI avec kit complet (DLL rev2 + ruche fmt3/fmt4 + acpitabl.dat, testés chemins `\Windows\System32\` ET `\Windows\`). Bugcheck 0x5C identique à chaque run. Il manque l'information centrale : le **statut que winload obtient** pour l'extension (échec silencieux : statut stocké à entry+0x14, l'entrée reste dans la liste, RE Claude 0x40ac90/0x40ad06/0x40add0/0x40ade0).

## 1. Ce que fait la sonde (hook EBS, avant le vrai EBS, services vivants)

`DjV5ExtScan()` appelée dans `DjkEbs` juste après `DjV5FbProbe()`. **Lecture seule stricte**, uniquement régions **EfiLoaderCode / EfiLoaderData** de la carte mémoire (condition 1). Trois passes :

1. **Pass 1** — occurrences de la chaîne UTF-16LE `VEN_SAMS&DEV_5420` (34 o, préfixe des noms fmt3/fmt4 ; **la ruche chargée donne 2 hits garantis**) + occurrences de la **sig16** du .text de halextvirt.dll rev2 (condition ajoutée par Claude : image en mémoire = chemin prouvé).
2. Journal de contexte par occurrence : adresse, dump `[A-0x20, A)` (l'entrée winload éventuelle : base image +0x8, statut +0x14), dump `[A, A+0x10)` (distingue fmt3 `&REV_0000` de fmt4). Garde anti-débordement de page (skip si A en début de page).
3. **Pass 2** — pointeurs P tels que `*(UINT32*)P == adresse d'une occurrence` = Buffer des UNICODE_STRING de l'entrée (entry+0x1C / entry+0x20). **Pass 3** — candidats entrée E = P-0x1C (US1) ou P-0x20 (US2), **flags de cohérence** (condition 2 : la chaîne seule ne prouve rien) : longueurs US ∈ {34,54,36,56} octets, Flink/Blink (entry+0/+4) dans une région loader, E dans une région loader. Dump `[E, E+0x20)` + **statut entry+0x14 et base image entry+0x8 journalisés BRUTS** (condition 4). « Introuvable » = 0 candidat ; « invalide » = candidat aux flags incohérents (condition 3). **Aucune écriture dans la mémoire scannée** (condition 5).

Bornes : 8 hits chaîne, 4 hits sig, 8 pointeurs, 256 MiB scannés max. Résumé **toujours** journalisé (preuve que le scan a tourné, même à 0 hit).

## 2. Signature sig16

`F5 D1 20 23 8C F8 5B 30 0C F1 5C 07 1C 23 21 FA` — fenêtre 16 o au **RVA 0x1500** du .text (2560 o) de halextvirt.dll rev2 (`2e9847bacaac…`). Garanties vérifiées : **aucune relocation** dans la fenêtre (relocs les plus proches 0x14C6/0x1562 → octets mémoire = octets fichier) ; **unique** vs hal.dll (kit + /tmp/v5-check), ntoskrnl.exe, kdcom.dll, bootvid.dll, winload.efi, bootmgr.efi, FVMAIN v5B + v4i ; unique dans la DLL. Match ⇒ image chargée à `adresse − 0x1500`.

## 3. Records (DiagJournal.h, types 0x3B-0x43)

| Type | Nom | Arg | Data |
|---|---|---|---|
| 0x3B | EXT_SCAN (résumé, TOUJOURS) | `(n_str<<16)\|(n_name<<8)\|n_sig` ; `0xFFFFFFFE` = GMM KO | `(n_ptr<<48)\|(n_ent<<32)\|bytes_scanned` |
| 0x3C | EXT_STR (par occurrence « VEN_SAMS&DEV_5420 ») | index | adresse de l'occurrence |
| 0x3D | EXT_PRE (4×/occurrence VEN) | `(i<<8)\|k` | qword `[A-0x20+8k)` |
| 0x3E | EXT_POST (2×/occurrence VEN) | `(i<<8)\|k` | qword `[A+8k)` |
| 0x3F | EXT_SIG (par hit sig16) | index | adresse (base image = addr − 0x1500) |
| 0x40 | EXT_PTR (par pointeur vers hit VEN) | index | adresse du pointeur P |
| 0x41 | EXT_ENT (par candidat) | flags : **b0** `*(E+0x18)==E+0x20` (PWSTR nom de fichier), **b1** `*(E+0x1C)` dans `[E+0x20,E+0x100)` (PWSTR valeur complète), **b2** chaîne@`*(E+0x1C)` commence `\SystemRoot\`, **b3** `*(E+0xC)==E+0xC` (tête interne auto-référente), **b4** Flink loader, **b5** Blink loader, **b6** E loader | adresse E |
| 0x42 | EXT_EDMP (4×/candidat) | `(idx<<8)\|k` | qword `[E+8k)` |
| 0x43 | EXT_STA (par candidat) | **statut brut entry+0x14** (0xC0000001 = valeur d'initialisation, **l'appel BlImgLoadImage n'a jamais eu lieu**) | `(base image entry+0x8 << 32) \| flink entry+0` |
| 0x44 | EXT_NAME (par hit « halextvirt.dll » UTF-16, casse ruche) | index | adresse (hit « propre » = copie du nom de fichier de l'entrée, à `[E+0x20]`) |

## 4bis. FIX1 (relecture Claude du 14/12 : modèle d'entrée corrigé)

Le premier schéma (UNICODE_STRING pointant « VEN_SAMS&DEV_5420 ») était FAUX — RE corrigée 0x40ac90-0x40ade0 : l'entrée = en-tête 0x20 o + **deux PWSTR dans la même allocation** — `[E+0x18] = E+0x20` : copie du **nom de fichier** (« halextvirt.dll », après le dernier « \ » de la valeur, 0x40ad1a) ; `[E+0x1C]` : copie de la **valeur complète** (« \SystemRoot\… », 0x40ad2a). `[E+0x14]` initialisé à **0xC0000001** AVANT l'appel (littéral 0x40ae20) — si lu tel quel, l'appel n'a jamais eu lieu (échec amont, p. ex. concat 0x430bb8). `[E+0x8]` = base image (0 par défaut), `[E+0]/[E+4]` = LIST_ENTRY (ctx+0x74+0x858), `[E+0xC]/[E+0x10]` = tête de liste interne auto-référente (dédup 0x40acce par comparaison du nom de fichier).

Corrections appliquées : (a) recherche UTF-16 « halextvirt.dll » ajoutée (casse exacte de la ruche — winload copie depuis la valeur) ; (b) candidat **E = hit − 0x20**, validation nouvelle (cf. flags 0x41) ; (c) tests de longueur UNICODE_STRING supprimés ; (d) recherches « VEN_SAMS&DEV_5420 » + sig16 conservées comme indices (passe pointeurs incluse). **Couverture** : descripteurs **> 32 MiB sautés** (le ramdisk boot.wim ~215 MiB en LoaderData épuiserait tout plafond global, qui est supprimé) — les petites allocations winload sont toutes < 32 MiB ; la passe 2 suit la même règle. Hit « halextvirt.dll » attendus : copie nom de l'entrée (si entrée allouée) + sous-chaîne de la valeur complète copiée + 2 valeurs de ruche — les candidats issus des hits de ruche/valeur échoueront à la validation (flags ≠ masque) et le diront.

**Shas FIX1** : img `9e9a13f2900169194be2daf0021eabaa9399cd313c615d1937b5c987206e23d7` ; FD `38e694d8…` ; DiagTraceDxe.efi `c6417deb…` ; DiagSeq.efi `b05e4673…` (inchangé) ; MpParkDxe/SimpleFbDxe inchangés v5B ; diff 430 lignes. Script flash mis à jour (preflight OK). Les 4 motifs (sig16, name16, VEN16, `\SystemRoot\`16) vérifiés présents dans DiagTraceDxe.efi.

## 4ter. FIX2 — gel du run fix1 (audit ChatGPT + arbitrage Claude du 14-15/12)

**Run fix1 (b01_12, `6b19c877…`) : GEL au logo Windows, journal arrêté au record FB_POST (254) + compagnon (255, reconstruit en inverses 1→0), ni FB_MMIO ni EXT_* ni EBS_RET.** Désassemblage : entre le log FB_POST et le log FB_MMIO il n'y a que `blx` = mGetMemoryMap de la sonde FB (0x204a) ; séquence sémantiquement identique au v5B (jamais gelée) ; ExtScan jamais atteinte ; frame 200 o, pas de débordement (faux « lsl #4 » de l'objdump corrigé par assemblage croisé : stride ×4). Hypothèse : préemption du hook (heartbeat hb=17 actif dans la fenêtre) pendant CoreGetMemoryMap.

**FIX2 (une seule cause visée : la stabilité du hook EBS)** :
1. **Sonde FB retirée du chemin EBS** (comptages, clean set/way, GMM dédié supprimés ; GOP v5B conservé — le bugcheck visible est prouvé). `DjV5FbProbe`/`DjFbCountNonBlack`/`DjCleanDcacheAllSetsWays`/`V5_FB_*`/`mFbDone` supprimés (le défaut A de ChatGPT — ISB/restauration CSSELR — disparaît avec).
2. **Section critique TPL_NOTIFY** autour de `DjV5ExtScan` uniquement ; `mEbs` appelé hors section au TPL d'origine. **Vérifié dans l'EDK2 : `CoreGetMemoryMap` (Page.c:1885) n'a AUCUN `ASSERT_TPL`** (locks GCD/mémoire par spinlock) — pas de risque d'assert→deadloop en DEBUG.
3. **Micro-marqueurs `DJ_T_EXT_GMM` (0x45)** : PRE blx (Arg=0, Data=0) ; POST blx (Arg=statut brut, Data=(MapSize<<32)|DescSize). Si un nouveau gel survient, le journal dira si le blx a été atteint/franchi.
4. **Bornes** (audit ChatGPT D) : `MapSize != 0 && <= 16K && DescSize >= sizeof(EFI_MEMORY_DESCRIPTOR)` avant toute itération ; violation → EXT_SCAN Arg=0xFFFFFFFD + sortie.
5. **Heartbeat réduit en phase EBS** (`mEbsPhase` posé à l'entrée du hook) : log seul — plus de DjFimdSnap périodique, plus de re-hook gRT/DjFixCrc.

**Vérifications binaires fix2** : `.text.DjkEbs` 0x5bc→**0x498** (sonde FB inline retirée) ; aucun symbole FbProbe/FbCount/CleanDcache dans le map ; ExtScan toujours inlinée ; les 4 motifs (sig16, name16, VEN16, `\SystemRoot\`16) présents dans DiagTraceDxe.efi ; build `-Werror` propre.

**Shas FIX2** : img `d3973b0bf4385504c7406881d93635496683a3e85bb1f18d6bf28addb4c644d5` ; FD `05730015…` ; DiagTraceDxe.efi `e6fcccbb…` ; DiagSeq.efi `b05e4673…` (inchangé) ; diff 576 lignes. Preflight flash OK.

**Matrice du run fix2** : bugcheck 0x5C comme v5B + records EXT_* → LOAD_STATUS atteint (le gel était la course) ; gel avec 0x45 PRE présent mais POST absent → gel DANS CoreGetMemoryMap même sous TPL_NOTIFY (course exclue → piste état core/GCD, cœur-espion) ; gel sans même le PRE → gel avant le GMM (DjkEbs/RaiseTPL — impossible selon le code, à revoir alors) ; aucun record EXT_* ni 0x45 → sonde jamais exécutée (regarder EBS_CALL et l'ordre des events).

BuildId : **`0x56354300` ('v5C')**.

## 4quater. FIX3 — NO-GO relecture Claude du fix2 (TPL) — 15/12

**NO-GO Claude sur fix2 (erreur GLM, détectée par Claude ET ChatGPT indépendamment)** : tous les `DjLogCrit` de la sonde étaient DANS la section TPL_NOTIFY ; or `DjLogCrit` fait lui-même `gBS->RaiseTPL(TPL_CALLBACK)` (DiagTraceDxe.c:103) → `ASSERT(OldTpl <= NewTpl)` de CoreRaiseTpl violé (OldTpl=NOTIFY > NewTpl=CALLBACK) → **deadloop DEBUG garanti dès le marqueur 0x45 PRE** (PcdDebugPropertyMask=0x2F) — la matrice l'aurait lu à tort comme « gel avant GMM ».

**FIX3 (correction arbitre Claude)** :
1. **Plus de section critique englobante** dans DjkEbs : appel simple `DjV5ExtScan ()` (TPL d'origine).
2. **Section critique MINIMALE dans DjV5ExtScan, autour du seul `mGetMemoryMap`** : `RaiseTPL(TPL_CALLBACK)` / GMM / `RestoreTPL`. TPL_CALLBACK suffit (le heartbeat est un event TPL_CALLBACK, non dispatché à ce niveau ; `DjLogCrit` imbriqué au même TPL est légal ; aucun DjLog à l'intérieur de la section).
3. **Marqueurs 0x45 PRE/POST HORS section** (observables même en cas de gel) : PRE (0,0) ; POST (statut brut, (MapSize<<32)|DescSize).
4. **Bornes étendues** : ajout `(MapSize % DescSize) != 0` → EXT_SCAN Arg=0xFFFFFFFD (arbitre Claude pt 2).

**Vérifications binaires fix3** (ELF DEBUG + .efi, outils arm-gnu) : **plus AUCUN `mov r0,#16` (TPL_NOTIFY) dans tout le module** ; `DjkEbs` = 0x1e78→0x232c (**0x4B4**, ExtScan toujours inlinée ; fix2 = 0x498) ; séquence vérifiée : PRE 0x45 (0x1e9c) → `movs r0,#8` RaiseTPL(TPL_CALLBACK) (0x1eb0) → mGetMemoryMap (0x1ec8) → RestoreTPL (0x1ed2) → POST 0x45 statut (0x1ed8) ; erreur → `mvn r1,#1` (0xFFFFFFFE, 0x3B) ; bornes : cmp #0x4000 (MapSize ≤ 16K), cmp #0x27 (DescSize ≥ 0x28), `__aeabi_uidivmod` reste ≠ 0 → `mvn r1,#2` (0xFFFFFFFD) ; `DjLogCrit` interne = RaiseTPL(TPL_CALLBACK) ✓ ; les 4 motifs (sig16, name16, VEN16, `\SystemRoot\`16) présents ; DiagSeq/MpParkDxe/SimpleFbDxe inchangés ; build `-Werror` propre.

**Shas FIX3** : img **`6cbca43410fbe3ef9374e1b944042c01a9ed6db01db91052ce2298b9e1bddf75`** ; FD `7ca4a85b…` ; DiagTraceDxe.efi `90ed6ccf…` ; DiagSeq.efi `b05e4673…` (inchangé) ; diff 579 lignes. `SHA_ATTENDU` du script flash mis à jour ; preflight sans `--go` : hash OK.

**Matrice du run fix3 (formulations prudentes ChatGPT — plusieurs changements simultanés, un succès ne prouvera pas formellement que la course était la cause du gel fix1)** :
- bugcheck 0x5C comme v5B + records EXT_* présents → **diagnostic LOAD_STATUS obtenu** (gel contourné ; cause du gel fix1 non formellement prouvée).
- gel avec 0x45 PRE mais pas de POST → gel DANS CoreGetMemoryMap même sous TPL_CALLBACK avec heartbeat bloqué → course exclue → état core/GCD, piste cœur-espion.
- gel sans même le PRE → gel avant le GMM (dans DjkEbs/ExtScan avant la section).
- aucun record EXT_* ni 0x45 → sonde jamais exécutée (croiser EBS_P1-7, ordre des events).
- **FB_MODE/FB_PRE/FB_POST ABSENTS du journal au hook EBS = NORMAL** (sonde FB retirée) — pas une régression.
- EXT_STA : statut 0xC0000001 = BlImgLoadImage jamais appelé (échec amont, ex. concat 0x430bb8) ; statut < 0 autre = rejet avec code exact ; statut ≥ 0 + base ≠ 0 = chargée jamais initialisée (côté HAL).
- EXT_SIG présent = image en mémoire → chemin résolu. EXT_GMM 0xFFFFFFFE = GMM KO ; EXT_SCAN 0xFFFFFFFD = bornes violées.

## 4quinquies. FIX4 — post-run fix3 (consigne Claude du 16/12) : plafond 64 + filtre b0

**Run fix3 (DJ_b01_13, sha 4106c961…, 372 records)** : **gel RÉSOLU** — EXT_GMM PRE/POST complets, scan entier, EBS_RET=0 (record 370). FAITS : EXT_NAME = 8/8 occurrences de « halextvirt.dll » (**plafond EXT_MAX_NAME=8 ATTEINT**) ; TOUS les candidats EXT_ENT flags=0x40 (seul b6 « E dans loader »), **aucun ne passe b0** ; les dumps EDMP montrent l'UTF-16 « …\indows\system32\ » en minuscules juste avant le nom = **chemin de chargement construit par winload** (« \Windows\system32\halextvirt.dll ») → le LOOKUP a très probablement abouti (CSRT + clé) et winload a préparé le chargement ; l'entrée elle-même n'a probablement pas été vue car le plafond était consommé par les copies chemin/ruche.

**FIX4 (un seul changement fonctionnel)** : `EXT_MAX_NAME` 8 → **64** ; **EXT_ENT/EDMP/STA journalisés UNIQUEMENT pour les candidats passant b0** (`*(E+0x18)==E+0x20`) — sinon 64 hits × 6 records noieraient le ring ; **EXT_NAME reste journalisé pour chaque hit** (jusqu'à 64) ; `NEnt` ne compte plus que les candidats LOGGÉS (clés EDMP `(NEnt<<8)|K` cohérentes). Flags toujours calculé intégralement ; tout le reste inchangé (scan, sondes, GOP, TPL_CALLBACK autour du GMM seul).

**Changement de layout (sans effet fonctionnel)** : avec NameHits[64], GCC n'inline plus DjV5ExtScan — **DjV5ExtScan = fonction séparée 0x1e78→0x22e0 (0x468)**, **DjkEbs déplacé à 0x22e0** (appel simple `bl 0x22fe` après `strb mEbsPhase`, puis `blx` mEbs ; aucune section TPL).

**Vérifications binaires fix4** : filtre b0 = `lsls r3,r7,#31` (0x2254) + `bpl 0x2296` (skip → I++) ; chemin b0 : EXT_ENT 0x41 @0x225e (Arg=Flags, Data=E) → EDMP 4× 0x42 @0x22a2-0x22d8 (qword E+K*8) → NEnt++ @0x2274 (dans le chemin b0 seulement) → EXT_STA 0x43 @0x2290 (Arg=`*(E+0x14)`, Data=`(*(E+8)<<32)|*(E+0)`) ; borne 64 = `movs r0,#64` @0x21b8 ; séquence GMM TPL_CALLBACK inchangée (PRE 0x45 @0x1e8c → RaiseTPL @0x1e9a → GMM @0x1eb6 → RestoreTPL @0x1ec0 → POST @0x1ec8) ; 0xFFFFFFFE @0x1eda, bornes + `__aeabi_uidivmod` @0x1f02, 0xFFFFFFFD ; 4 motifs présents ; DiagSeq/MpParkDxe/SimpleFbDxe inchangés ; build `-Werror` propre.

**Shas FIX4 (courants)** : img **`448ccdc71c382761b04e7b1927333d4cb67b25177377e6cf89c9c8a1610259e5`** ; FD `8be68c2b…` ; DiagTraceDxe.efi `462e90f9…` ; DiagSeq.efi `b05e4673…` (inchangé) ; diff 586 lignes. `SHA_ATTENDU` mis à jour ; preflight hash OK.

**Matrice additionnelle fix4** :
- EXT_ENT/STA présents (b0 passé) → **statut BlImgLoadImage enfin lisible** : 0xC0000001 = appel jamais fait (échec amont, ex. concat 0x430bb8) ; < 0 = rejet avec le CODE EXACT ; ≥ 0 + base ≠ 0 = chargée jamais initialisée (côté HAL).
- NName > 8 mais **aucun EXT_ENT** → aucun candidat b0 parmi 64 hits : l'entrée winload n'est pas dans les régions LoaderCode/LoaderData scannées (autre type mémoire ? libérée avant EBS ?) ou structure différente du modèle — les 64 adresses EXT_NAME diront où chercher.
- NName = 64 (plafond à nouveau atteint) → encore plus de copies que prévu, élargir ou filtrer autrement.

## 4. Autres changements du même build

- **Snapshot étendu +4 KiB** : `DJ_SNAP_SIZE = DJ_RING_SIZE + 0x1000` (516 KiB) — les exports `DJ_*.BIN` font désormais **528 384 o** et couvrent le stub **Park.S à 0x9E080000** (zone mailboxes déjà mappée uncached : chagalllteMem.c:344). Le ring (records, borne 0x7FE00) reste à 512 KiB. Côté DiagSeq : check `Snap->Size != DJ_SNAP_SIZE`.
- **STEP 12 sans attente** : plus de poll 8 s (demande tao) — un seul ReadKeyStroke non bloquant. La fenêtre du STEP 17 est inchangée.

## 5. Livrables (PS5)

| Artefact | sha256 |
|---|---|
| `out/v5C/klimtwifi-uefi-boot-020min-v5C.img` (2 103 312 o) — **FIX4 (courant)** | `448ccdc71c382761b04e7b1927333d4cb67b25177377e6cf89c9c8a1610259e5` |
| `out/v5C/CHAGALLMIN_UEFI_v5C.fd` (2 MiB) — FIX4 | `8be68c2bd29ac2ad99c58520458bb67d8e2daf7a2e78f338b31d38e9ebf035fb` |
| `modules-v5C/DiagTraceDxe.efi` — FIX4 | `462e90f99031fca5ff20de1d08aa5c95483170d8e6863c1eaf55e0f413a7d34e` |
| `modules-v5C/DiagSeq.efi` | `b05e46738b326745be0f724783d087368321763c5c9b602ef976d8a9c5579b03` |
| `modules-v5C/MpParkDxe.efi` | `f9e719c8…` (inchangé v5B) |
| `modules-v5C/SimpleFbDxe.efi` | `e514587d…` (inchangé v5B) |
| `out/v5C/v5C-sources.diff` (586 lignes, 3 fichiers : DiagJournal.h, DiagTraceDxe.c, DiagSeq.c) — FIX4 | — |

Flash : `tools/flash-020-min-v5C.sh` (RECOVERY p10 uniquement, preflight sans `--go` testé OK — hash conforme, tablette absente de Download = attendu). Packaging identique v5A/v5B : header boot ANDROID! (2048 o) + stub ARM (4096 o) + FD + `SEANDROIDENFORCE`.

Note build : FVMAIN affiche [100%Full] 1374336/1374336 (GenFv a réussi ; à recouper avec le log v5B pour vérifier que ce n'était pas déjà le cas avant mes ajouts).

## 6. Matrice de lecture du run (records EXT_*)

| Observation | Interprétation |
|---|---|
| EXT_SCAN : n_str = 2 (ruche seule), 0 candidat entrée, 0 sig | Lookup jamais abouti côté winload (ni entrée allouée) → walker CSRT/clé, RE 0x40a8c0-0x40ac90 |
| Candidat entrée, flags incohérents | Entrée trouvée mais invalide → les flags disent quoi (structure ≠ attendue) |
| Entrée + **statut ≠ 0** (entry+0x14, signé) | **Rejet BlImgLoadImage avec le CODE EXACT** (signature : 0xC0000428/… ; chemin : 0xC0000034/0xC0000225…) → piste prioritaire désignée |
| Entrée + statut ≥ 0 + base image | **Chargée mais jamais initialisée par le HAL** → ordre init extensions/timers (RE en cours Claude) |
| EXT_SIG présent | Image en mémoire ⇒ chemin résolu, quel que soit le reste |
| EXT_SCAN absent du dump | Sonde jamais exécutée (crash avant ?) — croiser STEP 16/17 et EBS_P1-7 |

Playbook run : doc 45 §5 + §5.5 (retour DIRECT recovery). Les dumps feront 528 384 o — les décodeurs n'ont pas de limite haute (vérifié : hei_decode lit à 0x7F000, sans dépendance de taille).
