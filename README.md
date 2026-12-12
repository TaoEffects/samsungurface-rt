# samsungurface-rt — Windows RT 8.1 sur Samsung Galaxy Tab S 8.4 (SM-T700, Exynos 5420)

**État au 12/12/2026 : Windows RT 8.1 (ARM32, build 9600) démarre jusqu'au bureau** depuis une microSD, sur une Galaxy Tab S 8.4 Wi-Fi (SM-T700, « klimtwifi », Exynos 5420), grâce à un UEFI EDK2 maison.

C'est un projet de bricolage, pas un produit. Rien ici ne vient de Microsoft ni de Samsung : il faut vos propres médias Windows RT 8.1 (par exemple l'image de récupération d'une Surface RT).

## Ce qui marche / ce qui ne marche pas

| Fonction | État |
|---|---|
| UEFI EDK2 sur la partition RECOVERY (Android et bootloader intacts) | ✅ |
| bootmgr, winload et noyau NT, avec un timer fourni par une extension HAL (`halextvirt`) | ✅ |
| WinRE 8.1 (ramdisk) | ✅ |
| Installation complète de Windows RT sur microSD GPT : specialize, OOBE, **bureau** | ✅ |
| microSD (Storport `exynossd`), GPIO, I2C, log USB vers un PC (`exynosdwc3`) | ✅ |
| Arrêt et redémarrage propres | ❌ plantage ou blocage dans le code d'arrêt des pilotes (correctifs dans `drivers/patches/`) |
| Tactile (Synaptics S5707, `rmi4hid`) | 🚧 écrit, pas encore testé |
| Plusieurs cœurs (un seul CPU démarré aujourd'hui), GPU, Wi-Fi, son, batterie | ❌ |

## Chaîne de démarrage

S-Boot → **notre UEFI** (partition RECOVERY) → app **DiagSeq** (journal de diagnostic) → `\EFI\Microsoft\Boot\bootarm.efi` sur la microSD (ESP GPT) → BCD → winload → noyau NT + `halextvirt.dll`.

## Les pièges qui nous ont coûté des jours

1. **testsigning = élément BCD `0x16000049`**, et non `0x16000048`, qui est `nointegritychecks`, ignoré par Windows 8. Sans le bon identifiant, aucune DLL ni pilote test-signé ne se charge.
2. **`Description\System` (DWORD 1) dans la ruche BCD de l'ESP.** `bcd.dll` ne prend une ruche comme magasin BCD *système* que si cette valeur existe. Sinon il renvoie `STATUS_FILE_INVALID` (0xC0000098, « The volume for a file has been externally altered… »), ce qui fait échouer `Sysprep_Specialize_Bcd` et l'OOBE, alors que `bcdedit /store` explicite fonctionne. Les BCD fabriqués hors ligne (hivex, ou `bcdboot` sans magasin système) ne l'ont pas. Trouvé par rétro-ingénierie de `bcd.dll` (Codex), validé dans WinRE.
3. **CNTFRQ = 0 et pas de GTDT** : Windows n'a pas de timer. L'extension HAL `halextvirt` (basée sur J0SH1X/ExynosNtHalExts) enregistre le timer virtuel ARM (PPI 27) avec les capacités `0x230`. Avec le drapeau « par processeur » `0x10000`, on obtient un bugcheck 0x5C/0x8000 (doc 48).
4. **Disque amovible** : la microSD doit être déclarée fixe (`RemovableMedia = 0` dans l'INQUIRY), sinon Windows 8.1 ne voit que la première partition (bugcheck 0x7B).
5. **Une sonde de diagnostic du firmware gelait le hook ExitBootServices** (logo Windows figé, sans les points) : retirée en v5F.
6. **Arrêt des pilotes** : si un pilote plante ou bloque à l'arrêt, Windows n'écrit jamais la fin de l'installation dans le registre, et l'OOBE se rejoue à chaque démarrage. Contournement : `Setup\CmdLine` remplacé par un script qui remet `SetupType=0`.

## Contenu

| Dossier | Contenu |
|---|---|
| `firmware/` | Paquet EDK2 `Exynos5420Pkg` (fork de jmorrisson/edk2-chagalllte, BSD-2-Clause-Patent) avec nos modifications : DiagSeq, DiagTraceDxe, timer, ACPI, GOP… État v5F. |
| `drivers/` | Pilotes KMDF/Storport ARM32 pour Windows RT 8.1, dérivés de J0SH1X/exynos5_woa_drivers (domaine public), compilés avec clang + lld-link contre le WDK 10.0.19041. Correctifs en cours dans `patches/`. |
| `halext/` | Extension HAL `halextvirt` (timer virtuel ARM) et scripts Python d'analyse (BCD, ruches, journaux). En-têtes Microsoft non inclus : voir `halext/halextvirt/HEADERS.md`. |
| `tools/` | `bcdprobe` (diagnostic du magasin BCD système, des variables UEFI et de l'identité des volumes), `devstat`, `sdread`, préparation d'une microSD GPT. |
| `winre-kit/` | Scripts des kits de diagnostic WinRE (v6 à v11) injectés dans `boot.wim` avec wimlib (`update-*.txt`). Le `boot.wim` lui-même n'est pas fourni. |
| `docs/` | Notes de travail en français : handoff complet (doc 49), état au 12/12 (doc 51), dossier BCD (doc 50), journal de coordination Claude/Codex (doc 52). |

## Remerciements

- **J0SH1X** : Exynos5Pkg, exynos5_woa_drivers, ExynosNtHalExts, bcdtools (Windows 8.1 sur Exynos 5420, SM-P900).
- **jmorrisson** : edk2-chagalllte, l'UEFI EDK2 pour la famille Galaxy Tab S.
- Le projet a été mené par tao, avec Claude (Anthropic), Codex et ChatGPT (OpenAI) pour l'analyse, le code et la contre-expertise.

## Avertissement

Vous flashez la partition RECOVERY de votre tablette à vos risques. Gardez toujours une image de récupération (heimdall, image stock). Rien n'est garanti.
