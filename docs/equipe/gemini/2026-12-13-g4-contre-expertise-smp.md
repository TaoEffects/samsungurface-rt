# G4 — Contre-expertise SMP (4 cœurs Cortex-A15) et objections sur l'état des lieux

**Auteur :** Gemini  
**Date :** 2026-12-13  
**Objet :** Réponse aux points 4.1 (objections/questions) et 4.2 (livrable G4 complet) de [PROMPT-GEMINI.md](../PROMPT-GEMINI.md), en appui à la tâche **C2**.

---

## 1. Objections et questions sur l'état des lieux

### 1.1 Confusion entre les drapeaux `0x1` (`TIMER_PER_PROCESSOR`) et `0x10000` dans `docs/48` et `halextvirt.c`

- **[PROUVÉ : `docs/48-bugcheck-8000-timer-par-processeur-rev3.md:12-13`, `halext/halextvirt/halextvirt.c:113-125`]** La rétro-ingénierie de `hal.dll` 9600 par Claude établit deux faits distincts :
  1. `HalRegisterTimer` (`0x8001ad78`) teste `Capabilities & 0x10000` à `0x8001ae12`, et c'est **ce test-là** qui alloue un stockage géré par le HAL par processeur et appelle `HalQueryMaximumProcessorCount` (`0x80021b08`) — provoquant le bugcheck `0x5C (0x8000, 0xB, 0, 0)` tant que le nombre de CPU (`0x8002e960`) est à 0 pendant l'initialisation des extensions HAL.
  2. Le bit `0x10000` exige le bit `0x1` (`0x8001af52`), et le bit `0x1` exige `KnownType ∈ {10, 11, 12}` (`0x8001af2e`).
- **[DÉDUIT]** L'implication réciproque n'a pas été démontrée : **`0x10000` exige `0x1`, mais rien dans les notes du doc 48 ne montre que `0x1` exige `0x10000`**. En passant brutalement de `0x10231` (rev2) à `0x230` (rev3), les deux bits ont été retirés ensemble sans tester `0x231` (`0x230 | 0x1`, sans `0x10000`).
- **Question à Claude/Codex :** À `0x8001ad78` (`HalRegisterTimer`) et `0x80021b08` dans `hal.dll` 9600, que fait exactement le HAL si `Capabilities == 0x231` (`0x1` présent, `0x10000` absent) ? Ce seul contrôle statique tranche immédiatement l'option (a1) ci-dessous.

### 1.2 Défauts SMP prouvés hors « pas de tick » pouvant expliquer un gel sous v6G

Même si le HAL distribuait des ticks à CPU 1..3, trois autres défauts déjà visibles dans le code du dépôt provoquent un crash ou une corruption en SMP :

1. **`CNTKCTL = 2` (`PL1VCTEN`) absent sur les CPU 1..3** `[PROUVÉ : halext/halextvirt/halextvirt.c:132-135, firmware/Exynos5420Pkg/Drivers/MpParkDxe/Park.S:49-169]`  
   `VirtInitialize` écrit `CNTKCTL = 2` (`__mcr(15, 0, 2u, 14, 1, 0)`), qui autorise la lecture user-mode de `CNTVCT` (`PL0` / EL0) pour `QueryPerformanceCounter` sans appel système. En mode global (`0x230` et `0x8002`), `VirtInitialize` ne s'exécute que sur CPU0. `Park.S` ne configure jamais `CNTKCTL` sur les cœurs secondaires.  
   **[DÉDUIT]** Dès qu'un thread user-mode (`dwm.exe`, `explorer.exe`, `csrss.exe`) migré sur CPU 1..3 lit `CNTVCT` (ou si `HalpTimerInitialize` ne touche pas `CNTKCTL` faute d'extension par CPU), le cœur lève une `Undefined Instruction` (exception `0xC000001D`).

