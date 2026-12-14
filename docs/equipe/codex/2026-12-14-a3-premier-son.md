# A3 — Premier son sur les deux haut-parleurs du SM-T700

Codex · 14 décembre 2026 · Code local, contrôle syntaxique et modèle numérique. **Écoute en attente.** Revue croisée des horloges et de la coupure thermique demandée dans [REVUES](../REVUES.md) selon [les règles de l’équipe](../README.md#règles-de-sécurité-non-négociables).

## Intégration par Claude

[PROUVÉ] [A2](../JOURNAL.md#L416) a lu `5102/0002` deux fois sur `ACPI\EXYN500A`. L’[INF](../../../drivers/wm5102test/wm5102test.inf) local pointait encore sur EXYN500B. La version 1.1 cible uniquement EXYN500A. `firmware/Exynos5420Pkg/AcpiTables/Dsdt.asl:252–287` affecte SPI2 à ce contrôleur, I²S0, AUDSS et GPZ à AUDI. [DÉDUIT] Réserver les deux blocs au test. Garder AUDI sans pilote actif. Le mapping physique direct ne fournit aucune exclusion mutuelle. Ne pas modifier CLKOUT ou le domaine audio en parallèle.

Depuis `drivers/`, même commande qu’en A2. `tone.h` est inclus par le fichier C.

```sh
sh build-driver.sh wm5102test wm5102test/wm5102test.c
```

[PROUVÉ] Dans `HKLM\SYSTEM\CurrentControlSet\Services\wm5102test\Parameters`, les deux valeurs sont des DWORD. [C](../../../drivers/wm5102test/wm5102test.c):114–132,445–465,500–617 et [T](../../../drivers/wm5102test/tone.h):412–459.

| PowerOn | PlayTone | Effet au premier D0 de l’instance |
|---|---|---|
| absent ou 0 | quelconque | A1, ID si les deux lignes sont hautes |
| 1 | absent ou 0 | A2, vérification PMIC, reset GPIO et identité |
| 1 | 1 | A3 après A2 et deux lectures identiques `5102/0002` |

[DÉDUIT] Conserver le binaire A2 pour le retour arrière. Après revue, activer les deux valeurs pour une seule réinstanciation puis remettre `PlayTone=0`. Le DWORD persiste et un nouveau démarrage peut rejouer le test. Le changement de valeur seul ne lance ni n’interrompt le son. D0 attend la terminaison du thread système pour conserver les mappings et la pile. L’attente A2 jusqu’à 25 s d’uptime reste en place. Aucun timer, DMA, IRQ ni interface utilisateur ajoutés.

[PROUVÉ] C:134–288,561–617. L’accès S2MPS11 existant envoie seulement l’adresse du registre puis lit sa valeur. Aucun changement de tension, aucun octet de configuration envoyé au PMIC. Le PMU Exynos, distinct du PMIC, reçoit les commandes MAU et CLKOUT. [DÉDUIT] Le délai HSI2C3 d’A2 ne sérialise pas les clients. A2 réinitialise ce contrôleur même après expiration de son attente. Éviter les accès concurrents de rmi4hid, bcmwifi ou d’un autre client pendant cette phase.

## Séquence et preuves

[PROUVÉ] Référence locale `third_party/kernel-klimt` à `de0cdcf10dcca77b400f15d83c1edf4f264a0f02`. Les fichiers de carte ci-dessous sont dans `arch/arm/mach-exynos/`. R désigne `include/linux/mfd/arizona/registers.h`, A `sound/soc/codecs/arizona.c`, W `sound/soc/codecs/wm5102.c`, M `drivers/mfd/wm5102-tables.c`. Voir aussi [R5 §4](2026-12-13-r5-audio.md).

1. **Domaine et horloges.** [PROUVÉ] T:25–164, `pm_domains5.c:81–85,127–138,877–892,1082–1098`, `include/mach/regs-pmu.h:99,137,151,389–391,484,743,753,767`, `include/mach/regs-clock.h:382,625`, `clock-exynos5420.c:319–323,367–369,2125–2145,4117–4118`. Si MAU_STATUS et CFG sont à 7, aucun cycle d’alimentation. Si les deux sont à 0, activation éventuelle d’EPLL déjà paramétrée, attente du verrouillage, demande MAU, attente du statut 7 puis libération des pads. Tout état intermédiaire à l’entrée arrête le test. Pas de modification des coefficients PLL. CLKOUT sélection 16, bit 0 à zéro.
2. **Bus esclave.** [PROUVÉ] `clock-audss.c:27–85,102–114`, `include/mach/regs-audss.h:20–36`, `dev-audio.c:55–61`, `drivers/gpio/gpio-samsung.c:4313–4328`. [DÉDUIT] Pour la PIO sans SRP, source interne XTAL et diviseurs /1, gates `0x4C`, GPZ(0..6) fonction 2 seulement sous MAU actif. Ce choix évite de supposer la fréquence d’EPLL. [HYPOTHÈSE] Confirmer le cadencement avec les 4 800 trames silencieuses. Retour arrière par restauration des champs, arrêt de MAU seulement si demandé par A3. En cas d’échec de cet arrêt, conservation d’EPLL et journal d’erreur.
3. **Démarrage codec.** [PROUVÉ] C:315–367, M:1999–2011, `drivers/base/regmap/regmap.c:442–469,517–525`, T:169–262. Écriture SPI BE32 + 16 bits de remplissage + BE16. `drivers/mfd/arizona-core.c:224–315,592–605`, M:60–79,115–170, W:576–624. Si `0x19` bit 0 déjà positionné, exception Samsung à l’attente BOOT_DONE. Correctifs revB, puissance 4, FLL libre, CLOCK_OK, WSEQ 160 avec abandon borné et restauration des horloges. Les tables internes sont envoyées sans relecture exhaustive. Le contrôle de `0x428` et l’attente de fin WSEQ ne prouvent pas chaque écriture interne.
4. **Horloges et chemin.** [PROUVÉ] T:205–306, A:699–774,776–866,932–939,1071–1160,1276–1440,1465–1528, `sound/soc/codecs/arizona.h:27–36,54`, `sound/soc/samsung/adonisuniv_wm5102.c:46,451–471`. [DÉDUIT] 24 MHz / 2 × (8 + 24/125) / 4 = 24,576 MHz. Contrôles CLOCK_OK et LOCK, SR1=3, SYSCLK=0x244 puis les deux séries post-SYSCLK. AIF1 maître 1,536 MHz, 32 cycles, slots 0/1, RX1/2 vers `0x6B0/0x6B8`. W:47,850–881, A:338–339, M:633–634. Volume DAC `0x5C` soit −18 dB, mélangeur `0x80`, rampe PCM de 1 024 trames à chaque extrémité.
5. **Protection.** [PROUVÉ] T:265–309,346–435, A:69–139, R:2566–2573,2618–2625,5074–5136,5182–5203. OUT4 d’abord muet. `0xD21` doit conserver LOCK et exclure avertissement thermique, arrêt thermique, sous/surcadencement et erreur CLKGEN. Contrôle avant activation, pendant la montée, avant démutage puis toutes les 240 trames (nominalement 5 ms). Arrêt sur erreur SPI. Les deux mutes et OUT4 off sont tentés séparément. Si la coupure ne se confirme pas, /RESET du codec est forcé bas. C’est ensuite le retour GPIO d’A2. Correction de R5, `0x401` figure dans M:1218–1221,1938, `0x406` est absent de la liste des registres lisibles du WM5102. Seul `0x401` valide les sorties.
6. **PCM.** [PROUVÉ] T:311–389 et `sound/soc/samsung/i2s-regs.h:41–72,97–131,161–173`. FIFO primaire `TXD +0x10`, mode `0x1800`, CON bits 8/10 plein/vide, niveau FIC [11:8]. Aucun bit DMA actif. [DÉDUIT] 96 000 mots stéréo à 48 kHz, même échantillon signé dans chaque moitié, période 48. Les attentes FIFO sont bornées. Le thread peut être préempté, la lecture thermique n’est pas une garantie temps réel. Une pause supérieure à 50 ms entre contrôles ou une durée dépassant 2,2 s interrompt la boucle. Un accès MMIO qui ne rend jamais la main échappe à ces délais.

## Traces à récupérer

[PROUVÉ] C:445–465, T:38–118,205–306,331–435. Séquence attendue, sans mesure A3 à ce stade.

- `MAU_STATUS`, `AUDSS`, `CLKOUT`, `GPZ`, `MOD`, puis `BOOT_DONE`, `freerun CLOCK_OK`, `WSEQ idle`, `FLL1 CLOCK_OK + LOCK`.
- `thermal/clock D21`, `OUT4 muted status401`, `FIFO prefill` et `silence 4800`. Le démutage exige 70 à 140 ms pour ces trames de silence. Un arrêt avant ce point doit se diagnostiquer côté horloges et FIFO avant de modifier le volume.
- `mute sent, OUT4 off confirmed`, `FIFO frames=96000`, environ 20 000 000 unités de 100 ns, `underruns`, dernière valeur thermique, `A3 stream complete` ou `ABORT` avec étape. [DÉDUIT] Une fin de flux avec sous-alimentations FIFO peut donner un son haché. Seule l’écoute de tao validera le son.

[PROUVÉ] Contrôles locaux du 14 décembre. Clang `-fsyntax-only -Werror` avec options Thumb ARM32 de `drivers/build-driver.sh` et WDK 10.0.19041 KMDF 1.13, aucune erreur. Comparaison numérique des quatre séries de correctifs avec M et W, contrôle exhaustif du masque D21 sur 65 536 valeurs, modèle des 96 000 trames avec début et fin à zéro, crête 1 036 soit −30,002 dBFS. Aucun lien, signature, déploiement ni test matériel. Vérifier notamment l’import `ZwWaitForSingleObject` sur le noyau RT.
