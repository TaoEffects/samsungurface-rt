# exybatt — Pilote batterie MAX17050 (SM-T700, Windows RT 8.1 ARM32)

Miniclasse batterie KMDF 1.13 (`battc.sys`) pour `ACPI\EXYN5008` (`BAT0` dans `Dsdt.asl`), **strictement en lecture seule** sur la jauge MAX17050 (`0x36`, I²C bit-bang GPIO sur `GPB0(3)=SDA` / `GPB0(4)=SCL`).

## Compilation ARM32

```sh
cd drivers
./build-driver.sh exybatt exybatt/exybatt.c -- \
  "$HOME/s2/winsdk/wdk10/Lib/10.0.19041.0/km/arm/battc.lib" \
  "$HOME/s2/winsdk/wdk10/Lib/10.0.19041.0/km/arm/wmilib.lib"
```

Produit `drivers/exybatt/build/exybatt.sys` (+ `exybatt.inf` à copier ensemble pour DISM). Supprimer `drivers/exybatt/build/` avant tout commit si le dépôt ne conserve pas de binaires.

## Garanties matérielles

- **Aucune écriture** dans le MAX17050 (seulement `START -> 0x6C -> Reg -> Sr -> 0x6D -> 2 octets LE -> STOP`).
- **Aucun accès** au chargeur MAX77888, à `GPB3` (`exynosdwc3` / `rmi4hid`) ni à `HSI2C3` (`S2MPS11`).
- **Open-drain pur** sur `GPB0(3)`/`GPB0(4)` : les autres bits de `GPB0_CON/DAT` et `GPB0_PUD` sont préservés intacts.
- Sondage toutes les `10 s`, journalisation `OsLog` toutes les `60 s` (`soc=... vcell=... mV i=... mA t=... C`).
