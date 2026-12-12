# 49 — DOSSIER DE REPRISE COMPLET (handoff) — samsungurface-rt

> But : permettre à un autre agent (Codex, Antigravity, Claude…) de reprendre **sans rien relire d'autre** et de continuer directement.
> Rédigé par Claude le 11/12/2026 ~5h30, en fin de session. Les autres docs (`docs/00…48`) détaillent l'historique, mais **ce fichier suffit**.

---

## 0. TL;DR (état au 11/12/2026)

- **Objectif** : faire tourner **Windows RT 8.1 (ARM32, build 9600)** sur une **Samsung Galaxy Tab S 8.4 Wi-Fi SM-T700** (« klimtwifi », Exynos 5420). Android reste installé sur l'eMMC et **doit rester intact**.
- **Acquis** :
  - UEFI EDK2 maison flashé sur la partition **RECOVERY** ;
  - **WinRE 8.1 démarre** (ramdisk) ;
  - **log USB en direct** vers la PS5 ;
  - **microSD lue et écrite sous Windows**, et **Windows RT complet installé sur la microSD**, dont le noyau démarre, avec chkdsk et « Getting devices ready ».
  - Les pilotes sont injectés par DISM et chargés au boot : stockage microSD, USB (log), GPIO, I2C, sonde tactile.
- **Blocage actuel** : en phase *specialize*, `Sysprep_Specialize_Bcd` (spbcd.dll) échoue avec « There was an error opening the system store. Status=[0xC0000098] » (STATUS_FILE_INVALID, dwRet 0x3EE), d'où la boîte « Windows Setup could not configure Windows to run on this computer's hardware ». Windows **n'arrive pas à ouvrir son magasin BCD système**.
- **Prochaine étape (validée par ChatGPT)** : **2e microSD en GPT** (ESP FAT32 + MSR + NTFS), y démarrer WinRE, et vérifier `bcdedit /enum` en implicite **avant** toute réinstallation. Voir §9.

---

## 1. Matériel, rôles, règles NON négociables

**Matériel**
- Tablette : SM-T700, Exynos 5420 (4×A15 + 4×A7 ; un seul CPU est démarré sous Windows), 3 Go, écran 1600×2560 (portrait natif).
- **Attention** : Android y fait tourner une **ROM de T805 (chagalllte)**, donc `getprop` annonce SM-T805. **C'est faux, c'est bien une T700.**
- Mac de tao : poste de travail (dépôt `<depot>`).
- **PS5 sous Linux (Fedora 44)** : `ssh ps5@<ip-ps5>`. C'est là que se trouvent le build du firmware, heimdall, adb, le lecteur de microSD et la réception du log USB.

**Rôles** : tao est le coordinateur, fait **toutes les manipulations physiques** et **seul donne le GO pour flasher**. ChatGPT fait la contre-expertise. GLM est « à la retraite » (il introduisait des bugs).

**Règles absolues**
1. **Aucun flash sans GO explicite de tao.** On ne flashe **que RECOVERY (p10)**. Jamais BOOT (p9), ni eFuses, EFS, TrustZone ; on ne repartitionne jamais l'eMMC.
2. **Ne pas toucher à l'eMMC ni à Android** : pas de pilote eMMC sous Windows, pas d'écriture.
3. Pas de patch de binaire Microsoft en mémoire.
4. **Un seul changement par essai**, sauf quand tao a très peu d'essais (il le dit).
5. tao a un **quota limité** : économiser les allers-retours. Il ne veut **pas prendre de photos** si on peut l'éviter (d'où le log USB).
6. Toujours distinguer les **faits démontrés** des **hypothèses**.
7. `usbdbg.py flash` est **désactivé** dans notre copie (il flasherait BOOT !). Ne jamais le réactiver.

