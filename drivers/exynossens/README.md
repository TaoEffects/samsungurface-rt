# `exynossens` — Pilote capteur HID (Accéléromètre 3 axes Bosch BMI055 / BMA255) pour SM-T700

Expose l'accéléromètre `BMA255` (`I2C3` `0x12C90000`, esclave `0x18`) sous forme de collection HID Sensor conforme **HUTRR39b** (`Usage Page 0x20`, `Usage 0x01` → `0x73` Accelerometer 3D) via `mshidkmdf.sys` pour activer la **rotation automatique** native de Windows RT 8.1 (`SensorsHid.dll`).

## Compilation ARM32

```sh
cd <depot>/drivers
sh build-driver.sh exynossens exynossens/exynossens.c
```

## Calibration des axes sans recompilation

Par défaut (`AxisMode = 0`), la conversion applique la formule déduite de `BMA255_BOTTOM_UPPER_RIGHT` (`P4`) vers le repère Windows (`FaceUp Z = -1 G`, portrait droit `Y = -1 G`) : `winX = +rawX`, `winY = -rawY`, `winZ = +rawZ`.

En cas d'inversion observée à l'écran, changer le DWORD `AxisMode` (`0..9`) et redémarrer :

```cmd
reg add HKLM\SYSTEM\CurrentControlSet\Services\exynossens\Parameters /v AxisMode /t REG_DWORD /d 1 /f
```

## Traces attendues (`OsLog`)

```text
exynossens: probe I2C3 bma255(0x18)=1:0xfa bmg160(0x68)=1:0x0f ak09911(0x0c)=1:4805 cm3323(0x10)=1:0x..
exynossens: accel raw=(...,...,...) win_mG=(...,...,...) sent=...
exynossens: D0Entry pret (AxisMode=0 interval=100 ms)
```