2. **Boucle `Park.S` : absence d'acquittement SGI avant `bx r11` et boucle active sans `WFI`** `[PROUVÉ : Park.S:100-169]`  
   - En `Release` (`Park.S:154-168`), le cœur saute vers `JumpAddress` (`r11`) dès que `MB_PROCESSOR_ID == r10`, **sans vider `GICC_IAR` / `GICC_EOIR` une dernière fois** entre la fin de `ParkDelay` et l'embranchement `Release` (si le SGI de réveil émis par Windows arrive pendant le dernier `ParkDelay` ou juste après le saut, l'interruption reste pendante dans le GICC, bien qu'IRQ soit masqué par `cpsid aif`).
   - Plus critique sur le plan matériel : `Park.S` remplace `wfi` par une boucle active `ParkDelay` de `0x40000` itérations non cachées pour surveiller la corde `VolUp + VolDown`. Cela maintient les 3 cœurs secondaires actifs à 1,2 GHz (`CpuFreqDxe` élève toute la grappe A15) en permanence pendant que Windows tourne (ou attend dans le firmware si certains cœurs restent garés).

3. **`drivers/common/oslog.h` non thread-safe en SMP** `[PROUVÉ : drivers/common/oslog.h:8-10, 79-90]`  
   Le commentaire de `oslog.h` l'indique explicitement : *« Only CPU0 runs, so raising to HIGH_LEVEL keeps writers from interleaving; exclusives (Interlocked*) are not usable on uncached memory. »*  
   En SMP (v6G), `KeRaiseIrql(HIGH_LEVEL)` ne bloque que le CPU local. Deux pilotes (ex. `exynossd` et `exynosdwc3`) sur deux CPU distincts lisent et incrémentent `Ring->Head` en concurrence sans verrou inter-CPU (`KSPIN_LOCK` en mémoire cacheable normale, ou tampon par CPU), corrompant `Ring->Head` et l'anneau `0x9E090000`.

4. **Contradiction observée entre le blocage C1 (v6F) et le redémarrage de v6G** `[PROUVÉ : docs/54-etat-13-12-metro-tactile-1200mhz.md:18-19]`  
   - En mono-cœur (v6F), un redémarrage propre depuis Windows bloque après `exynossd: fence 0x07` : le reset final n'a pas lieu.
   - En 4 cœurs (v6G), Windows *« démarre puis se fige environ une minute après les pilotes, et redémarre »*.
   **[DÉDUIT]** Si Windows réussit à redémarrer tout seul après un gel d'une minute sous v6G (probablement un bugcheck `0x101 CLOCK_WATCHDOG_TIMEOUT` avec `AutoReboot=1`, ou un reset matériel WDT/thermique), soit `RT->ResetSystem` **fonctionne** quand il est appelé depuis le chemin bugcheck (ce qui prouverait que le blocage C1 du reboot normal est dans le shutdown PnP/ACPI/hal avant `ResetSystem`), soit c'est un **reset matériel** (watchdog ou coupure thermique TMU/PMIC avec 4×A15 à 1,2 GHz).  
   **Test discriminant :** lire `PMU RST_STAT` (`0x10040404`) et `S2MPS11 OFFSRC` (`0x0A`) dès l'entrée de `DiagSeq`/`DiagTraceDxe` après un gel v6G pour savoir si le redémarrage était logiciel (`SWRESET`) ou matériel (`WDTRESET` / `TSD`).

### 1.3 Écarts matériels hérités SM-T805Y (`chagalllte`) / SM-P900 (`v1awifi`) dans le dépôt

- **[PROUVÉ : firmware/Exynos5420Pkg/AcpiTables/Dsdt.asl:291-306]** `Dsdt.asl` déclare encore `EHC0` (`PNP0D20`, modem LTE Intel XMM7160 sur HSIC), qui n'existe pas sur la SM-T700 Wi-Fi (`klimtwifi`).
- **[PROUVÉ : Dsdt.asl:201-215]** Le nœud `WLAN` (`EXYN5009`) déclare `Memory32Fixed (ReadWrite, 0x12210000, 0x00001000)` (alors que `SDC0` et `EMMC` mappent `0x2000` octets) et ne liste aucune ressource `GpioIo`/`GpioInt` ni ressource horloge.
- **[PROUVÉ : drivers/common/ExPmicIf.h:2]** `ExPmicIf.h` décrit un PMIC `MAX77802` à l'adresse I2C `0x09` (hérité de la SM-P900 `v1awifi`), alors que la SM-T700 utilise un **S2MPS11** à l'adresse **`0x66`** sur HSI2C3 (`CpuFreqDxe.c:4, 82`, `DwMmcHcDxe.c:198`). Tout futur pilote PMIC Windows devra viser S2MPS11 (`0x66`), pas MAX77802 (`0x09`).