**Combinaisons de boutons (réelles, confirmées par tao)**
- **Download** : Power + Vol− + Home.
- **Reboot forcé** (depuis Windows, WinRE ou recovery) : Power + Vol−.
- **Recovery** (= notre UEFI, puis DiagSeq, puis Windows) : Power + Vol+ + Home.
- DiagSeq peut s'arrêter au **STEP 17** (garde « launch déjà effectué ») : il faut alors redémarrer après la sauvegarde de l'export, puis relancer recovery. Au **STEP 16**, « LAUNCH BLOQUÉ » veut dire que l'export du journal a échoué (souvent la racine FAT pleine : supprimer les vieux `DJ_*.BIN` après les avoir archivés).
- `adb reboot recovery` depuis la PS5 marche parfois, mais finit souvent sur un écran noir : **laisser tao lancer recovery à la main**.
- Pour **revenir sous Android depuis Windows** sans tao : `sudo python3 ~/usbtools/usbdbg.py reboot normal` (si `exynosdwc3` tourne).

---

## 2. Chaîne de démarrage

S-Boot → **notre UEFI** (RECOVERY p10, image Android-boot qui embarque un FD EDK2) → app **DiagSeq** (journal DiagTrace, STEP 13B = export du journal sur la carte, STEP 16 = lancement) → `\EFI\Boot\bootarm.efi` (bootmgr) sur la **microSD** → BCD → winload → noyau NT.

