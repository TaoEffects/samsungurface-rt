# samsungurface-rt — Windows RT 8.1 sur Samsung Galaxy Tab S 8.4 (SM-T700, Exynos 5420)

**État au 13/12/2026 (soir) : Windows RT 8.1 (ARM32, build 9600) tourne sur les 4 cœurs A15 à 1,2 GHz, avec le tactile, Metro et un début de Wi-Fi** depuis une microSD, sur une Galaxy Tab S 8.4 Wi-Fi (SM-T700, « klimtwifi », Exynos 5420), grâce à un UEFI EDK2 maison.

C'est un projet de bricolage, pas un produit. Rien ici ne vient de Microsoft ni de Samsung : il faut vos propres médias Windows RT 8.1 (par exemple l'image de récupération d'une Surface RT).

## Ce qui marche / ce qui ne marche pas

| Fonction | État |
|---|---|
| UEFI EDK2 sur la partition RECOVERY (Android et bootloader intacts), démarrage direct sur Windows | ✅ |
| bootmgr, winload et noyau NT, avec un timer fourni par une extension HAL (`halextvirt`) | ✅ |
| WinRE 8.1 (ramdisk) | ✅ |
| Installation complète sur microSD GPT : specialize, OOBE, bureau, **Metro**, Office RT | ✅ |
| microSD (Storport `exynossd`), GPIO, I2C, log USB vers un PC (`exynosdwc3`) | ✅ |
| **Tactile** 10 points (Synaptics S5707, `rmi4hid`) | ✅ |
| **Bouton Home** = touche Windows (`exynosbtn`) | ✅ |
| Processeur **1,2 GHz** (au lieu de 800 MHz) | ✅ |
| Arrêt complet | ✅ |
| Redémarrage | ✅ (Download Mode et retour Android/UEFI pilotables à distance par le canal USB) |
| **4 cœurs A15** | ✅ firmware v6I + `halextvirt` rev4 (timer par cœur `0x231`) |
| **Luminosité** + Vol± / Power (écran on/off, appui long = arrêt) | ✅ v6K + `exynosbtn` (commandes DSIM vers le panneau S6E3HA1) |
| **Horloge** : heure lue dans la RTC du PMIC S2MPS11, conservée éteinte | ✅ firmware v6P (`S2mps11RealTimeClockLib`) |
| **Wi-Fi + Internet** (BCM4354, `bcmwifi`, supplicant WPA2 dans le pilote) | ✅ mode « Ethernet » ; 🚧 Wi-Fi natif Windows (liste des réseaux OK, connexion refusée par Windows) |
| **Batterie** (MAX17050, `exybatt`) | ✅ pourcentage, tension, courant, température |
| **Capteurs** + **rotation automatique** (BMA255/BMG160/CM3323, `exynossens`, HID Sensor) | ✅ (rotation encore capricieuse) |
| **eMMC interne** 15 Go (`exynosemmc`) | ✅ lecture seule (Android intact) |
| **Bluetooth** (BCM4354 UART, `exynosbt`) | 🚧 HCI + patchram + 3 Mbit/s OK ; transport vers la pile Windows en cours (bloque le démarrage, désactivé) |
| **Son** (codec WM5102, `wm5102test`) | 🚧 codec identifié et alimenté, horloges/FLL OK ; premier son pas encore joué |
| GPU (Mali-T628), OTG, magnétomètre, caméra | ❌ |

## Chaîne de démarrage

S-Boot → **notre UEFI** (partition RECOVERY ; DiagSeq seulement si Vol+ est maintenu) → `\EFI\Microsoft\Boot\bootarm.efi` sur la microSD (ESP GPT) → BCD → winload → noyau NT + `halextvirt.dll`.

## Les pièges qui nous ont coûté des jours