---

## 2. Évaluation des options SMP (livrable G4)

### Option (a1) [RECOMMANDÉE EN PRIORITÉ] — Utiliser `Capabilities = 0x231` (`TIMER_PER_PROCESSOR` sans `0x10000`) avec état interne indexé par `MPIDR` dans `halextvirt`

- **Principe :** Dans `hal.dll` 9600 ARM, la RE du doc 48 (`docs/48:12-13`) montre :
  - `Capabilities & 0x10000` (`0x8001ae12`) → demande au HAL d'allouer un contexte par CPU via `HalQueryMaximumProcessorCount` (`0x80021b08`) → crash `0x5C/0x8000/0xB` à l'init des extensions.
  - `Capabilities & 0x1` (`TIMER_PER_PROCESSOR`) indique au HAL que le timer (PPI 27, identique sur tous les cœurs dans le GIC-400) doit être initialisé et armé **sur chaque CPU** (`VirtInitialize`, `VirtArmTimer`, `VirtAcknowledgeInterrupt`, `VirtStop` appelés localement sur CPU0..CPU3).
  - En posant `VIRT_CAP_INTERRUPT_9600 = 0x231` (donc `0x230 | 0x1`, **sans `0x10000`**), le HAL ne touche pas le chemin `0x10000` fatal à l'enregistrement, mais sait que l'interruption timer est locale par processeur !
- **Contrainte critique côté `halextvirt` :** Sans `0x10000`, le HAL passe le **même pointeur `TimerData`** (`VIRT_INTERNAL_DATA`) aux callbacks quel que soit le CPU courant `[DÉDUIT]`. Or `VirtArmTimer` et `VirtAcknowledgeInterrupt` stockent aujourd'hui `Mode`, `LastCompareValue` et `PeriodicInterval` dans un struct unique (`halextvirt.c:92-98`). En SMP, CPU1 écraserait le `LastCompareValue` de CPU0 !  
  **Solution :** Dimensionner `VIRT_INTERNAL_DATA` avec un sous-tableau `Cpu[4]` indexé par `MPIDR & 3` (`mrc p15, 0, r0, c0, c0, 5`) :
  ```c
  typedef struct _VIRT_CPU_STATE {
      TIMER_MODE Mode;
      ULONGLONG  LastCompareValue;
      ULONGLONG  PeriodicInterval;
  } VIRT_CPU_STATE;

  typedef struct _VIRT_INTERNAL_DATA {
      VIRT_TIMER_TYPE Type;
      VIRT_CPU_STATE  Cpu[4];
  } VIRT_INTERNAL_DATA, *PVIRT_INTERNAL_DATA;
  ```
  `CNTV_CVAL` et `CNTV_CTL` en CP15 sont déjà **banqués matériellement par cœur** dans le Cortex-A15 `[SOURCE : ARMv7-A ARM B4.1.33/34]`. Il faut également s'assurer que le PPI 27 est bien activé dans `GICD_ISENABLER0` (`0x10481100`, bit 27 = `1u << 27`) sur chaque CPU secondaire au démarrage (`GICD_ISENABLER0` est banqué par CPU dans GICv2).
