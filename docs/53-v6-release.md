# v6 release — SM-T700, 12/12/2026

[Patch unique et réversible](../tools/v6-release/01-release-v6.patch) pour le répertoire contenant Exynos5420Pkg. Les deux parties partagent une interface privée et doivent être appliquées ensemble. Base vérifiée sur la copie locale `publish/samsungurface-rt/firmware` (dépôt public 0fecf2a). Je n'ai pas accédé au checkout PS5 e93f13e.

## Application

Depuis la **racine Git** de l'arbre EDK2 contenant directement Exynos5420Pkg, avec PATCH pointant sur le chemin absolu du diff transféré, contrôler d'abord les six chemins.

```sh
git apply --check --verbose "$PATCH"
git apply "$PATCH"
```

Si la racine Git contient `firmware/Exynos5420Pkg`, ajouter `--directory=firmware` aux deux commandes depuis cette racine. Depuis un sous-répertoire Git, un contrôle peut ignorer tous les fichiers. Refuser un résultat « Skipped patch ». Pour annuler, utiliser les mêmes chemins avec `git apply -R --check` puis `git apply -R`. Le diff garde les fins de ligne CRLF de PlatformBm.c.

## Choix au démarrage

- Pour entrer en recovery, garder la combinaison habituelle de S-Boot. **Relâcher Vol+ dès que le recovery prend la main** pour Windows. Garder Vol+ jusqu'au début de DiagSeq pour diagnostiquer. BDS lit une seule fois GPX0DAT (0x13400C04, bit 2 actif bas) dans AfterConsole. La file de touches et les répétitions de KeypadDxe ne sélectionnent pas le mode. Aucune temporisation de sélection. Le moment exact du relâchement reste à tester.
- En mode normal, PcdPlatformBootTimeOut passe de 12 à 0. Le chemin saute logo BDS, raccourcis, enregistrement du shell et toute l'application DiagSeq. Il conserve ConnectAll pour publier les volumes. Le délai du menu BCD de Windows reste indépendant.
- Détection en deux passes. D'abord le volume système GPT du contrôleur dw_mmc.2, reconnu par le GUID constructeur de DwMmcHcDxe, un nœud HD GPT avec signature GUID et PartitionInfo.System. Sinon premier SimpleFileSystem admissible contenant le fichier (FatDxe dans chagallmin). Le GUID dw_mmc.0 de l'eMMC est exclu avant OpenVolume. Aucun export ni écriture de fichier par le nouveau chemin. Le contrôleur eMMC reste publié comme en v5F.
- Le chemin unique recherché est `\EFI\Microsoft\Boot\bootarm.efi`. Sur l'ESP microSD, FileDevicePath fournit le nœud HD réel et le chemin fichier. On retire le préfixe constructeur pour le chemin court HD(GPT)/File. Sur les volumes de repli on garde le chemin complet. Aucun PARTUUID codé en dur.
- BDS peut déjà avoir attribué le numéro 0 à DiagSeq dans BdsFormalizeOSIndicationVariable. En mode normal, on réécrit explicitement Boot0000 actif « Windows Boot Manager », puis BootOrder limité à un UINT16 nul à chaque entrée. On exige le magasin émulé. Les autres Boot#### ne sont pas effacées. EfiBootManagerBoot de la bibliothèque BDS lance l'option immédiatement, gère BootCurrent et ReadyToBoot. Pas de LoadImage manuel. Le chemin intervient avant le traitement générique de BootNext déjà mis en cache et de la demande d'interface firmware. Ces mécanismes ne choisissent donc plus le démarrage de cette variante.
- Si le fichier manque, si les variables échouent ou si l'application revient, le firmware imprime le statut et s'arrête avec watchdog neutralisé. C'est un choix de reprise manuel pour éviter une boucle et un export involontaire. Forcer le redémarrage puis reprendre recovery avec Vol+ maintenu. Aucun essai automatique d'un second chargeur après un échec BDS.
- Avec Vol+ le chemin appelle explicitement le menu FV DiagSeq configuré par PcdBootManagerMenuFile. Les exports, les sondes et la garde historique restent propres au diagnostic. L'option Windows 0000 est imposée uniquement en mode normal.

## DiagTrace

DiagTraceDxe publie une interface privée au DXE. AfterConsole lui communique la même décision que celle utilisée pour le boot. L'observation commence donc plus tard que dans v5F, y compris en diagnostic. En normal, en-tête et enregistrements du ring conservés, hooks EBS/Reset et événement EBS_FAILED, sans copie des 516 Kio, heartbeat, FIMD, LoadImage, StartImage, GetMemoryMap ou watchdog instrumentés. Les sondes PPI27 et CP14 sont dans DiagSeq, qui ne s'exécute pas. ExtScan reste désactivée dans les deux modes. En diagnostic, capture brute avant modification du journal et réactivation de l'instrumentation v5F.

Correction commune importante : l'ancien CreateEvent utilisait EVT_NOTIFY_SIGNAL seul, sans rattachement à la sortie des boot services. Désormais EVT_SIGNAL_EXIT_BOOT_SERVICES déclenche DjEbsNotify pour restaurer ResetSystem et le CRC avant l'exécution runtime. Aucun hook Reset si la création échoue. Le hook Reset écrit directement sans RaiseTPL, car un reset peut arriver à TPL élevé. Le journal après EBS n'intercepte pas les resets de Windows.

## Validation attendue par Claude

1. Vérifier la place dans le FV après build et garder l'image de retour v5F. Aucun changement dans les sources timer, ACPI, GOP, DwMmcHcDxe, carte RAM, DiagSeq ou FDF.
2. Sur GPT, sans Vol+ au passage BDS, vérifier l'absence de STEP et de DJ nouvellement exporté, puis le bureau. Avec bcdprobe vérifier BootCurrent=0000, BootOrder=[0000], description et GUID de la partition ESP. Vérifier un second démarrage à chaud.
3. Vol+ maintenu, vérifier DiagSeq et l'export du boot précédent, dont EBS_CALL/SIG/RET si le journal a persisté. Puis démarrer normalement malgré une éventuelle garde STEP 17 persistante.
4. Si nécessaire, comparer l'ancienne microSD MBR en lecture de boot, puis le cas sans carte. Le dernier doit afficher une erreur sans lancement eMMC.

Contrôles locaux effectués sur copies : application, inversion et comparaison octet par octet. Contrôle séparé des six chemins dans le dépôt public avec --directory=firmware. Aucun build, assemblage, flash ou chronométrage.