1. **testsigning = élément BCD `0x16000049`**, et non `0x16000048`, qui est `nointegritychecks`, ignoré par Windows 8. Sans le bon identifiant, aucune DLL ni pilote test-signé ne se charge.
2. **`Description\System` (DWORD 1) dans la ruche BCD de l'ESP.** `bcd.dll` ne prend une ruche comme magasin BCD *système* que si cette valeur existe. Sinon il renvoie `STATUS_FILE_INVALID` (0xC0000098, « The volume for a file has been externally altered… »), ce qui fait échouer `Sysprep_Specialize_Bcd` et l'OOBE, alors que `bcdedit /store` explicite fonctionne. Les BCD fabriqués hors ligne (hivex, ou `bcdboot` sans magasin système) ne l'ont pas. Trouvé par rétro-ingénierie de `bcd.dll` (Codex), validé dans WinRE.
3. **CNTFRQ = 0 et pas de GTDT** : Windows n'a pas de timer. L'extension HAL `halextvirt` (basée sur J0SH1X/ExynosNtHalExts) enregistre le timer virtuel ARM (PPI 27) avec les capacités `0x230`. Avec le drapeau « par processeur » `0x10000`, on obtient un bugcheck 0x5C/0x8000 (doc 48).
4. **Disque amovible** : la microSD doit être déclarée fixe (`RemovableMedia = 0` dans l'INQUIRY), sinon Windows 8.1 ne voit que la première partition (bugcheck 0x7B).
5. **Une sonde de diagnostic du firmware gelait le hook ExitBootServices** (logo Windows figé, sans les points) : retirée en v5F.
6. **Arrêt des pilotes** : si un pilote plante ou bloque à l'arrêt, Windows n'écrit jamais la fin de l'installation dans le registre, et l'OOBE se rejoue à chaque démarrage. Contournement : `Setup\CmdLine` remplacé par un script qui remet `SetupType=0`.
7. **Puis remettre aussi `OOBEInProgress=0`** : sinon chaque session s'ouvre avec un profil temporaire, et Metro, le clavier tactile et certains panneaux échouent avec `CO_E_RUNAS_LOGONFAILURE` (doc 54).

## Contenu

| Dossier | Contenu |
|---|---|
| `firmware/` | Paquet EDK2 `Exynos5420Pkg` (fork de jmorrisson/edk2-chagalllte, BSD-2-Clause-Patent) avec nos modifications : DiagSeq, DiagTraceDxe, timer, ACPI, GOP… État **v6P** : v6I (4 cœurs, 1,2 GHz) + DsimProbe/luminosité (v6J–v6K) + journal du démarrage précédent (v6L) + DiagSeq toujours actif sans garde (v6M–v6N) + RTC S2MPS11 (v6O–v6P). |
| `drivers/` | Pilotes KMDF/Storport ARM32 pour Windows RT 8.1, dérivés de J0SH1X/exynos5_woa_drivers (domaine public), compilés avec clang + lld-link contre le WDK 10.0.19041. Les sources incluent déjà les correctifs de `patches/` (01, 02, 04, 05) ; `exynosbtn` (boutons, luminosité), `bcmwifi`, `exybatt`, `exynossens`, `exynosemmc`, `exynosbt`, `wm5102test` sont nouveaux. Les micrologiciels Broadcom/Samsung (Wi-Fi, Bluetooth) ne sont pas fournis : ils viennent de linux-firmware ou de l'Android de la tablette. |
| `halext/` | Extension HAL `halextvirt` (timer virtuel ARM) et scripts Python d'analyse (BCD, ruches, journaux). En-têtes Microsoft non inclus : voir `halext/halextvirt/HEADERS.md`. |
| `tools/` | `bcdprobe` (diagnostic du magasin BCD système, des variables UEFI et de l'identité des volumes), `devstat`, `sdread`, `cpuspeed` (ne se lance pas encore), préparation d'une microSD GPT, patch firmware v6, `agent` (exécution de commandes à distance par le canal USB) et `bench` (banc de test : captures d'écran, commandes, envoi de fichiers, état). |
| `winre-kit/` | Scripts des kits de diagnostic WinRE (v6 à v16) injectés dans `boot.wim` avec wimlib (`update-*.txt`). Le `boot.wim` lui-même n'est pas fourni. |
| `docs/equipe/` | Travail à trois IA (Claude, Gemini, Codex) : règles de preuve et de sécurité, tableau des chantiers, journal, revues croisées, livrables de chacun. |
| `docs/` | Notes de travail en français : handoff complet (doc 49), état au 12/12 (doc 51), dossier BCD (doc 50), journal de coordination Claude/Codex et tactile/boutons/OTG (docs 52), firmware v6 (doc 53), **état au 13/12 (doc 54)**. |

## Remerciements

- **J0SH1X** : Exynos5Pkg, exynos5_woa_drivers, ExynosNtHalExts, bcdtools (Windows 8.1 sur Exynos 5420, SM-P900).
- **jmorrisson** : edk2-chagalllte, l'UEFI EDK2 pour la famille Galaxy Tab S.
- Le projet a été possible grâce aux IA (GLM, Claude, GPT 6.3)

## Avertissement

Vous flashez la partition RECOVERY de votre tablette à vos risques. Gardez toujours une image de récupération (heimdall, image stock). Rien n'est garanti.