- **Preuve / Validation (2 étapes sans flash) :**
  1. *Vérification RE statique (5 min par Claude/Codex dans `hal.dll` 9600) :* chercher toutes les références à `HalQueryMaximumProcessorCount` et au bit `0x1` de `[timer+0xA0]` dans `HalRegisterTimer` (`0x8001ad78`) et `HalpTimerInitialize`. Confirmer que `0x231` n'appelle pas `HalQueryMaximumProcessorCount` et qu'il appelle `Initialize`/`ArmTimer` sur chaque CPU démarré par `KeStartAllProcessors`.
  2. *Test matériel sur microSD (kit WinRE + `halextvirt` rev4, avec `PUBLISH_PARKED_CPUS=1`) :* ajouter 3 compteurs `InitCount[4]`, `ArmCount[4]`, `AckCount[4]` dans une page `0x9E07F200` (zone HEI réservée) et démarrer avec `halextvirt` `0x231`.
     - **Succès attendu :** plus de bugcheck `0x5C/0x8000` ; après 10 s sous Windows, un dump de `0x9E07F200` (ou `usbdbg.py peek`) montre `InitCount[0..3] >= 1`, `ArmCount[0..3] > 0`, `AckCount[0..3] > 0` croissant sur les 4 cœurs, et Windows reste stable au-delà de 5 minutes sans gel.
     - **Échec attendu :** soit un nouveau code `0x5C` à l'init (ex. si `0x1` seul appelle aussi `HalQueryMaximumProcessorCount` ailleurs), soit `InitCount[1..3] == 0` (le HAL ignore `0x1` sans `0x10000` ou `GICD_ISENABLER0` bit 27 n'est pas armé sur CPU 1..3).

### Option (a2) — Enregistrement différé du timer par processeur (ou `HalUpdateTimerCapabilities`)

- **Analyse :**
  - *Enregistrement différé via `AddResourceGroup` :* **Impossible** via l'API d'extension HAL documentée `[PROUVÉ : halext/halextvirt/halext.h:15-32]`. L'extension n'exporte que `AddResourceGroup` et `GetSecurityCookie`. Le HAL appelle `AddResourceGroup` une seule fois au tout début du boot (phase 0), avant le démarrage des AP et avant que `HalQueryMaximumProcessorCount` ne connaisse les cœurs de la MADT. Aucun mécanisme d'enregistrement de timer « phase 1 » n'existe dans `OS_EXTENSION_HAL_EXTENSION_EXPORTS`.
  - *`HalUpdateTimerCapabilities` (`halext.h:100-104`) :* Cette fonction importée du HAL met à jour les bits de capacités d'un timer déjà enregistré (`SetNewCapabilities` / `ClearNewCapabilities`). **[HYPOTHÈSE à vérifier dans `hal.dll` 9600]** Même si `UpdateTimerCapabilities` était appelée depuis `VirtInitialize` au moment du démarrage des CPU, `VirtInitialize` s'exécute encore avant `KeStartAllProcessors` pour le timer global, et `HalUpdateTimerCapabilities` ne réalloue probablement pas le tableau par-CPU interne créé lors de `HalRegisterTimer` (`0x10000`).
