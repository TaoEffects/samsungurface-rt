# SM-T700 — tactile, boutons et USB hôte · 12/12/2026

Revue Codex locale. Les chemins Android ci-dessous partent de `third_party/kernel-klimt/`, les chemins firmware de `third_party/edk2-chagalllte/Exynos5420Pkg/`. Les sources de référence locales ne prouvent pas le contenu du firmware v5F flashé.

## B — Séparer le 0x7E de la sonde et l'arrêt général

Le bureau atteint sans sonde est un indice. Le 0x7E au reboot WinRE sans elle empêche d'attribuer tous les plantages au tactile. Il manque le code d'exception, le PC et les bases des modules du même boot. Garder les versions USB/SD constantes pour comparer les essais.

1. `rmi4probe.c:237–265` lit F01 par SPB synchrone dans une ISR **passive**. Ce niveau permet l'attente, mais une ligne GPX1_6 active bas restant basse faute d'acquittement peut relancer l'ISR. Chaque échec écrit trois valeurs registre. Le seuil 2000 compte les échecs cumulés. Après ce seuil, l'ISR retourne TRUE sans acquitter, en attendant le travail de désactivation. Rechercher IrqState, IrqCount, IrqLastStatus, IrqIntStatus. Sans échecs répétés, la piste EvtDisableWork perd beaucoup de poids.
2. Le travail différé relit C->Interrupt et C->Key au moment de son exécution. PrepareHardware recrée ces ressources et la cible SPB sans ReleaseHardware symétrique. Sur rééquilibrage PnP, un ancien travail pourrait agir sur la nouvelle génération. Aucune preuve d'un accès après libération. Un parent WDF vivant ne garantit pas que la ressource matérielle est encore active.
3. `rmi4hid` crée déjà son interruption une fois dans DeviceAdd, sans travail de désactivation. Il partage cependant les appels synchrones sans délai, l'écriture registre en ISR et la cible conservée après retrait. Le filtre pouvait aussi terminer l'initialisation malgré un échec de configuration F01, puis activer toutes les sources alors qu'il ne traite que F12.

### Deux variantes indépendantes

Depuis `tools/exynos5_woa_drivers/`, appliquer avec `git apply patches/03-probe-noirq.patch` ou `git apply patches/04-hid-lifecycle.patch`. Même ID EXYN5020, **un seul pilote installé à la fois**. Vérifier le service réellement lié et le LowerFilters après remplacement.

- **03** est une sonde de diagnostic sans interruption ni travail différé. Attendu Step=5, IrqState « diagnostic sans IRQ ». Le test conserve alimentation/PDT/F01, ajoute la fermeture SPB et le délai. Un succès cible cet ensemble de différences sans isoler une instruction. Si le quota de boots est court, passer directement à 04.
- **04** garde l'ISR passive et l'interruption créée une fois. Ouverture SPB par préparation, init F01/F12 à chaque entrée D0, aucune écriture registre en ISR, sortie D0 après déconnexion IRQ puis fermeture en ReleaseHardware. Masque F12 seul, rejet si ses bits débordent de l'unique octet traité. Le rapport n'actualise l'état transmis qu'après copie réussie. Un relâchement sans lecteur attend encore un prochain événement.
- Les deux demandent un délai SPB de 500 ms par envoi. L'annulation dépend du contrôleur. Cela ne garantit pas une borne stricte. 04 ne supprime pas une tempête si ATTN reste basse en panne I²C. Surveiller progression IRQ/rapports, appui, relâchement, deux doigts, puis arrêt et retour D0. Si panne, relever les deux premiers paramètres du bugcheck avant de modifier le GPIO. La remise sous tension à chaque reprise et le masque F12 sont à valider sur cette révision.

## C — Boutons déjà décrits dans la DSDT de référence

Le noyau local utilise les fichiers de carte `arch/arm/mach-exynos/board-klimt-input.c:590–611` et `include/mach/gpio-klimt-3g-rev00.h:199–202,219`. Les quatre entrées sont actives bas, anti-rebond Android 10 ms. Même câblage dans `Drivers/KeypadDxe/KeypadDxe.c`. La numérotation Windows vient de mBanks dans `tools/exynos5_woa_drivers/exynosgpio/exynosgpio.c:94–115`, huit broches par banque logique.

| Ordre BTNS | GPIO | Banque × 8 + ligne | GSI parent | Réveil dans la DSDT |
|---|---|---|---|---|
| Power | GPX2_2 | 2 × 8 + 2 = 18 | 64 | oui |
| Home / Windows | GPX0_5 | 4 × 8 + 5 = 37 | 58 | non |
| Vol+ | GPX0_2 | 3 × 8 + 2 = 26 | 57 | non |
| Vol− | GPX0_3 | 3 × 8 + 3 = 27 | 57 | non |

`AcpiTables/Dsdt.asl:130–170` contient déjà GPIO et BTNS. Comparer à l'AML **active** avant de flasher. Si absent, reprendre le bloc existant dans le scope _SB de la DSDT publiée par le firmware, après GPIO. Ne pas dupliquer BTNS. Le `Windows/acpitabl.dat` extrait de work-virt7 est une CSRT seule de 100 octets, à conserver pour la HAL.

```asl
Device (BTNS)
{
    Name (_HID, "PNP0C40")
    Name (_UID, 0)
    Name (_CRS, ResourceTemplate () {
        GpioInt (Edge, ActiveBoth, ExclusiveAndWake, PullUp, 0, "\\_SB.GPIO") { 18 }
        GpioInt (Edge, ActiveBoth, Exclusive, PullUp, 0, "\\_SB.GPIO") { 37 }
        GpioInt (Edge, ActiveBoth, Exclusive, PullUp, 0, "\\_SB.GPIO") { 26 }
        GpioInt (Edge, ActiveBoth, Exclusive, PullUp, 0, "\\_SB.GPIO") { 27 }
    })
}
```

