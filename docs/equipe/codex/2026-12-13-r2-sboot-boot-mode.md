# R2 — Power seul, recovery et écran noir sur SM-T700

Codex · 13 décembre 2026 · Analyse statique, sans essai matériel. Firmware du dépôt à `536d01c`, chemins relatifs à `firmware/Exynos5420Pkg/`.

**[DÉDUIT] Premier suspect pour Restart — le préarmement permanent de recovery.** Le retirer en premier dans une variante de diagnostic. **Pour Arrêter puis Power, le cas reste ouvert.** Si le couple normal a réellement été conservé jusqu’à la coupure, la seule écriture du constructeur ne suffit plus à expliquer le choix de recovery. Distinguer une nouvelle entrée UEFI d’un écran noir avant de conclure que S-Boot a choisi p10.

## Ce que v6H change

| Étape | [PROUVÉ] Source et effet |
|---|---|
| Début UEFI | `Library/chagalllteLib/chagalllteLib.c:176–189` réinitialise le ring, agit sur watchdog, MCT et FIMD, puis met INFORM3 à `0x12345670` (NONE). |
| Construction de la bibliothèque runtime | `chagallmin.dsc:163,345`, `chagallmin.fdf:66`, `Library/ExynosResetLib/ExynosResetLib.c:25–38,158–173` réarment ensuite INFORM2/3 à `0x12345678/0x12345674`. |
| Reset par ACPI | `AcpiTables/Facp.aslc:54–58` annonce une écriture DWORD de 1 à `0x10040400`. [DÉDUIT] Si Windows l’utilise directement, aucun appel à ResetCold n’est requis et la dernière paire reste en place. |
| Reset par service EFI | `ExynosResetLib.c:45–72` impose à nouveau 78/74 puis SWRESET, même après une correction manuelle. **Attention à KlimtRescue** — `Applications/KlimtRescue/KlimtRescue.c:49–57` écrit 70 puis demande EfiResetCold. [DÉDUIT] Avec ce runtime, son commentaire promettant NONE est périmé. |
| Arrêt EFI | `ExynosResetLib.c:76–88` abaisse d’abord PS_HOLD bit 8, sans changer INFORM2/3. Seulement si le CPU tourne encore après la boucle, le code écrit 0/70 puis SWRESET. Il ne mesure pas la présence du chargeur. |

[DÉDUIT] La relecture de 70 sous Windows (Claude, JOURNAL, entrée J1b du 13 décembre) exclut un échec immédiat de cette écriture. Elle ne dit ni quel service a finalement tourné, ni si l’alimentation a été coupée, ni ce que S-Boot a lu. **Aucune branche de ResetShutdown ne réécrit 74.** Le constructeur du démarrage suivant intervient trop tard pour expliquer la sélection de sa propre image.

## Contrat côté Samsung