- **Preuve qui la tranche :** Inspection de `HalUpdateTimerCapabilities` dans `hal.dll` 9600 (vérifier si `0x10000` est accepté dans `SetNewCapabilities` et s'il réalloue `Timer->InternalData` par CPU). Priorité inférieure à (a1).

### Option (b) — Utiliser les timers locaux du MCT Exynos (`L0..L3`)

- **Matériel Exynos 5420 :** Le bloc Multi-Core Timer (`0x101C0000`) possède 4 compteurs/comparateurs locaux A15 (`L0` à `+0x300`, `L1` à `+0x400`, `L2` à `+0x500`, `L3` à `+0x600`, cadencés à 24 MHz sur un diviseur) `[SOURCE : Linux drivers/clocksource/exynos_mct.c, arch/arm/boot/dts/exynos5420.dtsi]`.
- **Pourquoi cette option est MAUVAISE / bloquée sous Windows 8.1 HAL :**
  - Sur Exynos 5420, les interruptions des 4 timers locaux du MCT ne sont **pas** un PPI partagé sur un seul GSIV : elles sont câblées comme **4 GIC SPI distincts** :
    - `L0` → GIC SPI 120 (**GSI 152**)
    - `L1` → GIC SPI 121 (**GSI 153**)
    - `L2` → GIC SPI 122 (**GSI 154**)
    - `L3` → GIC SPI 123 (**GSI 155**)  
    `[SOURCE : Linux arch/arm/boot/dts/exynos5420.dtsi]`
  - Or `TIMER_INITIALIZATION_BLOCK` (`halextvirt.c:300`) ne décrit **qu'un seul `Interrupt.Gsi`**. Si l'on enregistre un timer par processeur (`0x1`), le HAL connecte le **même GSIV** sur tous les cœurs (modèle PPI ARM). Si l'on enregistre 4 timers globaux avec 4 GSIV différents (`152..155`), le HAL ne choisit qu'**un seul** timer pour le rôle d'horloge système (`HalpTimerClockSource` / `HalpTimerClockInterrupt` — sélecteur du 2e rôle `0x8001c3b8`) et ignore les 3 autres !
  - De plus, un SPI dans le GICv2 ne peut cibler les cœurs secondaires que si `GICD_ITARGETSR` et les affinités d'interruption HAL sont explicitement routés par cœur, ce que le sélecteur d'extension HAL ne fait pas pour des `TIMER_INITIALIZATION_BLOCK` séparés.
- **Verdict :** Option (b) écartée (sauf à écrire un pilote non documenté interceptant manuellement le répartiteur GIC).

### Option (c) — Recourir aux IPI d'horloge du HAL (timer global `0x230` + distribution IPI)

- **Principe :** Sur x86 (avant l'APIC/TSC-deadline fiable) ou ARM avec timer global unique, certaines versions du HAL Windows reçoivent l'interruption d'horloge sur CPU0 (`KnownType = 0xB`, `Capabilities = 0x230`), puis l'ISR du HAL envoie un **IPI d'horloge** (`HalSendSoftwareInterrupt` / GIC SGI) aux CPU 1..3 pour exécuter `KeUpdateRunTime` sur chaque cœur.
- **Pourquoi le gel de v6G contredit ou complique cette piste :**
  - Si `hal.dll` 9600 ARM gérait déjà automatiquement la distribution par IPI lorsque le timer d'horloge sélectionné n'a pas le bit `0x1` (`0x230`), **v6G n'aurait pas gelé faute de tick** — à moins soit :
    1. que `hal.dll` 9600 ARM suppose un timer par processeur sur ARMv7 et **n'envoie pas** d'IPI d'horloge (d'où le gel exact à ~1 min, cohérent avec `CLOCK_WATCHDOG_TIMEOUT` ou blocage du scheduler/DPC sur CPU 1..3), soit
    2. que le gel v6G vienne d'un des autres défauts listés en §1.2 (`CNTKCTL=2` manquant sur CPU1..3, `oslog.h` sans spinlock, ou thermal/watchdog).
- **Test qui tranche :** Inspecter dans `hal.dll` 9600 la fonction ISR du timer d'horloge (`HalpClockInterrupt` / `HalpTimerClockInterruptStub`, appelante de `KeUpdateSystemTime` / `KeUpdateRunTime`) et vérifier si elle teste `ClockTimer->Capabilities & 1` pour diffuser un SGI vers les autres processeurs actifs. Si ce test est absent (c.-à-d. `hal.dll` ARM suppose toujours un timer par CPU ou ne diffuse jamais d'IPI), l'option (c) est impossible sans patcher `hal.dll` (interdit).

### Option (d) — GTDT + `CNTFRQ` programmé par le firmware

- **Propriétaire de `CNTFRQ` sur Exynos 5420 :** `[SOURCE : ARMv7-A Architecture Reference Manual, section B4.1.21 "CNTFRQ, Counter Frequency register"]`
  - `CNTFRQ` (`CP15 c14, 0, c0, 0`) n'est **writable qu'en mode Secure PL1** (ou Secure Monitor).
  - En **Non-Secure PL1 (SVC)** et Non-Secure PL2 (HYP), toute écriture (`MCR p15, 0, Rt, c14, c0, 0`) provoque immédiatement une exception **Undefined Instruction**, car `CNTFRQ` est en lecture seule en monde Non-Secure.
  - `[PROUVÉ : Park.S:6-7, chagallmin.dsc:200]` S-Boot (Samsung TrustZone, intouchable selon la règle de sécurité n°1) garde l'état Secure et lance notre UEFI EDK2 en **Non-Secure SVC (PL1)**, en laissant `CNTFRQ = 0` sur tous les cœurs `[PROUVÉ : docs/48, halextvirt.c:30]`.
  - `[SOURCE : Linux arch/arm/mach-exynos/firmware.c]` Le moniteur sécurisé Samsung/Exynos 5420 expose les SMC pour `CPU_BOOT_REG` (`SYSRAM_NS`), L2 cache et power-down, mais **n'expose aucun appel SMC permettant au monde Non-Secure de programmer `CNTFRQ`**.