Le pilote convertit InterruptActiveBoth en 0x4. Conserver les deux fronts pour appui/relâchement. Le champ anti-rebond ASL reste à zéro comme dans le modèle. Vérifier la ressource combiner 0x10440000, les GSI dans l'ordre des banques, puis `Enum\ACPI\PNP0C40`, Service, problem code, `setupapi.dev.log` et l'INF du Windows complet. Aucun INF de Windows/inf du WinRE local ne cite PNP0C40. La DSDT mentionne exynosbtn sous mshidkmdf. Si aucun pilote ne se lie sous RT complet, traiter la liaison HID avant toute modification des broches. Valider Vol± avant Power, puis Home. Android autorise aussi le réveil Home, à différer.

## D — USB hôte, conception à deux profils

### Éléments établis

- `Windows/inf/usbxhci.inf` du WinRE work-virt7, section Generic.NTarm, associe **ACPI\\PNP0D10** à Generic.Install / USBXHCI.SYS. ACPI0007 identifie les processeurs de la DSDT. Vérifier aussi USBXHCI, UCX01000, USBHUB3, HIDUSB et leurs dépendances dans RT complet.
- `lineageos_klimtwifi_defconfig` sélectionne DRD CH0, xHCI Exynos et **CONFIG_MFD_MAX77888=y**. MAX77803 MFD est désactivé. Les Makefiles misc:55–56 et mfd:94–95 sélectionnent max77888-muic.c et max77888.c malgré les symboles max77803. Confirmer PMIC_ID2 et ID MUIC sur la révision réelle avant de piloter la charge.
- `drivers/usb/dwc3/exynos-drd.c:537–538` et `include/linux/usb/exynos_usb3_drd.h:17–18` donnent la fenêtre hôte 0..0x7FFF. La DSDT UFN0 donne base 0x12000000, GSI 104, _CCA=0. Les registres globaux DWC3 à +0xC100 et suivants restent à la couche plateforme. Android limite son masque DMA à 32 bits dans dev-usb3-drd.c. Vérifier les adresses DMA, la cohérence cache et le routage IRQ sous RT.

### Première version

Un choix de boot explicite dans DiagSeq, profil journal par défaut. Choisir le rôle avant publication ACPI, sinon utiliser deux variantes de table au build. UFN0 et XHC0 doivent être mutuellement exclusifs. Voici le remplacement proposé **uniquement dans le profil hôte**, après initialisation réussie.

```asl
Device (XHC0)
{
    Name (_HID, "PNP0D10")
    Name (_UID, 0)
    Name (_CCA, 0)
    Name (_CRS, ResourceTemplate () {
        Memory32Fixed (ReadWrite, 0x12000000, 0x00008000)
        Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 104 }
    })
}
```

1. **Journal** conserve UFN0/EXYN5001 et exynosdwc3. Aucun boost. **Hôte** interdit le démarrage du pilote device. Son CoreInit force DEVICE et son arrêt peut laisser du DMA actif. Partir d'un contrôleur réinitialisé et inactif. Si HALT échoue, abandonner la bascule. Aucun partage simultané du port ni transition à chaud dans cette version.
2. Porter le socle horloges, reset et PHY de BoardPreCore/BoardPostCore hors du pilote device. Comparer avec exynos-drd.c et exynos-drd-switch.c. Router D+/D− AP_USB, régler GCTL.PRTCAPDIR en hôte (1 aux bits 13:12), valider GSNPSID, CAPLENGTH, HCIVERSION, DBOFF/RTSOFF et la disponibilité de la fenêtre xHCI. Ne pas armer EP0 ni le tampon d'événements device. LOW_VBOOST du PHY concerne le réglage analogique, il ne produit pas VBUS.
3. **Alimentation séparée**. Dans drivers/mfd/max77888.c:34–35, MUIC 0x25 et PMIC/chargeur 0x66 sont deux adresses I²C 7 bits. Le MUIC identifie l'adaptateur (ADC_GND, vérifier aussi VBUS et le type de câble) et commute le chemin USB. Le bloc chargeur génère le 5 V. Voir board-universal5420-usb.c:150–168 et drivers/misc/max77888-muic.c:1839–1966. Le chemin otg_control coordonne ACCDET, masques IRQ, charge/buck, OTG/BOOST et CHG_CNFG_11. powered_otg_control est un chemin distinct. Ne pas transposer une écriture isolée ni traiter un câble alimenté comme un adaptateur passif.
4. **Prérequis au 5 V**. Prévoir un propriétaire plateforme actif sous Windows pour détecter retrait, VBUS externe, défaut de courant et arrêt, couper la source et restaurer l'état de charge et les masques. Un boost laissé par le firmware après ExitBootServices ne suffit pas. En cas d'identité incertaine, échec I²C, VBUS déjà présent ou absence de surveillance, laisser la source coupée. Ne jamais alimenter le câble vers la PS5. Faire le premier test de liaison xHCI sans boost ni périphérique. Ensuite seulement, avec gestion VBUS validée, tester un périphérique simple.
5. Conserver le ring OsLog et capturer sur microSD les états PnP, setupapi.dev.log et événements USB. Sans exynosdwc3, pas de PONG, ni de relais en direct, ni de périphérique UsbLog. Prévoir un retour au profil journal au boot suivant. Un journal persistant en RAM peut être perdu au reset.

Ces fragments ASL sont des propositions de conception. Aucun changement de firmware ni commande PMIC appliqué.
