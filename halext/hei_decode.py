#!/usr/bin/env python3
"""Decodeur des slots HEI (LOAD_TEST3 / INITTRACE) dans un dump du bloc
persistant 0x9E000000 (dump DJ_*.BIN exporte par DiagSeq STEP 13B).

Fenetre trace halextmct INITTRACE : offset 0x7F000, 16 slots de 0x40 :
  "HEIn <tag> <8hex> <8hex> <8hex>\0"
Slots ecrits par halextapi.c (INIT_TRACE) :
  0 TRACE-INIT (present = DLL chargee + entree appelee + map Io reussie)
  1 INIT       (Interface passe par le HAL, Imports, Exports)
  2 IFOK/NOIF  (verdict du check Interface==OsExtensionHalExtension(0))
  3 ARG        (AddResourceGroup atteint : VendorId, DeviceId|Rev, Handle)
"""
import sys

HEI_OFF = 0x7F000
SLOT_LEN = 0x40
N_SLOTS = 16

def main(path):
    data = open(path, 'rb').read()
    win = data[HEI_OFF:HEI_OFF + SLOT_LEN * N_SLOTS]
    if len(win) < SLOT_LEN * N_SLOTS:
        print(f"dump trop court ({len(data)} o, besoin >= {HEI_OFF + SLOT_LEN*N_SLOTS})")
        return 1
    found = False
    for n in range(N_SLOTS):
        slot = win[n*SLOT_LEN:(n+1)*SLOT_LEN]
        if slot[:3] != b'HEI' or not (ord('0') <= slot[3] <= ord('9')):
            continue
        s = slot.split(b'\0')[0].decode('ascii', errors='replace')
        print(f"slot {n} @0x{HEI_OFF + n*SLOT_LEN:05X}: {s}")
        found = True
    if not found:
        print("AUCUN slot HEI — la DLL n'a pas ete chargee (ou trace echoue).")
        return 2
    # interpretation
    print()
    print("Lecture :")
    tags = {}
    for n in range(N_SLOTS):
        slot = win[n*SLOT_LEN:(n+1)*SLOT_LEN]
        if slot[:3] == b'HEI':
            tags[slot[3:4].decode()] = slot[5:].split(b'\0')[0].decode('ascii', errors='replace').split(' ')[0]
    if '0' in tags:
        print("  * entree HalExtensionInit ATTEINTE (DLL chargee et appelee).")
        if tags.get('2') == 'NOIF':
            print("  * Interface != 0 : le HAL passe une autre valeur -> rejet NOINTERFACE.")
            print("    => corriger le check d'enum dans halextapi.c avec la valeur du slot 1/2.")
        elif tags.get('2') == 'IFOK':
            if '3' in tags:
                print("  * AddResourceGroup ATTEINT : bugcheck 0x4D435421 attendu (freeze).")
            else:
                print("  * init OK mais AddResourceGroup jamais appele -> dispatch CSRT hal.dll.")
    else:
        print("  * aucun slot : DLL jamais chargee (cote winload : registre/base/load).")
    return 0

if __name__ == '__main__':
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else 'dump.bin'))
