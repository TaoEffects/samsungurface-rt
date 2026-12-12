#!/usr/bin/env python3
"""Dump d'un BCD (hive Windows) : objets, elements, valeurs.

Usage: python3 bcd_dump.py <BCD>
Sortie : par objet {GUID} : type de description + elements (id, type, valeur
lisible). Repere le loader Windows (winload) et son GUID pour les editions."""
import sys
from regipy.registry import RegistryHive

# Elements BCD connus (non exhaustif)
ELEMENTS = {
    0x12000002: "Description (string)",
    0x21000001: "Device/ObjectType?",
    0x22000002: "Loader path (winload)",
    0x23000003: "OSDevice",
    0x22000007: "kernel path",
    0x11000001: "appIntegrity?",
    0x16000048: "testsigning",
    0x16000049: "nointegritychecks",
    0x16000047: "bootdebug",
    0x2600004A: "verbose",
    0x14000006: "recoveryenabled?",
    0x24000010: "nx",
    0x250000C3: "isolatedcontext",
    0x31000000: "type de boot?",
    0x32000004: "ramdisk options?",
    0x22000068: "hal path",
    0x22000069: "load options",
}

def fmt_val(data):
    if isinstance(data, bytes):
        # UTF-16LE lisible ?
        try:
            s = data.decode("utf-16-le").rstrip("\x00")
            if s.isprintable() and len(s) > 0:
                return f'"{s}"'
        except Exception:
            pass
        return data.hex()
    return str(data)

def main():
    hive = RegistryHive(sys.argv[1])
    root = hive.get_key(r"Objects")
    for obj in root.iter_subkeys():
        name = obj.name
        try:
            els = hive.get_key(rf"Objects\{name}\Elements")
        except Exception:
            print(f"[{name}] (pas d'elements)")
            continue
        print(f"[{name}]")
        for el in els.iter_subkeys():
            elid = el.name
            iid = int(elid, 16)
            desc = ELEMENTS.get(iid, "")
            # valeur Element
            try:
                elkey = hive.get_key(rf"Objects\{name}\Elements\{elid}\Element")
                data = hive.get_key(rf"Objects\{name}\Elements\{elid}\Element").get_values()
                vals = {k: fmt_val(v) for k, v in data}
            except Exception:
                vals = {}
            # valeur String
            try:
                skey = hive.get_key(rf"Objects\{name}\Elements\{elid}\String")
                svals = {k: fmt_val(v) for k, v in skey.get_values()}
                vals.update(svals)
            except Exception:
                pass
            v = "; ".join(f"{k}={val}" for k, val in vals.items()) or "(vide)"
            print(f"   {elid} {desc:32s} {v}")

if __name__ == "__main__":
    main()
