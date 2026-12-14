# Mission G5 — B2 (Patchram `.hcd` + 3 Mbit/s) & B3 (Transport Windows `BTHX` / `bthmini.sys`)

Auteur : Gemini · Date : 2026-12-14 · Statut : B2 + B3 implémentés et compilés (`exynosbt.sys = 29 704 o`), zéro écriture PMIC.

---

## 1. Résumé B1 → B2 → B3

- **Acquis B1 (validé matériellement) :** `HCI_Reset -> 04 0e 04 01 03 0c 00`, `hci=6`, `lmp_subver=0x610c`, `manuf=0x000f` (Broadcom), `local_name="BCM4350C0"`, `afc=1`, `CTS=1`.
- **Fichier patchram local (non versionné, non journalisé) :** `\SystemRoot\System32\drivers\bcm4350.hcd` (`82 608` o sur la tablette). Jamais un octet du contenu `.hcd` n'est copié dans `OS_LOG_RING` ni `DbgPrint`.

---

## 2. Fonctionnement détaillé

### 2.1 Jalon B2 (`drivers/exynosbt/exynosbt.c`)
1. **Paramètres registre (`Services\exynosbt\Parameters` puis clé pilote) :**
   - `EnableBthx` (`REG_DWORD`, défaut `1`) : active le passage automatique en mode bus `MS_BTHX_BTHMINI` (B3) après `B2 PASS`. Mettre à `0` pour tester B2 seul.
   - `KeepPowerOn` (`REG_DWORD`, défaut `0`) : quand `EnableBthx=0` (ou si B3 échoue), `1` laisse `BT_EN=1` et `BT_WAKE=1` en fin de sonde.
   - `TargetBaud` (`REG_DWORD`, défaut `3000000`) : débit cible post-patchram (`115200` possible en repli).
2. **Séquence patchram à 115 200 bps (`clk_xtal` 24 MHz, AFC=1) :**
   - `HCI_Reset (0x0C03)` + relevé ROM (`PreLmpSubver`).
   - Lecture noyau de `\SystemRoot\System32\drivers\bcm4350.hcd` (`ZwCreateFile` / `ZwQueryInformationFile` / `ZwReadFile` à `PASSIVE_LEVEL`, effacement `RtlZeroMemory` + libération systématique).
   - `HCI_VSC_Download_Minidriver (0xFC2E)` → Command Complete `0x00` → pause `50 ms`.
   - Envoi séquentiel de tous les enregistrements `[op_lo, op_hi, plen, payload[plen]]` préfixés par `0x01` H4 (`Write_RAM 0xFC4C`, etc.), chacun acquitté par Command Complete `status=0x00`. Envoi automatique de `Launch_RAM (0xFC4E, FF FF FF FF)` si le dernier enregistrement du `.hcd` ne l'était pas déjà, puis pause **`250 ms`** et vidage RX.
   - Vérification post-patchram toujours à 115 200 bps : `HCI_Reset (0x0C03)` + `HCI_Read_Local_Version_Information (0x1001)` + `HCI_Read_Local_Name (0x0C14)`.
3. **Passage à 3 Mbit/s (`SwitchControllerAndUartBaud`) :**
   - `SelectFastUartClock` lit dynamiquement `CLKSRC_TOP6` (`0x218`) et les registres PLL (`CPLL/DPLL/SPLL/MPLL_CON0` sur `PERIC_PA = 0x10020000`) avec la formule `FOUT = 24 MHz * MDIV / (PDIV << SDIV)`, puis choisit `(UART0_SEL, UART0_RATIO, UBRDIV, UFRACVAL)` satisfaisant `sclk_uart0 >= 48 MHz` avec l'erreur minimale sur `3 000 000 bps` (ex. `DPLL 600 MHz / 10 = 60 MHz -> UBRDIV=0, UFRACVAL=4 -> 3 000 000 Hz` exact).
   - Envoie `HCI_VSC_Update_UART_Baud_Rate (0xFC18, 00 00 C0 C6 2D 00)` à 115 200 bps → attend Command Complete `0x00` → bascule CMU `CLKSRC_PERIC0`/`CLKDIV_PERIC0` + `UBRDIV`/`UFRACVAL` + pause `15 ms` → re-vérifie `HCI_Reset (0x0C03)` et `HCI_Read_Local_Version_Information` à 3 Mbit/s (`B2 PASS`).

