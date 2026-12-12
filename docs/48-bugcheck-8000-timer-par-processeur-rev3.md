# 48 — Bugcheck 0x5C/0x8000/0xB : timer « par processeur » enregistré trop tôt (halextvirt rev3)

Date : 10/12/2026. Auteur : Claude (RE + correctif + déploiement du kit). Aucun flash.

## Faits démontrés
- **BCD testsigning corrigé** : le vrai élément est `0x16000049` (Microsoft BcdLibraryElementTypes : `0x16000048` = DisableIntegrityChecks, ignoré par Windows 8). BCD de la carte `98a50f16…`, original `BCD.bak-3addf1e3`.
- **Run (v5C-fix3, kit halextvirt rev2, BCD corrigé)** : bugcheck **0x5C (0x8000, 0xB, 0, 0)** à la place de 0x5C (0x110, 0x05250631, 0x14, 0xC0000001).
- **DJ_b01_15** : premiers breadcrumbs HEI. Slot 0 = init, slots 1-2 = interface OK, slot 3 = `ARG` (groupe CSRT `SAMS`/`5420`), slot 4 = `CNT` (compteur enregistré, 24 MHz). **Pas de slot 5** : le crash survient pendant le 2e `HextRegisterTimer` (timer d'interruption).
- **RE hal.dll 9600** :
  - `0x80021c14` : journalise le code 0xB (`minkernel\hals\lib\interrupts\common\start.c`, ligne 0x23c), puis `KeBugCheckEx(0x5C, 0x8000, [0x8002e99c]=0xB, 0, 0)`.
  - On l'atteint depuis `HalQueryMaximumProcessorCount` (`0x8001b2a4`) quand le nombre de CPU (`0x8002e960`) vaut 0, ou que le drapeau d'init des interruptions (`0x8002ea90`) n'est pas positionné.
  - `HalRegisterTimer` (`0x8001ad78`) : si `Capabilities & 0x10000` (`0x8001ae12`), il alloue un stockage **par processeur** et appelle `HalQueryMaximumProcessorCount` (`0x80021b08`). C'est fatal pendant l'init des extensions.
  - `0x10000` n'est accepté qu'avec `0x1` (`0x8001af52`), et `0x1` n'est accepté qu'avec KnownType 10, 11 ou 12 (`0x8001af2e`, `0x80021ae0`).
- **Sélecteur du 2e rôle** (`0x8001c3b8`) : `find(KnownType=11, requis=0x200, exclus=0, au-moins-un=0x50)`. Champs de l'entrée timer : `+0xA0` = caps, `+0xA4` = KnownType.
- **Hypothèse MADT/GICC 80 octets réfutée** : les parseurs MADT du HAL (`0x8001a60c`, `0x8001a6c2`, `0x80020044`, `0x80022742`) acceptent un GICC dès que sa longueur vaut **40 ou plus**.
- **Référence externe** : J0SH1X `ExynosNtHalExts/halextmct` (Exynos 5420, Windows 8.1) enregistre son timer d'interruption avec `0x230` (sans `0x1` ni `0x10000`).

## Correctif (rev3, kit seulement)
- `halextvirt.c` : `VIRT_CAP_INTERRUPT_9600` passe de `0x10231` à **`0x230`** (PSEUDO_PERIODIC | ONE_SHOT | LINE_BASED). KnownType reste `0xB`, ce qui satisfait le sélecteur. Le compteur est inchangé (`0x8002`, KnownType `0xB`).
- DLL `build-rev3/halextvirt.dll` **`9b3e0026…`**. Diff de désassemblage contre la rev2 : seules les constantes de capacités et l'allocation des registres changent.
- Kit `work-virt3/boot.wim` **`bce70e2b…`** = `work-virt/boot.wim` (`a3cd5c64…`) + rev3 dans `\Windows\System32\` et `\Windows\`. SYSTEM (`25d44513…`) et acpitabl.dat (`648e5e27…`) sont inchangés. `wimlib-imagex verify` OK. Le sha sur la carte est identique.
- Retour arrière : `work-virt/boot.wim` (rev2) est conservé sur le Mac.

## Hypothèses (à confirmer par le run)
- Résultat attendu : slot HEI 5 `TIM` avec le statut 0, puis un bugcheck différent ou la poursuite du boot.
- Limite connue : le timer d'interruption est global, donc il ne couvre que CPU0 (même limite que halextmct). Si le HAL démarre des CPU secondaires, ceux-ci n'auront pas de tick ; ce sera le prochain sujet.