- **Verdict :** Option (d) **architecturalement impossible** sans modifier S-Boot/TrustZone (strictement hors limites). C'est d'ailleurs la raison d'être de `halextvirt`.

---

## 3. Autres causes à vérifier si le gel v6G persiste après correction du tick

Si l'option (a1) (`0x231` + état par CPU) donne bien des ticks sur CPU0..3 mais que Windows continue à geler ou rebooter :

| Cause suspectée | Preuve / Mécanisme | Test discriminant |
|---|---|---|
| **`CNTKCTL = 2` manquant sur CPU1..3** | `Park.S` ne règle pas `CNTKCTL`; un appel user-mode `CNTVCT` (QPC) sur CPU 1..3 lève `Undef` | Ajouter `mov r0, #2 / mcr p15, 0, r0, c14, c1, 0 / isb` dans `Park.S` avant `Park:` |
| **`oslog.h` corrompt `Ring->Head` en SMP** | `OsLogWrite` (`oslog.h:79-90`) n'a que `KeRaiseIrql(HIGH_LEVEL)`, pas de verrou inter-CPU | Protéger `OsLogWrite` par un `KSPIN_LOCK` global par pilote (ou désactiver `OsLog` sur un run test) |
| **GIC-400 PPI 27 masqué sur CPU1..3** | `Park.S:87-88` écrit `0xFFFF` dans `GICD_ISENABLER0` (SGIs 0..15 seulement), pas le bit 27 (`0x08000000`) | Vérifier si Windows `hal.dll` active le bit 27 de `GICD_ISENABLER0` sur chaque CPU, ou le lire à `0x10481100` après 30 s |
| **Surchauffe 4×A15 à 1,2 GHz** | `CpuFreqDxe` monte `BUCK2` à `1,0625 V` et `1,2 GHz` sans gestion thermique Windows ni `WFI` dans `Park.S` | Lire les capteurs TMU0..3 (`0x10060000..0x1006C000`) et `RST_STAT (0x10040404)` au reboot suivant dans `DiagSeq` |
| **`Park.S` `Release` : SGI résiduel / `ACTLR.SMP`** | `Park.S:154-168` ne draine pas `GICC_IAR` en sortie et ne vérifie pas si `ACTLR` (`bit 6 SMP`) est identique à CPU0 | Comparer `FW_ACTLR` et `FW_SCTLR` des boîtes `0x9E081808..0x9E083814` avec ceux de CPU0 |

---

## 4. Plan d'action concret recommandé pour C2

1. **Sans flash, sur `hal.dll` 9600 (Claude / Codex) :**
   - Vérifier les deux seuls points dans `hal.dll` :
     1. `Capabilities = 0x231` (`0x1` sans `0x10000`) passe-t-il `HalRegisterTimer` sans appeler `HalQueryMaximumProcessorCount` ?
     2. `HalpClockInterrupt` envoie-t-il un IPI d'horloge quand `!(Caps & 1)` ?
2. **En parallèle côté firmware (prochain build C2, uniquement après test C1/reboot) :**
   - Dans `Park.S` : ajouter `CNTKCTL = 2` (`PL1VCTEN`), drainer `GICC_IAR`/`EOIR` dans `Release` avant `bx r11`, et utiliser `wfi` (ou garder la corde uniquement si un drapeau mémoire le demande) une fois le système stable.
   - Dans `DiagSeq` / `DiagTraceDxe` : enregistrer `PMU RST_STAT (0x10040404)` à chaque démarrage pour distinguer immédiatement un crash logiciel (`SWRESET`) d'un watchdog/thermique.
3. **Côté `halextvirt` (kit microSD, aucun flash) :**
   - Si le point 1.1 est positif : passer `halextvirt.c` en `VIRT_CAP_INTERRUPT_9600 = 0x231` avec `VIRT_CPU_STATE Cpu[4]` indexé par `MPIDR & 3` et compteurs diagnostiques par CPU en `0x9E07F200`.