### 2.2 Jalon B3 (`drivers/exynosbt/exynosbt_bthx.c`)
- **Transport UART0 sous interruption (`WdfInterruptCreate` sur GSI 83) :**
  - `BthxInterruptIsr` : vide immédiatement la FIFO RX dans un tampon circulaire de 4096 o et masque `UINTM_TXD` sur interruption TX (niveau bas).
  - `BthxInterruptDpc` : désempile sous verrou d'interruption, réassemble les trames H4 (`HciPacketEvent = 0x04`, `HciPacketAclData = 0x02`) et pompe la file TX (`BthxPumpTx`).
- **PDO enfant `EXYNOSBT\BCM4354` avec CompatibleID `MS_BTHX_BTHMINI` (`WdfFdoAddStaticChild`) :**
  - Déclenche automatiquement l'INF inbox **`Bth.inf` → `bthmini.sys` + `bthport.sys`** sans modification DSDT.
  - Implémente les 5 IOCTL de `<bthxddi.h>` (en `METHOD_NEITHER` avec prise en charge `Type3InputBuffer`/`UserBuffer` + repli `SystemBuffer`, `KernelMode` vérifié) :
    - `IOCTL_BTHX_GET_VERSION` / `SET_VERSION` (`BTHX_DDI_VERSION_1`)
    - `IOCTL_BTHX_QUERY_CAPABILITIES` (`MaxAclTransferInSize = 1024`, `ScoSupport = ScoSupportHCIBypass`, `MaxScoChannels = 1`)
    - `IOCTL_BTHX_WRITE_HCI` (file TX + complétion avec `sizeof(ULONG)` octets écrits)
    - `IOCTL_BTHX_READ_HCI` (anneaux RX Event/ACL + files manuelles `WdfIoQueueDispatchManual` annulables)

---

## 3. Compilation & déploiement

1. Compilation ARM32 (validée à **0 erreur, 0 warning**, dossier `build/` supprimé) :
   ```sh
   cd drivers
   sh build-driver.sh exynosbt exynosbt/exynosbt.c exynosbt/exynosbt_bthx.c
   ```
   Taille du binaire généré : **`29 704` octets**.
2. Déploiement à distance (sans WinRE ni flash UEFI) :
   - Copier `C:\Windows\System32\drivers\bcm4350.hcd` sur la tablette (`82 608` o).
   - Remplacer `C:\Windows\System32\drivers\exynosbt.sys` par le nouveau binaire (`29 704` o) et redémarrer.
   - Optionnel : si on veut tester uniquement B2 sans lancer `bthmini.sys`, poser `EnableBthx=0` (et `KeepPowerOn=1`) dans `HKLM\SYSTEM\CurrentControlSet\Services\exynosbt\Parameters` avant redémarrage.
3. Journaux attendus (`usbdbg.py oslog`) :
   - `B2 PASS lmp_subver=0x610c->0x... baud=3000000 records=... bytes=82608`
   - `PDO EXYNOSBT\BCM4354 (compat MS_BTHX_BTHMINI) added`
   - `BTHX GET_VERSION -> 0x1`, `BTHX SET_VERSION <- 0x1`, `BTHX QUERY_CAPABILITIES acl=1024 sco=2 ch=1`
   - Puis les premiers `BTHX WRITE #1..#8` et `BTHX READ #1..#8` échangés avec `bthmini.sys` / `bthport.sys`.
