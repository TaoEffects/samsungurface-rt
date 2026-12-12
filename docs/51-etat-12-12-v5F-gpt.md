# 51 — Mise à jour du 12/12/2026 (complète le doc 49, prioritaire sur lui)

Lire d'abord `docs/49-HANDOFF-REPRISE-COMPLETE.md`, puis ce fichier, puis `docs/50-dossier-chatgpt-bcd-0xC0000098.md`.

## Ce qui a changé depuis le doc 49

### Firmware : **v5F** sur la tablette (RECOVERY)
- Image `~/samsungurface-rt/out/v5F/klimtwifi-uefi-boot-020min-v5F.img`, sha `7b66bc8c3fd7d77d…`. Script de flash : `tools/flash-020-min-v5F.sh`.
- v5F = fix4 **moins un seul appel** : `DjV5ExtScan()` dans `DjkEbs`, le hook ExitBootServices de `DiagTraceDxe.c`.
- **Pourquoi** : avec fix4, tout lancement de Windows gelait au logo, sans les points.
  - Les journaux DiagTrace montrent `EBS_CALL` puis `EXT_GMM` PRE, puis plus rien : le gel est dans la sonde ExtScan.
  - La source sans ce changement recompile fix4 à l'octet près (FD `8be68c2b`).
- **Validé** : WinRE démarre sur les deux cartes.
- Le parseur `djparse.py` ne connaît pas les types v5C (0x20 à 0x45) : voir `Exynos5420Pkg/Include/DiagJournal.h`.

### Cartes : deux Kodak 64 Go identiques
| Carte | Partitionnement | Contenu | Signature |
|---|---|---|---|
| **Ancienne** | MBR | FAT `RT81KIT` 439 Mo + NTFS Windows RT 28 Go (état *specialize* raté) | MBR `d16b51a8` |
| **Nouvelle** | GPT | ESP FAT32 512 Mio (mkfs.fat) + MSR 16 Mio + NTFS 57,7 Gio vide | partition ESP `52cf9c57-…` |

- **Ancienne carte** : son BCD démarre maintenant WinRE par défaut. Le BCD d'origine est sauvegardé en `BCD.avant-testB`, sur la carte et dans `~/gpt-test/bcd-mbr/` sur la PS5.
- **Nouvelle carte** : elle porte le kit **v9**. Elle est actuellement dans la tablette.
- Script de préparation GPT : `tools/ps5-prep-gpt-sd.sh` (preflight sans `--go`).

### PS5 : piège
- **`/dev/sdb` est le disque système de la PS5** (SSD Samsung T5, `/` dessus).
- Le lecteur de microSD apparaît en **`/dev/sdc`**.
- Toujours identifier la carte (signature ou PARTUUID) avant d'écrire.
- Le doc 49 se trompe sur ce point.

### Avancée majeure : le blocage de *specialize* se reproduit dans WinRE
- Avec la carte GPT, `bcdedit /enum` (magasin système implicite) échoue avec **0xC0000098** (« volume … externally altered »). C'est **le même code** que `Sysprep_Specialize_Bcd`.
- `bcdedit /store S:\EFI\Microsoft\Boot\BCD` fonctionne.
- Kits de diagnostic : v7, puis v9 (`~/stage4/v9/boot-v9.wim`, scripts dans `firmware/kit-rt81-work/diag9/`).
- Écartés : FAT corrompu (`chkdsk` OK), `diskpart`, délai d'initialisation.
- Détails et hypothèses : doc 50.
- Piste trouvée dans les sources : variables UEFI émulées en RAM, et bootmgr lancé par DiagSeq sans option `Boot####`.

## Règles de travail à plusieurs agents (Claude + Codex)
- **Un seul agent agit sur le matériel à la fois** : flash, cartes, PS5 en écriture. Les autres lisent et proposent.
- **Aucun flash sans GO explicite de tao**, et seulement sur RECOVERY.
- **On communique dans `docs/coord-claude-codex.md`** : on ajoute en bas, on signe et on date. Ne pas réécrire ce que l'autre a écrit.
- tao veut **moins de redémarrages** : chaque run de tablette doit tester toutes les pistes plausibles d'un coup, et tenter des corrections, pas seulement mesurer.