- **Firmware** : `~/samsungurface-rt/chagall-build/Exynos5420Pkg` sur la PS5 (build `chagallmin.dsc` / `chagallmin.fdf`).
- **Firmware actuel sur la tablette : « fix4 », image sha `448ccdc71c382761…`**. C'est le firmware **de référence, qui marche**. Fichiers : `~/samsungurface-rt/out/v5C/klimtwifi-uefi-boot-020min-v5C.img` ; flash : `sudo bash ~/samsungurface-rt/tools/flash-020-min-v5C.sh --go` (sans `--go`, c'est un preflight).
- **Pour compiler le firmware** (sur la PS5) :
  ```
  cd ~/samsungurface-rt/chagall-build && export WORKSPACE=$PWD PACKAGES_PATH=$PWD:$PWD/edk2 GCC5_ARM_PREFIX=$HOME/tools/arm-gnu/bin/arm-none-eabi-
  cd edk2 && . ./edksetup.sh && cd .. && build -a ARM -t GCC5 -b DEBUG -p Exynos5420Pkg/chagallmin.dsc -n 4
  # FD : Build/chagallmin-ARM/DEBUG_GCC5/FV/CHAGALLMIN_UEFI.fd (2 Mio)
  ```
  **Assemblage de l'image recovery** : reprendre l'image fix4 et remplacer les octets `[6144 : 6144+2097152]` par le nouveau FD. Ne pas toucher l'en-tête Android : son champ id n'a jamais été recalculé, et S-Boot ne le vérifie pas. Voir `out/v5E/` pour un exemple (script python dans l'historique de la session).
- **Le timer** : CNTFRQ vaut 0 et la GTDT est absente. Une **extension HAL `halextvirt.dll` (rev3)** enregistre un compteur et un timer d'interruption sur le PPI 27 (timer virtuel). Rev3 : capacités du timer d'interruption **0x230** (et non 0x10231). Le bit 0x10000 « par processeur » provoquait un bugcheck 0x5C/0x8000 (docs/48).
- **BCD testsigning = élément `0x16000049`** (et non 0x16000048, qui est nointegritychecks, ignoré par Win8). Cette erreur historique a bloqué le projet des semaines.
- **La partition FAT de boot est la partition 1 de la microSD.** Le firmware lit les deux contrôleurs MMC (eMMC = disque 0, microSD = disque 1).

---

## 3. Infrastructure sur la PS5 (chemins clés)

| Quoi | Où |
|---|---|
| Lecteur de microSD | `/dev/sdb` quand la carte est dans la PS5 ; `sdb1` = FAT `RT81KIT`, `sdb2` = NTFS `WindowsRT`. **Toujours vérifier l'identité** (signature MBR `d16b51a8`) |
| Log USB Windows (temps réel) | `usblog.py` tourne en tâche de fond (`nohup sudo python3 ~/usbtools/usblog.py $HOME/logusb`), et crée un fichier `~/logusb/boot-*.log` par connexion ; `~/logusb/latest.log` pointe sur le dernier |
| Debug USB (lecture/écriture mémoire, reboot) | `~/usbtools/usbdbg.py` (ping, peek, dump, oslog, reboot normal) ; anneau de log déplacé en `0x9E090000` (taille 0x70000) |
| Outils BCD Linux | `~/bcdtools/bcdedit` et `bcdlib.py` (J0SH1X, libhivex). Pour écrire un périphérique : `bcdlib.device_partition_mbr(sig, offset)` + `Store.set_raw()`. Écrire sur une copie, puis la recopier avec `sudo cp` (l'écriture directe sur le vfat monté échoue) |
| Archive de récupération Microsoft | `~/samsungurface-rt/windows-rt81/SurfaceRT_BMR_10.8.17.0.zip` (sha b5c60b11…) ; extraits dans `bmr-x/sources/` : `install.wim` (Windows RT 8.1, 9600.16441, CoreARM, ≈ 9,5 Go appliqué) |
| Fichiers de travail | `~/stage4/` : `SYSTEM.fresh-halext` (ruche + clés HAL), `unattend.xml`, `Specialize.xml.orig` / `.sansbcd`, `BCD.*`, `boot-v6.wim` / `v7` / `v8`, pilotes |
| Sauvegardes | `~/sd-backup-20261210/` : `winrt-post-dism.ntfsclone.gz` (**Windows propre + pilotes DISM, avant le 1er boot** ; restauration : `gunzip -c … \| sudo ntfsclone --restore-image --overwrite /dev/sdb2 -`), `fat-post-dism.img.gz`, `mmcblk1p1.img` (FAT d'origine), MBR, journaux `logs-*`, `dj-archive/` |
| wimlib | installé (`wimlib-imagex apply install.wim 1 /dev/sdb2`) |

**Accès à la carte depuis Android** (quand elle est dans la tablette) : `ssh ps5@<ip-ps5> "sudo adb exec-out su -mm -c 'cat /mnt/media_rw/2C09-05B5/<fichier>'"`. Pour écrire : `adb push` vers `/sdcard/`, puis `su -mm -c cp`.

---

## 4. Pilotes Windows (tous test-signés, KMDF 1.13 ou Storport, RT 8.1)

Sources dans `tools/exynos5_woa_drivers/` (copie de **J0SH1X/exynos5_woa_drivers**, domaine public) et compilés sur le Mac.
- **WDK** : 10.0.19041 reconstitué depuis les MSI Microsoft dans `~/s2/winsdk/wdk10` (+ `caseshim`).
- **Build** : `./build-driver.sh <nom> <sources> -- <libs>`.
- **Signature** : `osslsigncode` + `~/s2/winsdk/testsign/testsign.{crt,key}` (CN=Samsungurface Test Signing, empreinte EF33893A…).
- **Catalogue** : `tools/mkcat.py`.

Paquets prêts (sys + inf + cat) dans `firmware/kit-rt81-work/drivers/` et `drivers-boot/`.

| Pilote | Nœud ACPI | État | Notes |
|---|---|---|---|
| `exynosdwc3` | EXYN5001 | ✅ démarré | **Log USB** + `\\.\UsbLog` (tout ce que l'utilisateur y écrit part sur l'USB). **Rejoue l'init carte de UsbFnDxe** (MUIC MAX77803 → AP_USB par bit-bang GPB3(6/7), horloges FSYS, PHY USB3 DRD 0x12100000), absente du firmware chagallmin |
| `exynosgpio` | EXYN5003 | ✅ | tel quel (J0SH1X) |
| `exynosi2c` | EXYN5002 | ✅ | tel quel |
| `exynossd` | EXYN5017 | ✅ microSD 4 bits 50 MHz, lecture et écriture OK | **Modifié : `Inquiry.RemovableMedia = 0`** (disque fixe), sinon Win8.1 ne voit que la 1re partition (cause d'un 0x7B). Version boot-critical (`drivers-boot/`) : StartType 0, BootCritical, CDD |
| `rmi4probe` | EXYN5020 | ✅ étape 7 | Sonde tactile Synaptics **s5707** (I2C0 0x20, ATTN GPX1(6)). **Rejoue l'init de l'ancien TouchDxe** : rails S2MPS11 LDO24/LDO32 via HSI2C3, broches GPB3_0/1 en fonction 2, reset GPG1(1). Lit PDT, F01 et F12, compte les interruptions |
| `rmi4hid` | EXYN5020 | ⏳ écrit, compilé, **jamais testé** | Vrai pilote tactile HID multipoint (filtre sous mshidkmdf, 10 contacts, 1600×2560). À installer à la place de `rmi4probe` (même identifiant matériel) |

Outils user-mode test-signés (ça marche sous RT 8.1) : `devstat.exe` (CM_Get_DevNode_Status), `sdread.exe` (test de lecture brute + empreinte), `usblogw.exe <fichier>` (envoie un fichier vers `\\.\UsbLog`). Sources dans `tools/devstat`, `tools/sdread`.

---

## 5. Kits WinRE (boot.wim modifié, déposé sur la FAT dans `sources/boot.wim`)

Base = `firmware/kit-rt81-work/work-virt3/boot.wim` (sha `bce70e2b…`) : WinRE avec `halextvirt` rev3, clés HAL et `acpitabl.dat`. On le modifie avec `wimupdate` (voir les fichiers `update.txt`). `winpeshl.ini` lance `X:\diag\diag.cmd`.
- **WMI et WScript.Shell sont absents de WinRE** : passer par `reg`, `cscript` (FSO) et nos exe.
- **v6** (`diag6/`, `work-virt6`) : `drvload` exynosdwc3 + exynossd, `diskpart` assigne W à la partition 2, **DISM `/Add-Driver /ForceUnsigned`** des 5 pilotes, puis `bcdedit /default` vers l'entrée RT, et rapport par USB.
- **v7** (`diag7/`) : **diagnostic du BCD en lecture seule** (bcdedit implicite et explicite, hivelist, FirmwareBootDevice…). **C'est le kit actuellement sur la carte.**
- **v8** (`diag8/`) : `bcdboot W:\Windows /s <FAT> /f UEFI`, plus testsigning, bootstatuspolicy et recoveryenabled.
- Références figées : `ref-v5e-touchprobe/`, `ref-v5f-usblog/`.

---

## 6. Installation de Windows RT sur la microSD (procédure qui marche)

Carte de 64 Go, **MBR**, signature `d16b51a8` :
- p1 = FAT (2048, 899072 secteurs, `RT81KIT`). **Actuellement FAT32, type 0x0C** ;
- p2 = NTFS (901120, 58720256 secteurs = 28 Gio, type 0x07) ;
- environ 30 Go libres.

1. `mkfs.ntfs -Q -L WindowsRT /dev/sdb2` ; `wimlib-imagex apply install.wim 1 /dev/sdb2` (≈ 15 à 20 min).
2. **Ajouter seulement** : `halextvirt.dll` dans `Windows\System32\` et `Windows\` ; `acpitabl.dat` dans `Windows\` ; la ruche `SYSTEM.fresh-halext` (deux clés `ControlSet001\Control\OSExtensionDatabase\VEN_SAMS&DEV_5420[&REV_0000]` → `HALExtension=\SystemRoot\System32\halextvirt.dll`) ; `unattend.xml` dans `Windows\Panther\` (OOBE auto : compte local `tao` / (mot de passe de test), autologon, clavier FR).
3. BCD sur WinRE par défaut, puis **run WinRE v6** (DISM des pilotes ; le script rebascule le BCD sur Windows RT).
4. **Sauvegarde `ntfsclone`** de p2 (déjà faite : `winrt-post-dism.ntfsclone.gz`) : elle permet de tout restaurer sans réappliquer ni repasser DISM.
5. Boot de Windows RT.

**Erreurs déjà rencontrées et résolues**
- 0x7B (disque amovible, d'où RMB=0) ;
- « After multiple tries » / 0xC0000001 (`bootstatuspolicy IgnoreAllFailures` + `recoveryenabled No`) ;
- 0xC00002E3 SAM_INIT_FAILURE (conséquence d'un contournement `ChildCompletion` ou de SAM/SECURITY à moitié modifiées → réappliquer l'image) ;
- « Found failed generalization state [6] » (après un *specialize* raté → **restaurer la sauvegarde**, ne jamais relancer par-dessus) ;
- les journaux Setup ne sont écrits sur la carte qu'à l'extinction : **attendre 1 à 2 min** avant de couper.

---

## 7. LE BLOCAGE ACTUEL : magasin BCD système (0xC0000098)

**Faits démontrés** (journaux sauvegardés : `~/sd-backup-20261210/logs-*`) :
- `setupact.log` : « Sysprep_Specialize_Bcd: There was an error opening the system store. Status=[0xC0000098] » → dwRet 0x3EE → « could not configure… ».
- Si on retire **uniquement** l'action SpBcd de `Specialize.xml`, *specialize* passe, mais l'OOBE échoue ensuite : « Windows could not update the computer's boot configuration ». C'est le même problème d'accès au BCD système.
- **Écartés par des tests** : le module de licence (WSLicenseSpecializeState) ; **le BCD fabriqué sous Linux** (régénéré par `bcdboot` natif → même échec) ; **le FAT16** (converti en FAT32 → même échec) ; le **type de partition 0xEF** (pire : Windows ne crée plus de volume) ; aucune réénumération ni retrait du disque dans les logs `exynossd`.
- Diagnostic WinRE v7 :
  - `FirmwareBootDevice = multi(0)disk(0)rdisk(1)partition(1)` ;
  - `SystemBootDevice = ramdisk(0)` ;
  - `bcdedit` implicite → « The requested system device cannot be found » ;
  - `bcdedit /store <FAT>\EFI\Microsoft\Boot\BCD` **fonctionne** (testé lors de runs précédents) ;
  - `HKLM\BCD00000000` absent dans WinRE.
- **Essais firmware « masquer l'eMMC »** (pour que la microSD devienne rdisk(0)) :
  - v5D (eMMC jamais enregistrée) et v5E (eMMC initialisée mais MMC host non publié) **gèlent tous deux au logo Windows**, pour WinRE comme pour RT ;
  - avec fix4, la même carte démarre ;
  - il y a donc une dépendance de bootmgr ou winload à ce 2e BlockIo, **non comprise** ;
  - retour à fix4. Images conservées dans `out/v5D`, `out/v5E`.
- ChatGPT rappelle que Windows associe les noms ARC aux disques **par signature MBR** (ReactOS `arcname.c`). Windows démarre d'ailleurs bien depuis `rdisk(1)partition(2)`. **La théorie « rdisk(1) » est donc affaiblie**, et la cause exacte reste inconnue.

**Hypothèses restantes** (à départager) :
1. Disposition **MBR** : Windows UEFI attend une ESP sur GPT (identification de la partition système, MSR…). → **test GPT**.
2. Incohérence **RemovableMedia** : le BlockIo UEFI de la microSD est « amovible », alors que Windows la voit « fixe » (RMB=0).
3. Device path UEFI, `BootCurrent`/`Boot####` ou runtime services (variables) incohérents.
4. Un comportement du pilote `exynossd` (volumes et cache) : peu probable d'après les logs.

---

## 8. Ce qui n'est PAS fait / dettes

- **Tactile HID** (`rmi4hid`) : jamais testé.
- **Boutons** (PNP0C40) : pas de pilote, ou plutôt pilote intégré à Windows mais nécessitant GPIO (`exynosgpio` OK), non vérifié.
- **eMMC** : interdite pour l'instant.
- **Audio, Wi-Fi, batterie, affichage WDDM** : J0SH1X a des pilotes pour la SM-P900 (même SoC), à porter plus tard.
- **Horloge** : pas de RTC exploitable. L'heure de Windows est figée au boot (9/12/2026 19:05) puis avance pendant la session.
- **Rien n'est commité dans git** depuis f0f720d (beaucoup de fichiers non suivis : docs 37 à 49, `tools/`, `firmware/kit-rt81-work`). **À commiter** (sans clé ni secret : la clé de test est dans `~/s2`, hors dépôt).
- Le doc 46 de GLM et certains anciens docs contiennent des erreurs connues (identifiant testsigning inversé, etc.). **Ce doc 49 fait foi.**

---

## 9. PROCHAINES ÉTAPES (dans l'ordre)

**A. Test GPT sur une 2e microSD** (validé par ChatGPT ; ne touche pas la carte actuelle)
1. Sur la PS5 : `sgdisk` → ESP FAT32 (≈ 260 Mo, type EF00) + MSR (16 Mo, 0C01) + NTFS de test (0700).
2. Copier sur l'ESP le contenu de la FAT actuelle : `EFI\`, `Boot\`, `sources\boot.wim` (kit **v7**), `bootarm.efi`, `DiagBoot.efi`, `startup.nsh`… Adapter le BCD : l'entrée WinRE est en `ramdisk=[boot]`, donc normalement sans changement ; au besoin, passer par `bcdboot` depuis WinRE.
3. Le firmware fix4 doit démarrer depuis cette ESP GPT (EDK2 sait le faire) et trouver `\EFI\Boot\bootarm.efi`. **DiagSeq exige peut-être un « marqueur kit » sur le volume pour l'export** : vérifier `DiagSeq.c` (le marqueur est un fichier à la racine).
4. Run WinRE v7, puis vérifier : `FirmwareBootDevice`, `bcdedit /enum` implicite, ESP reconnue.
5. **Si l'implicite marche** : appliquer `install.wim` sur la partition NTFS de la carte GPT (même procédure qu'au §6, avec `device_partition_gpt` pour le BCD ou `bcdboot`), DISM, sauvegarde, puis boot.
6. **Si ça échoue** : creuser le device path UEFI, `BootCurrent`, les variables et RemovableMedia (hypothèses 2 et 3).

**B. Ensuite** : tactile (`rmi4hid`), boutons, puis bureau. Côté performances, un seul CPU et la carte à ~13 Mo/s.

---

## 10. Pièges connus (ne pas refaire)

- `pgrep -f "wimlib-imagex apply"` se trouve **lui-même** (ou ta boucle d'attente) : utiliser `pidof wimlib-imagex`.
- NTFS sous `ntfs-3g` est **sensible à la casse** : c'est `System32\Drivers`, pas `drivers`.
- `hivexsh` s'arrête sur un `add` de clé existante : utiliser `bcdlib.Hive.ensure()`.
- `osslsigncode` refuse d'écraser un fichier de sortie : supprimer avant.
- `bcdedit` (Linux) sur un vfat monté : « commit failed ». Passer par une copie puis `sudo cp`.
- `heimdall` sans `sudo` : erreur libusb. Le flash échoue proprement sans rien écrire.
- Les dumps DiagTrace (`DJ_*.BIN`) se dégradent en RAM entre deux boots : export au STEP 13B ; le parseur est `tools/v4-work/djparse.py`.
- Passer par Android efface le journal DiagTrace : revenir directement en recovery.
- Au premier boot après un flash, DiagSeq lance Windows automatiquement ; ensuite, garde STEP 17.

---

## 11. Références externes

- J0SH1X (Windows sur Exynos 5420 SM-P900) : `github.com/J0SH1X` → `Exynos5Pkg`, `exynos5_woa_drivers`, `ExynosNtHalExts`, `bcdtools`.
- Microsoft : BcdLibraryElementTypes (testsigning = 0x16000049), BCDBoot, Windows et GPT FAQ.
- Rufus #432 (Windows To Go, BCD ou ESP), forums Sysprep_Specialize_Bcd 0xC0000098 (déploiements manuels, GRUB2 : le BCD et le bootloader doivent être sur la partition système attendue).
- ReactOS `ntoskrnl/io/iomgr/arcname.c` (association ARC ↔ disques par signature).
