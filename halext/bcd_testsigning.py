#!/usr/bin/env python3
r"""Référentiel des éléments BCD testsigning/nointegritychecks + dry-run.

Usage: python3 bcd_testsigning.py <BCD> <GUID|ALL> [--nointegritychecks] [--remove] [--check]

Élément 16000048 = testsigning (bool), 16000049 = nointegritychecks (bool).

DIALECTE vérifié sur le BCD live du kit (carte, sha 3addf1e3…) :
  la valeur "Element" (REG_BINARY, 1 octet 01/00) vit DIRECTEMENT sous
  Objects\{guid}\Elements\<id>  —  il n'y a PAS de sous-clé "Element".
  (L'ancienne version de ce script écrivait Objects\{guid}\Elements\<id>\Element
   comme sous-clé : structure ILLISIBLE par bootmgr — bug corrigé 10 déc.)

ÉCRITURE : la version de regipy installée sur ce poste est en LECTURE SEULE
(pas de add_key/set_value — le script original levait AttributeError). Pour
une édition réelle, utiliser hivexsh -w (méthode validée, session 9k) :
    hivexsh -w <BCD>   puis :
      cd Objects\{guid}\Elements
      add 16000049
      cd 16000049
      setval 1
      Element
      hex:3:01
      commit
      quit
  (pour un élément EXISTANT : sauter le add, le setval remplace les valeurs
   de la clé courante — ne setval QUE la clé de l'élément cible.)
Ce script reste donc le référenceur des chemins + vérificateur d'état.

--check : lit et affiche l'état actuel des deux éléments (par défaut).
"""
import sys
from regipy.registry import RegistryHive

TESTSIGNING = "16000048"
NOINTEGRITY = "16000049"


def read_bool_element(hive, guid, elid):
    """Retourne (present, valeur_hex) de Objects\\{guid}\\Elements\\{elid}."""
    node = hive.get_key("Objects")
    for part in [guid, "Elements"]:
        node = next((s for s in node.iter_subkeys() if s.name.lower() == part.lower()), None)
        if node is None:
            return (False, None)
    ek = next((s for s in node.iter_subkeys() if s.name.lower() == elid.lower()), None)
    if ek is None:
        return (False, None)
    for v in ek.iter_values():
        if v.name == "Element":
            return (True, v.value.hex() if isinstance(v.value, bytes) else str(v.value))
    return (True, None)  # clé d'élément présente mais sans valeur Element


def main():
    do_check = "--check" in sys.argv or len(sys.argv) <= 3
    hive = RegistryHive(sys.argv[1])
    guid = sys.argv[2] if len(sys.argv) > 2 else "ALL"
    on = "--remove" not in sys.argv
    with_nointeg = "--nointegritychecks" in sys.argv

    if guid == "ALL":
        root = hive.get_key("Objects")
        guids = [k.name for k in root.iter_subkeys()]
    else:
        guids = [guid]

    for g in guids:
        # état actuel
        st_ts = read_bool_element(hive, g, TESTSIGNING)
        st_ni = read_bool_element(hive, g, NOINTEGRITY)
        print(f"[{g}]")
        print(f"   {TESTSIGNING} testsigning       : "
              f"{'ABSENT' if not st_ts[0] else 'Element=' + (st_ts[1] or '(sans valeur)')}")
        print(f"   {NOINTEGRITY} nointegritychecks : "
              f"{'ABSENT' if not st_ni[0] else 'Element=' + (st_ni[1] or '(sans valeur)')}")
        if not do_check:
            for elid in ([TESTSIGNING] + ([NOINTEGRITY] if with_nointeg else [])):
                valpath = rf"Objects\{g}\Elements\{elid}"
                action = "SET Element=hex(3):01" if on else "CLR (supprimer l'élément)"
                print(f"   (dry-run) {action} sur {valpath}")
    if not do_check:
        print("\nNB : dry-run uniquement — édition réelle via hivexsh -w (voir en-tête du script).")


if __name__ == "__main__":
    main()
