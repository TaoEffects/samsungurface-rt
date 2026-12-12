# 50 — Dossier pour ChatGPT : magasin BCD système inaccessible (0xC0000098)

> Rédigé par Claude le 12/12/2026. À coller tel quel. On demande une contre-expertise **et des idées de correction**, pas seulement de diagnostic.

## Contexte

- Windows RT 8.1 (ARM32, build 9600) sur une Samsung SM-T700 (Exynos 5420). Firmware : UEFI EDK2 maison sur la partition RECOVERY. Android reste sur l'eMMC, et on n'y touche pas.
- Le disque de Windows est une **microSD**.
  - **Côté UEFI** : le firmware expose deux disques, l'eMMC (disque 0) et la microSD (disque 1, BlockIo `RemovableMedia=TRUE`).
  - **Côté Windows** : pilote Storport maison `exynossd`. Il renvoie à l'inquiry `RemovableMedia=0`, donc un disque **fixe**, sans quoi Windows ne voit que la 1re partition. L'eMMC est invisible pour Windows.
- `FirmwareBootDevice = multi(0)disk(0)rdisk(1)partition(1)`.
- Démarrage : notre UEFI → app DiagSeq → `\EFI\Microsoft\Boot\bootarm.efi` (bootmgr) → BCD → winload.
- Le noyau démarre. **Windows RT complet** s'installe sur la carte (image appliquée par wimlib, pilotes ajoutés par DISM) et va jusqu'à la phase *specialize*.
- **Variables UEFI** : `VariableRuntimeDxe` en mode émulé (`PcdEmuVariableNvModeEnable=TRUE`), donc en RAM et perdues à chaque démarrage. bootmgr est lancé par notre app DiagSeq via `LoadImage`/`StartImage`, **et non via une option `Boot####`**. Il n'existe donc probablement **aucune** entrée « Windows Boot Manager » `Boot####`, et `BootCurrent` désigne l'app DiagSeq (dans le FV), pas l'ESP.

## Le blocage

- **Windows RT, phase *specialize*** : `Sysprep_Specialize_Bcd: There was an error opening the system store. Status=[0xC0000098]`. Si on retire cette étape, l'OOBE échoue ensuite sur « could not update the computer's boot configuration ».
- **Reproduit maintenant dans WinRE 8.1** (démarré en ramdisk depuis la carte) :

| Test | Carte MBR (FAT32 Android) | Carte GPT (ESP FAT32 mkfs.fat, MSR, NTFS) |
|---|---|---|
| ESP reconnue comme partition système (`mountvol`) | non | **oui** (« EFI System Partition is mounted at S:\ ») |
| `bcdedit /enum` implicite (magasin système) | « requested system device cannot be found » | **« volume for a file has been externally altered » = STATUS_FILE_INVALID 0xC0000098** |
| `bcdedit /sysstore S:` | « parameter is incorrect » | réussit, mais l'enum implicite échoue encore |
| `bcdedit /store S:\EFI\Microsoft\Boot\BCD /enum` | **OK** | **OK** |
| `HKLM\BCD00000000` | absent | absent |

Le code est **identique** à celui de *specialize*. On reproduit donc le blocage en une minute.

## Ce qui est écarté, par des tests

| Piste | Test qui l'écarte |
|---|---|
| BCD fabriqué sous Linux | même échec avec un BCD généré par `bcdboot` natif |
| FAT16 | même échec en FAT32 |
| Partition de type 0xEF en MBR | pire |
| Module de licence (WSLicense) | test dédié |
| FAT corrompu | `chkdsk S:` sous Windows : « found no problems » ; `fsck.fat` Linux propre |
| `diskpart` (lettre S:) | l'échec est identique **avant** l'attribution de lettre |
| Délai d'initialisation | échec identique 10 s plus tard |
| Fichier BCD illisible | `/store` explicite l'ouvre |

Aucune réénumération ni retrait du disque n'apparaît dans les journaux du pilote.

## Notre lecture actuelle (hypothèses)

1. **Mode de chargement de la ruche.** `/store` charge le BCD comme ruche privée (app hive), alors que le magasin système est une ruche machine `HKLM\BCD00000000`, chargée par un autre chemin noyau, avec d'autres exigences sur le volume, les journaux `BCD.LOG*` et le cache. Test prévu : `reg load HKLM\T S:\...\BCD`.
2. **Partition système résolue sur un autre objet périphérique** que le volume FAT monté : via l'ArcName `rdisk(1)` ou via le device path UEFI du `Boot####`/`BootCurrent`. D'où le « volume externally altered ».
3. **Incohérence amovible/fixe** : l'UEFI annonce la carte comme amovible, Windows la voit fixe.
4. **Variables UEFI** absentes ou incohérentes (`BootCurrent`, `Boot####`, `BootOrder`) : Windows ne retrouve pas son « système store » de façon fiable.

## Ce qu'on te demande

1. Le chemin exact de `BcdOpenSystemStore` sous Windows 8.1 : comment la partition système et le chemin du BCD sont déterminés, et où un STATUS_FILE_INVALID peut naître.
2. Les tentatives de **correction** à essayer d'un seul coup dans WinRE, sans réinstaller : `bcdboot X:\Windows /s S: /f UEFI`, `bcdedit /import` dans le magasin système, reformater l'ESP depuis Windows, variables UEFI, autres.
3. Ce que notre firmware doit fournir pour que Windows ouvre son magasin système : variables UEFI (`BootCurrent`, `Boot####`, `BootOrder`), device path de l'ESP, `RemovableMedia`, table ACPI ou autre.
4. Tes propres hypothèses, classées de la plus probable à la moins probable.
