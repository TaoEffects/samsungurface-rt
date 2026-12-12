#!/usr/bin/env python3
"""Decode un dump DJ_b*.BIN (snapshot 0x9E000000, 512 KiB, exporte par DiagSeq)
et en extrait le ring OS log de Windows (halextmct OsLog).

Layout OsLog (halextmct.c / ExynosOsLog.h) :
  offset 0  : magic 0x474C534F ('OSLG' little-endian = 4F 53 4C 47)
  offset 4  : head (index d'ecriture courant, octets ecrits au total)
  offset 8  : reserve
  offset 16 : donnees circulaires (taille = ring_size - 16)

Le firmware ecrase ensuite la region pour son propre journal, mais le
snapshot est capture AVANT (DiagTraceDxe copie brute puis SetMem), donc le
dump contient l'etat laisse par Windows.

Usage: python3 dj_oslog_decode.py <dump.BIN> [--raw]"""
import struct, sys

OS_LOG_MAGIC = 0x474C534F

def main():
    d = open(sys.argv[1], 'rb').read()
    print(f"taille dump: {len(d)} octets ({len(d)//1024} KiB)")
    hits = []
    off = 0
    while True:
        i = d.find(struct.pack('<I', OS_LOG_MAGIC), off)
        if i < 0: break
        hits.append(i); off = i + 1
    if not hits:
        print("aucun magic OSLG (0x474C534F) trouve")
        # afficher quand meme le debut du dump pour inspection
        print("debut du dump (64 o):", d[:64].hex())
        return 1
    for h in hits:
        head = struct.unpack_from('<I', d, h + 4)[0]
        size = len(d) - h
        print(f"magic OSLG a l'offset 0x{h:x}: head={head} (0x{head:x}), region restante={size} o")
        if size <= 16: continue
        data = d[h + 16:]
        # head = nombre total d'octets ecrits (peut avoir boucle)
        idx = head % len(data)
        # le contenu ecrit: min(head, len(data)) octets a partir de l'etat actuel
        n = min(head, len(data))
        if head <= len(data):
            # pas encore boucle: contenu = data[0:head]
            text = data[:head]
        else:
            # boucle: contenu = data[idx:] + data[:idx] (ordre chronologique)
            text = data[idx:] + data[:idx]
        print("--- OS log (brut ascii, \\0 = non-ecrit) ---")
        print(text.decode('ascii', 'replace').replace('\x00', '.'))
        print("--- fin OS log ---")
    return 0

if __name__ == '__main__':
    sys.exit(main())