[SOURCE] Arbre [exynos5420, révision de0cdcf](https://github.com/exynos5420/android_kernel_samsung_exynos5420/tree/de0cdcf10dcca77b400f15d83c1edf4f264a0f02), `arch/arm/configs/lineageos_klimtwifi_defconfig:444,513,3223` et `arch/arm/mach-exynos/Makefile:286`. Les chemins suivants partent de `arch/arm/mach-exynos/`. Cet arbre documente le producteur de la demande. L’identité du noyau installé et la version exacte du S-Boot KitKat restent à établir.

- [PROUVÉ] `include/mach/map.h:76`, `include/mach/regs-pmu.h:27–30,76–78,146–148` donnent la PMU à `0x10040000`, SWRESET à +400, RST_STAT à +404, INFORM2/3 à +808/+80C et PS_HOLD à +330C (hex).
- [PROUVÉ] [sec-reboot.c, lignes 64–145](https://github.com/exynos5420/android_kernel_samsung_exynos5420/blob/de0cdcf10dcca77b400f15d83c1edf4f264a0f02/arch/arm/mach-exynos/sec-reboot.c#L64-L145) installe les callbacks restart et power-off. Pour restart, INFORM2 = `0x12345678` inhibe la demande de charge LPM dans les deux cas. INFORM3 = `0x12345670` sans commande ou `0x12345674` pour recovery. Après vidage des caches, `common.c:499–506` déclenche SWRESET avec 1.
- [PROUVÉ] `sec-reboot.c:10–61` attend le relâchement de Power pour baisser PS_HOLD et réessaie à une seconde d’intervalle. Avec câble, charge sans fil ou cinq échecs, sous condition `!is_ovlo_state || !lpcharge`, il écrit **seulement INFORM2 = 0** puis redémarre pour la charge. `board-universal5420-battery.c:152–161` reconnaît `androidboot.mode=charger`. [DÉDUIT] Le compteur est local à cet arrêt. Il ne démontre aucun compteur persistant d’échecs de boot. Laisser USB branché pour observer peut changer l’expérience.
- [PROUVÉ] `resetreason.c:26–57` décode RST_STAT, notamment bit 29 logiciel, 28 warm, 20 watchdog système, 16 broche reset. [DÉDUIT] Relever le mot brut et les bits cumulés. Aucun de ces bits ne prouve à lui seul la partition choisie ou une coupure complète.
- [PROUVÉ] `sec_debug.c:518–551,828–848` peut aussi écrire une cause d’upload dans INFORM3/4/6 et un marqueur RAM `0x66262564` si kernel_fault est actif. Le notifier de reboot normal efface le marqueur RAM. [DÉDUIT] Une valeur hors préfixe peut avoir un autre auteur. Aucune priorité sur recovery n’est établie.

[SOURCE] [Alendal et al., DFRWS 2018, tableau 2, p. S65](https://dfrws.org/sites/default/files/session-files/2018_EU_paper_forensics_acquisition-analysis_and_circumvention_of_samsung_secure_boot_enforced_common_criteria_mode.pdf#page=6) publient une analyse de S-Boot avec NONE = 0 et RECOVERY = 4. La figure 3 traite du mode download. **[DÉDUIT]** Je n’ai trouvé aucune RE spécifique à ce chargeur SM-T700 donnant l’ordre touches, cause de reset, INFORM, charge et stockage. Le chemin Samsung étudié ne demande aucune écriture PARAM/misc pour recovery. Cela laisse ouverte une lecture autonome par S-Boot, un autre registre ou un repli après échec de BOOT. Aucun indice ici ne justifie de modifier le stockage.

## Écran et USB

[PROUVÉ] Notes locales antérieures à v6H, `docs/12-premier-boot-uefi-resultats.md:7,12,15,19,22` dans le dépôt de travail. Un recovery logiciel a déjà donné un GOP lisible, un retour Android via l’ancien reset NONE a réussi et l’USB UEFI était absent durant ce test. `docs/49-HANDOFF-REPRISE-COMPLETE.md:46` signale aussi des écrans noirs intermittents après recovery logiciel.

[PROUVÉ] `Drivers/SimpleFbDxe/SimpleFbDxe.c:5,427` réutilise FIMD1/DSI1. `chagallmin.fdf:83–96` contient SimpleFbDxe et une section USB vide. Côté Windows, `drivers/exynosdwc3/exynosdwc3.c:1056,1373,1545–1546` passe par BoardPreCore si nécessaire puis CoreInit et fournit PONG. `Library/PlatformBootManagerLibDiag/PlatformBm.c:1006–1011` distingue boot direct et diagnostic.

[DÉDUIT] Le logo indique un affichage transitoire. Il ne garantit pas un balayage actif au transfert. Une absence de PONG ne localise pas la panne au PHY. [HYPOTHÈSE] État hérité différent, délai de stabilisation ou bifurcation Vol+ dans notre BDS. Comparer les traces ci-dessous avant d’engager une réinitialisation de la dalle ou de l’USB.

## Test discriminant proposé à Claude et tao

1. **[DÉDUIT] Exploiter les deux logs déjà recherchés.** Vérifier leur fraîcheur par un identifiant de passage indépendant du ring ou une trace externe horodatée. Comparer entrée UEFI, sélection Release/DiagSeq, lancement Windows et entrée D0 USB. Un nouveau marqueur UEFI prouve le passage par notre image. Un ancien ring ou son absence ne tranche rien. Contrôler le relâchement de Vol+ avant BDS et garder carte, câble et version identiques pour comparer l’affichage.
2. **[HYPOTHÈSE] La dernière écriture est différente de celle relue.** Pour une future trace revue, distinguer Cold/Warm, Shutdown avant PS_HOLD et repli après la boucle. Relever INFORM2/3 au dernier point accessible et garder la trace hors du ring réinitialisé, sans écriture eMMC. À la première entrée CPU primaire, échantillonner RST_STAT, INFORM2/3/4/6 et touches avant les actions des lignes 177–189. Conserver les valeurs en variables puis les journaliser après LogRingReset. Comparer l’état FIMD/TRIGCON avant correction si le bloc est accessible. Cette capture est déjà **postérieure à S-Boot**. Une entrée 74 seule ne prouve pas sa valeur avant sélection. L’absence de callback est compatible avec le reset ACPI direct.
3. **[HYPOTHÈSE] Le préarmement cause la boucle.** A/B sur le même firmware, A actuel, B sans les deux écritures du constructeur uniquement. Garder FADT et Cold/Warm identiques. Comparer séparément Restart par registre confirmé et Arrêter puis Power sur batterie sans câble, Power relâché pendant l’arrêt. Si le reset direct revient à Android en B, le préarmement est impliqué. Un passage Cold/Warm réarme 74 dans les deux variantes et invalide cette comparaison. Pour contrôler ce dernier cas, variante séparée avec Cold/Warm à 78/70 comme le restart Samsung normal.
4. **[HYPOTHÈSE] Si p10 reste prouvée après sortie 78/70**, rechercher d’abord une seconde séquence de reset ou une tentative Android intermédiaire dans une trace de boot disponible. Si seule la présence du câble change le résultat, privilégier LPM. Si l’entrée UEFI et le choix BDS sont identiques mais le premier état FIMD diverge, l’héritage écran devient prioritaire. À état vidéo identique, chercher le premier jalon divergent avant de conclure à un chemin court S-Boot.

[DÉDUIT] Politique candidate si confirmée — garder NONE par défaut, réserver recovery à une demande explicite et éviter de laisser 74 armé avant PS_HOLD. Le reset ACPI direct perdrait alors le retour automatique à Windows. Aucun changement appliqué. Toute variante matérielle reste soumise à la revue et au GO de tao, RECOVERY p10 uniquement.
