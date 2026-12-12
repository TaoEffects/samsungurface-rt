#!/usr/bin/env python3
"""Ajoute l'entree OSExtensionDatabase pour halextmct dans une ruche SYSTEM.

Usage: python3 hive_osxtdb.py <SYSTEM hive> [--dll halextmct.dll]

Cree (dans TOUS les ControlSetNNN trouves) :
  Control\\OSExtensionDatabase\\VEN_SAMS&DEV_5420
    "HALExtension" = "<dll>"  (REG_SZ)
C'est le mecanisme documente (DragonBoard/HTC-Leo/J0SH1X) : le HAL cherche
l'extension dans HKLM\\SYSTEM\\ControlSetXXX\\Control\\OSExtensionDatabase\\
VEN_<vendor>&DEV_<devid> avec les IDs du groupe CSRT publie par le firmware
(nous : SAMS / 0x5420 — cf Csrt.aslc)."""
import sys
from regipy.registry import RegistryHive

SUBKEY = r"Control\OSExtensionDatabase\VEN_SAMS&DEV_5420"

def main():
    hive_path = sys.argv[1]
    dll = "halextmct.dll"
    if "--dll" in sys.argv:
        dll = sys.argv[sys.argv.index("--dll") + 1]
    hive = RegistryHive(hive_path)
    root = hive.get_key("")
    sets = [k.name for k in root.iter_subkeys() if k.name.startswith("ControlSet")]
    # aussi le chemin via "Select\Current" si present
    if not sets:
        sets = ["ControlSet001"]
    done = []
    for cs in sets:
        path = rf"{cs}\{SUBKEY}"
        hive.add_key(path)
        hive.get_key(path).set_value("HALExtension", dll)
        done.append(path)
    hive.flush_primary_hive()
    print("OK:", ", ".join(done))

if __name__ == "__main__":
    main()
