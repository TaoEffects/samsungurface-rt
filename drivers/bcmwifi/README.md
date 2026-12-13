# bcmwifi — Pilote Wi-Fi BCM4354 (SDIO sur `dw_mmc1`, SM-T700)

## Jalon actuel : J1 (alimentation + énumération SDIO + lecture ChipID `0x4354`)

Le pilote se lie au nœud ACPI `WLAN` (`ACPI\EXYN5009`, `0x12210000`, `GSI 108`).
Aucun binaire firmware ou NVRAM Broadcom/Samsung n'est inclus dans ce dossier.

## Compilation (sur Mac / Linux avec clang + lld-link + WDK 10.0.19041)

```sh
cd drivers
./build-driver.sh bcmwifi bcmwifi/bcmwifi.c bcmwifi/dwmmc_sdio.c
```

## Point de sécurité PMIC avant le premier test

`bcmwifi.c` lit `S2MPS11_REG_ID (0x00)`, `S2MPS11_REG_RTC_CTRL (0x0C)` et `S2MPS11_REG_LDO2_CTRL (0x3E)` via HSI2C3 (`0x12CD0000`, adresse `0x66`). Si `BCMWIFI_ENABLE_PMIC_32K=1`, il met à 1 le bit `2` (`0x04`, `32KhzBT`) de `0x0C`. Pour un premier essai en lecture seule sans écriture PMIC, passer `BCMWIFI_ENABLE_PMIC_32K` à `0` dans `bcmwifi.c`.

## Journaux USB attendus (`usblog` / `usbdbg.py oslog`)

Succès J1 :
```
bcmwifi: DriverEntry (J1 probe)
bcmwifi: PrepareHardware OK (dw_mmc1=0x12210000 len=0x1000 res=2)
bcmwifi: PMIC ID=0x.. RTC_CTRL=0x..->0x.. LDO2=0x..
bcmwifi: GPY7(7) reset OK, sclk_mmc1=166500000 Hz
bcmwifi: CMD5 OCR=0x........ funcs=2
bcmwifi: CMD3 RCA=0x.... CMD7 OK
bcmwifi: CCCR rev=0x.. sd=0x.. caps=0x.. CIS VID=0x02d0 PID=0x4354 (st=0x00000000)
bcmwifi: F1 enabled, ALP ready (CSR=0x..)
bcmwifi: J1 PASS ChipID=0x4354 rev=.. cc=0x........ (CMD53=0x........)
```

Les mêmes résultats sont aussi enregistrés sous :
`HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\EXYN5009\0\Device Parameters`
(`Step`, `LastStatus`, `PmicId`, `RtcCtrlPre`, `RtcCtrlPost`, `Ldo2Ctrl`, `Rca`, `CisVid`, `CisPid`, `ChipIdReg`, `ChipId`, `Cmd53ChipIdReg`).
