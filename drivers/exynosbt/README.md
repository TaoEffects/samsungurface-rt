# exynosbt — Bluetooth BCM4354 sur UART0 (SM-T700)

Pilote KMDF 1.13 ARM32 pour **G5-B1** (sonde `HCI_Reset`), **G5-B2** (patchram `.hcd` + 3 Mbit/s) et **G5-B3** (bus `MS_BTHX_BTHMINI` / `bthmini.sys`).

## Fichiers & prérequis
- Lié à `ACPI\EXYN5011` (`UAR0`, `0x12C00000`, IRQ 83 ; repli `ROOT\EXYN5011`).
- **Firmware local (non versionné, ne jamais commiter) :** `\SystemRoot\System32\drivers\bcm4350.hcd` (extrait localement de l'Android SM-T700).
- Broches masquées : `GPA0(0..3)` (`UART0`), `GPG0(7)` (`BT_EN`), `GPX3(2)` (`BT_WAKE`), `GPX2(1)` (`BT_HOST_WAKE`). Aucune écriture PMIC ; `GPG0(1)` et `GPG0(6)` (WM5102 audio) préservés.

## Compilation ARM32
```sh
cd drivers
sh build-driver.sh exynosbt exynosbt/exynosbt.c exynosbt/exynosbt_bthx.c
```

## Paramètres registre optionnels (`HKLM\SYSTEM\CurrentControlSet\Services\exynosbt\Parameters`)
- `EnableBthx` (`REG_DWORD`, défaut `1`) : `1` expose le PDO `MS_BTHX_BTHMINI` (`B3`) après `B2 PASS` ; `0` limite au jalon `B2`.
- `KeepPowerOn` (`REG_DWORD`, défaut `0`) : quand `EnableBthx=0` (ou si `B3` échoue), `1` laisse `BT_EN=1` après `B2 PASS`.
- `TargetBaud` (`REG_DWORD`, défaut `3000000`) : débit cible post-patchram (`115200` possible en repli).

## Logs attendus (`OS_LOG_RING`)
```
exynosbt: DriverEntry=00000000 (G5-B2/B3)
exynosbt: B1 PASS manuf=0x000f pre_lmp_subver=0x610c
exynosbt: hcd loaded size=82608 B
exynosbt: hcd streamed records=... bytes=82608 last_op=0xfc4e
exynosbt: baud plan sel=... ratio=... sclk=... ubrdiv=... ufrac=... actual=3000000
exynosbt: B2 PASS lmp_subver=0x610c->0x... baud=3000000 records=... bytes=82608
exynosbt: PDO EXYNOSBT\BCM4354 (compat MS_BTHX_BTHMINI) added
exynosbt: BTHX GET_VERSION -> 0x1
exynosbt: BTHX SET_VERSION <- 0x1
exynosbt: BTHX QUERY_CAPABILITIES acl=1024 sco=2 ch=1
```
