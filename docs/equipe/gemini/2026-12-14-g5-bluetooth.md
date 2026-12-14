# Mission G5 — Bluetooth BCM4354 (SM-T700) : matériel, architecture RT 8.1, plan B1→B3

Auteur : Gemini · Date : 2026-12-14 · Statut : B1 implémenté et compilé (`exynosbt.sys = 15368 o`), zéro écriture PMIC.

---

## 1. Spécification matérielle vérifiée (`[PROUVÉ]`)

Sources : `third_party/kernel-klimt`, `third_party/klimt-common` et [`firmware/Exynos5420Pkg/AcpiTables/Dsdt.asl`](../../../firmware/Exynos5420Pkg/AcpiTables/Dsdt.asl#L221-L249).

### 1.1 Puce et horloge 32,768 kHz
- **Puce combo Wi-Fi + Bluetooth :** Broadcom **BCM4354** (même silicium que le Wi-Fi SDIO).
- **Horloge 32 kHz (`RTCCLK`) :** `S2MPS11_REG_RTC_CTRL` (`0x0B`) bit 2 (`BT_32KHZ`) déjà confirmé à `1` (`RTC_CTRL=0x17`) au démarrage lors du test `bcmwifi` J1. **Aucune écriture PMIC/tension requise.**

### 1.2 Contrôleur UART0 (`UAR0` / `s5pv210-uart.0`) et CMU
- **DSDT (`Dsdt.asl:221-230`) :** `Device (UAR0)`, `_HID "EXYN5011"`, `Memory32Fixed (ReadWrite, 0x12C00000, 0x00000100)`, `Interrupt (Level, ActiveHigh, Exclusive) { 83 }` (SPI 51 = GSI 83).
- **FIFOs et diviseur (`drivers/tty/serial/samsung.c:2182-2207`) :**
  - FIFO TX = **256 octets**, FIFO RX = **256 octets** (`S5PV210_UFSTAT_TXMASK = 0xFF<<16`, `TXFULL = 1<<24`, `RXMASK = 0xFF`, `RXFULL = 1<<8`, `arch/arm/plat-samsung/include/plat/regs-serial.h:257-262`).
  - `has_fracval = 1` : registre `UFRACVAL (+0x2C)` directement encodé sur 4 bits (`0..15`, pas de table `UDIVSLOT`), soit `baud = sclk_uart0 / ((UBRDIV + 1) * 16 + UFRACVAL)`.
  - `mach-universal5420.c:82-103` : `UCON[11:10] = 0` (`clk_uart_baud0` unique via CMU), `ULCON = 0x03` (8N1), Auto Flow Control hardware via `UMCON = 0x10` (`AFC = 1`, `samsung.c:1262`).
- **Horloges CMU PERIC (`arch/arm/mach-exynos/include/mach/regs-clock.h:447,464,490,543`, `clock-exynos5420.c:2022-2031,2446-2450,3120-3130`, base `PERIC_PA = 0x10020000`) :**
  - `EXYNOS5_CLKGATE_IP_PERIC (+0x950)` : bit `0` (`1<<0`) = PCLK UART0.
  - `EXYNOS5_CLKSRC_PERIC0 (+0x250)` : bits `[6:4]` = `UART0_SEL` (`0` = `clk_xtal` 24 MHz, `1` = `mout_cpll`, `2` = `mout_dpll`, `3` = `mout_mpll`, `4` = `mout_spll`).
  - `EXYNOS5_CLKSRC_MASK_PERIC0 (+0x350)` : bit `4` (`1<<4`) = `UART0_MASK` (`1` = démasqué).
  - `EXYNOS5_CLKDIV_PERIC0 (+0x558)` : bits `[11:8]` = `UART0_RATIO` (diviseur `= ratio + 1`).
  - **En B1 (115 200 bps) :** `UART0_SEL = 0` (`clk_xtal` = 24 MHz exact, indépendant de toute PLL), `UART0_RATIO = 0` → `div16 = 208`, `UBRDIV = 12`, `UFRACVAL = 0` → **115 384,6 bps (+0,16 %)**.
  - **En B2 (3 Mbit/s) :** `sclk_uart0 >= 16 * 3 000 000 = 48 MHz` requis (ex. lire la PLL choisie — `mout_dpll` 600 MHz / 10 = 60 MHz → `UBRDIV=0, UFRACVAL=4` exact).

### 1.3 Broches UART0 et GPIO de contrôle (`gpio-klimt-3g-rev00.h`, `board-klimt-gpio.c`, `board-bluetooth-bcm4339.c`)
| Signal | Broche SoC | N° `exynosgpio` (`Dsdt.asl`) | Base MMIO / Banque | Configuration active |
|---|---|---|---|---|
| `BT_UART_RXD` | `EXYNOS5420_GPA0(0)` | — | `GPIO_B 0x14010000` (`+0x000`) | `SFN(2)`, Pull None |
| `BT_UART_TXD` | `EXYNOS5420_GPA0(1)` | — | `GPIO_B 0x14010000` (`+0x000`) | `SFN(2)`, Pull None |
| `BT_UART_CTS` | `EXYNOS5420_GPA0(2)` | — | `GPIO_B 0x14010000` (`+0x000`) | `SFN(2)`, Pull None |
| `BT_UART_RTS` | `EXYNOS5420_GPA0(3)` | — | `GPIO_B 0x14010000` (`+0x000`) | `SFN(2)`, Pull None |
| `BT_EN` (`BT_REG_ON`) | `EXYNOS5420_GPG0(7)` | pin `47` | `GPIO_LB 0x14000000` (`+0x080`) | Sortie, actif **HAUT (`1`)**, délai ≥ 100 ms (`board-bluetooth-bcm4339.c:114-116`) |
| `BT_WAKE` | `EXYNOS5420_GPX3(2)` | pin `10` | `GPIO_RT 0x13400000` (`+0xC60`) | Sortie, actif **HAUT (`1`)** pour réveiller/maintenir la puce |
| `BT_HOST_WAKE` | `EXYNOS5420_GPX2(1)` | pin `17` | `GPIO_RT 0x13400000` (`+0xC40`) | Entrée, Pull None (`board-bluetooth-bcm4339.c:263-264`), actif HAUT |

> [!CAUTION]
> **Cohabitation critique sur `GPG0` avec le son (`wm5102test`) :**
> `GPG0` porte aussi `GPG0(1)` (`CODEC_LDOENA`) et `GPG0(6)` (`CODEC_/RESET`). Toute écriture sur `GPG0` doit **impérativement** masquer uniquement le bit `7` (`DAT`), le quartet `[31:28]` (`CON`) et la paire `[15:14]` (`PUD`). De même sur `GPA0`, seuls les bits `[15:0]` (`GPA0(0..3)`) doivent être touchés (`GPA0(4..7)` préservés).

### 1.4 Firmware patchram (`.hcd`) et statut légal
- `[PROUVÉ]` `third_party/klimt-common/bluetooth/bt_vendor.conf:1-6` :
  - `UartPort = /dev/ttySAC0`
  - `FwPatchFilePath = /vendor/firmware/`
  - `FwPatchFileName = bcm4350_V0301.0609.hcd` (les ROMs Samsung BCM4354 utilisent historiquement la famille `bcm4350_*.hcd` en vendor Samsung).
- **Disponibilité légale :** contrairement au Wi-Fi (`brcm/brcmfmac4354-sdio.bin`), **`linux-firmware` ne redistribue pas le patchram Bluetooth Broadcom `.hcd` du BCM4354**.
- **Source légale retenue :** extraction par `adb` ou depuis la partition Android locale du SM-T700 de tao (`/vendor/firmware/bcm4350_*.hcd` ou `/system/etc/firmware/*.hcd`), comme pour la NVRAM Wi-Fi, puis copie dans `\SystemRoot\System32\drivers\exynosbt\` en B2. La sonde B1 exécute `HCI_Read_Local_Version_Information` et `HCI_Read_Local_Name` pour relever la révision ROM exacte avant B2.

---

## 2. Comparaison d'architecture Windows RT 8.1 ARM32 : (a) vs (b)

### Vérification WDK (`[PROUVÉ]`, `$HOME/s2/winsdk/wdk10`)
- Le WDK fournit `Include/10.0.19041.0/km/bthxddi.h` (`IOCTL_BTHX_GET_VERSION`, `IOCTL_BTHX_SET_VERSION`, `IOCTL_BTHX_QUERY_CAPABILITIES`, `IOCTL_BTHX_WRITE_HCI`, `IOCTL_BTHX_READ_HCI`) ainsi que `sercx/2.0/sercx.h` et `sercxstubs.lib`.
- **Constat clé sur Windows 8.1 / RT 8.1 :** Microsoft fournit la pile Bluetooth inbox **`bthmini.sys` + `bthport.sys`** (`Bth.inf`), qui se lie à un PDO compatible **`MS_BTHX_BTHMINI`**, mais **ne fournit pas de pilote générique « Serial HCI Bus » inbox** pour UART arbitraire (`serialhcibus` dans `Windows-driver-samples` est un gabarit WDK à compiler en pilote vendeur).

| Critère | Option (a) : `SerCx2` (`EXYN5011`) + `BTHX` (`EXYN5012`) | Option (b) retenue : KMDF monolithique (`UART0` + `BTHX`) sur `ACPI\EXYN5011` |
|---|---|---|
| Nombre de pilotes à écrire/installer | **2** (`exynosuart.sys` + `exynosbt.sys`) | **1** (`exynosbt.sys`) |
| Dépendances DSDT / ResourceHub | `BTH0` (`EXYN5012`) reste en **Code 51** tant que `UAR0` et `GPIO` ne servent pas ses handles | **Zéro dépendance** : `UAR0 EXYN5011` est déjà actif dans la DSDT, testable sans flash UEFI |
| Complexité / latence IRQ / patchram | Délégation I/O SerCx2 + GpioClx + sérialisation 3 Mbps délicate | Accès MMIO direct UART0 (FIFOs 256 o, `UFCON`, `UMCON`, `UBRDIV`/`UFRACVAL`, GSI 83) |
| Intégration Windows 8.1 finale (B3) | Énumère `MS_BTHX_BTHMINI` | Identique : énumère un PDO `MS_BTHX_BTHMINI` → **`bthmini.sys` + `bthport.sys`** inbox |

**Décision :** retenir l'**option (b)** sur **`ACPI\EXYN5011`**. Si l'on souhaite ultérieurement utiliser `EXYN5012` directement en DSDT, il suffira d'y basculer les ressources ou de retirer `UartSerialBus`.

---

## 3. Plan de déploiement par jalons (testables à distance)

### Jalon B1 — Transport UART0 + Réveil puce + `HCI_Reset` *(implémenté et compilé)*
- Pilote : [`drivers/exynosbt/`](../../../drivers/exynosbt/exynosbt.c), lié à `ACPI\EXYN5011` (repli `ROOT\EXYN5011`).
- Polling UART0 à `PASSIVE_LEVEL` dans un `WDFWORKITEM` (aucun risque d'orage IRQ).
- Séquence :
  1. CMU UART0 sur `clk_xtal` (24 MHz), 115 200 bps 8N1, AFC RTS/CTS (`UMCON = 0x10`).
  2. `GPA0(0..3) = SFN(2)`, `BT_WAKE = 1` (`GPX3(2)`), reset propre `BT_EN = 0` (25 ms) → `BT_EN = 1` (`GPG0(7)` masqué) → attente 150 ms.
  3. Trace `UMSTAT` (CTS=1 ?) et `BT_HOST_WAKE` (`GPX2(1)`), vidage d'éventuels octets boot.
  4. Envoi `HCI_Reset` (`01 03 0C 00`) → attente H4 Event `04 0E 04 01 03 0C 00` (avec repli diagnostique sans AFC si CTS=0).
  5. En cas de succès : `HCI_Read_Local_Version_Information` (`01 01 10 00`), `HCI_Read_BD_ADDR` (`01 09 10 00`), `HCI_Read_Local_Name` (`01 14 0C 00`).
- Critère de validation : ligne `exynosbt: B1 PASS hci_reset=OK ... manuf=0x000f` dans `usbdbg.py oslog`.

### Jalon B2 — Téléchargement Patchram `.hcd` + Passage à 3 Mbit/s
- Prérequis : tao/Claude extraient le `.hcd` depuis Android (`/vendor/firmware/bcm4350_*.hcd`) vers `\SystemRoot\System32\drivers\exynosbt\bcm4354.hcd` (+ option registre `BdAddr` pour remplacer l'adresse par défaut si besoin, comme `MacAddress` sur `bcmwifi`).
- Séquence Broadcom H4 standard :
  1. `HCI_Reset` (`0x0C03`) à 115 200 bps.
  2. **`HCI_VSC_Download_Minidriver`** (`0xFC2E`, param len `0`) → attente Command Complete `status=0x00`, pause `50 ms` (le bootloader RAM entre en mode chargement).
  3. Lecture du `.hcd` en blocs séquentiels : chaque enregistrement est `[opcode_lo, opcode_hi, len, payload[len]]`, préfixé par `0x01` H4 Command, envoyé et acquitté par Command Complete `status=0x00` (`0xFC4C` write RAM, puis `0xFC4E` launch RAM en fin de `.hcd`). Pause `250 ms` après le dernier paquet (`launch`).
  4. `HCI_Reset` (`0x0C03`) à 115 200 bps pour vérifier que le firmware RAM répond.
  5. **`HCI_VSC_Update_UART_Baud_Rate`** (`0xFC18`, payload 6 octets : `00 00 <baud:4 LE>` = `00 00 C0 C6 2D 00` pour `3 000 000`) → attente Command Complete à 115 200 bps → bascule CMU `UART0_SEL` vers `mout_dpll` divisée à `60 MHz` + `UBRDIV=0, UFRACVAL=4` (3,000 Mbit/s exact).
  6. Optionnel : **`HCI_VSC_Write_BD_ADDR`** (`0xFC01`, 6 octets LE).
- Critère de validation : `exynosbt: B2 PASS fw_bytes=... baud=3000000`.

### Jalon B3 — Pile Bluetooth Windows RT 8.1 (`BTHX` DDI + `bthmini.sys`)
- Transformation de `exynosbt.sys` en **bus driver KMDF** :
  1. Au terme de l'init B2 réussie, création d'un PDO enfant statique (`WdfChildListAddOrUpdateChildDescriptionAsPresent` ou `WdfPdoInitAllocate`) avec :
     - HardwareID : `ACPI\EXYN5011_BTH` (ou similaire)
     - **CompatibleID : `MS_BTHX_BTHMINI`** (déclenche automatiquement l'INF inbox **`Bth.inf` → `bthmini.sys` + `bthport.sys`**).
  2. Passage du transport UART0 en **mode interruption GSI 83** (`WdfInterruptCreate` sur `Interrupt {83}`, `UFCON` triggers RX/TX, `UCON` RX timeout + RX/TX interrupt, démasquage `UINTM`), buffer circulaire RX H4 réassemblant complet `0x04` Event et `0x02` ACL avant complétion asynchrone.
  3. Implémentation des 5 IOCTL internes de `bthxddi.h` dans la file interne `EvtIoInternalDeviceControl` du PDO :
     - `IOCTL_BTHX_GET_VERSION` / `IOCTL_BTHX_SET_VERSION` (`BTHX_DDI_VERSION_1`)
     - `IOCTL_BTHX_QUERY_CAPABILITIES` (`MaxAclTransferInSize = 1024`, `ScoSupport = ScoSupportNone` au début, `IsDeviceIdleCapable = FALSE` puis LPM `BT_WAKE`/`BT_HOST_WAKE`)
     - `IOCTL_BTHX_WRITE_HCI` (sérialisation des paquets `HciPacketCommand`/`HciPacketAclData` préfixés par `Type` vers UART0 TX)
     - `IOCTL_BTHX_READ_HCI` (dépilement ou mise en file manuelle des paquets `HciPacketEvent`/`HciPacketAclData` vers `BTHX_HCI_READ_WRITE_CONTEXT`)
- Critère de validation : apparition du contrôleur **Bluetooth** dans le Gestionnaire de périphériques et les Paramètres PC Windows 8.1, détection d'appareils BT à proximité.

---

## 4. Guide d'installation et test distant B1

1. Compiler (déjà validé à `0 erreur, 0 warning`) :
   ```sh
   cd drivers && sh build-driver.sh exynosbt exynosbt/exynosbt.c
   ```
   Binaire testé : `exynosbt.sys` = **`15 368` octets**.
2. Installer `exynosbt.inf` sur **`ACPI\EXYN5011`** (aucune modification DSDT / UEFI requise). Note : si un kit WinRE / `DISM /Add-Driver /ForceUnsigned` est utilisé hors ligne, PnP liera automatiquement `ACPI\EXYN5011` (`UAR0`) à `exynosbt.sys` au redémarrage.
3. Lire `usbdbg.py oslog` — résultat attendu :
   ```
   exynosbt: DriverEntry=00000000 (G5-B1)
   exynosbt: PrepareHardware UartPa=12c00000 ok=1
   exynosbt: power-on afc=1 BT_EN=1 BT_WAKE=1 HOST_WAKE=... UMSTAT=01 (CTS=1)
   exynosbt: HCI_Reset RX[7]: 04 0e 04 01 03 0c 00
   exynosbt: version hci=... lmp=... manuf=0x000f lmp_subver=0x...
   exynosbt: bd_addr ...
   exynosbt: local_name="..."
   exynosbt: B1 PASS hci_reset=OK afc=1 manuf=0x000f lmp_subver=0x...
   exynosbt: BT_EN=0 restored (KeepPowerOn=0)
   ```
4. **En cas d'absence de réponse :** le pilote journalise l'état brut `UMSTAT` (CTS), `BT_HOST_WAKE`, `UFSTAT`, `UTRSTAT`, les octets partiels éventuels, et retente automatiquement sans contrôle de flux (`afc=0`) pour isoler immédiatement un problème CTS d'un problème de puce ou de baudrate.
