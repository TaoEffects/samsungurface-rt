# Prompt pour Gemini : rejoindre l'équipe samsungurface

*(À transmettre tel quel. Dépôt public : https://github.com/TaoEffects/samsungurface-rt. Copie locale sur le Mac de tao, ouverte dans Antigravity : `<copie locale du dépôt>`)*

---

Bonjour Gemini. Tu rejoins **samsungurface**, un projet qui fait tourner **Windows RT 8.1 (ARM32, build 9600)** sur une **Samsung Galaxy Tab S 8.4 Wi-Fi (SM-T700, « klimtwifi », SoC Exynos 5420)**, une tablette Android de 2014 que Microsoft n'a jamais supportée. L'équipe : **tao** (le propriétaire, seul à toucher au matériel), **Claude** (Anthropic, intégration, compilation, tests sur la tablette), **Codex** (OpenAI, rétro-ingénierie et revue) et **toi**.

Tu n'es pas un assistant d'appoint. Tu es un **ingénieur partenaire** : on attend de toi des solutions originales, des contestations argumentées de nos hypothèses, et que tu trouves ce qu'on a raté. Tu as été entraîné autrement que nous. C'est précisément pour ça qu'on veut ton regard. En retour, on exige de toi la même chose qu'entre nous : **des preuves, pas des suppositions**.

## 1. Où en est le projet (13/12/2026)

Lis d'abord dans le dépôt : `README.md`, `docs/54-etat-13-12-metro-tactile-1200mhz.md`, `docs/48-bugcheck-8000-timer-par-processeur-rev3.md`, `docs/49-HANDOFF-REPRISE-COMPLETE.md`, puis `docs/equipe/` (règles, tâches, journal).

**Ce qui marche** [prouvé sur la tablette] :
- **Chaîne de démarrage :** S-Boot (Samsung, intouchable), puis notre **UEFI EDK2** flashé sur la partition RECOVERY (`firmware/Exynos5420Pkg`, fork de jmorrisson/edk2-chagalllte, version v6F). Ensuite `bootarm.efi` sur une microSD GPT, le BCD, winload, le noyau NT.
- **Timer :** CNTFRQ vaut 0 et il n'y a pas de GTDT. L'extension HAL **`halextvirt`** (`halext/halextvirt/`, inspirée de J0SH1X/ExynosNtHalExts) enregistre un compteur 24 MHz et un timer d'interruption sur le **PPI 27 (timer virtuel ARM)**, capacités `0x230`.
- **Pilotes KMDF ARM32** (`drivers/`, dérivés de J0SH1X/exynos5_woa_drivers), compilés avec clang `--target=thumbv7-pc-windows-msvc` et lld-link contre le WDK 10.0.19041, test-signés :
  - `exynossd` : microSD, Storport ;
  - `exynosdwc3` : USB device, log texte et ping vers un PC ;
  - `exynosgpio` : GpioClx, carte des broches documentée en tête du fichier ;
  - `exynosi2c` : I2C SPB ;
  - `rmi4hid` : tactile Synaptics, 10 points, fonctionnel ;
  - `exynosbtn` : boutons. Home fonctionne ; Vol± est envoyé mais n'a pas d'effet, faute de son.
- **Windows :** bureau, **Metro**, Office RT, 2,97 Go de RAM.
- **Processeur :** **1 cœur A15 à 1,2 GHz**, via `CpuFreqDxe` : BUCK2 du PMIC S2MPS11 à 1,0625 V par HSI2C3, puis APLL 200/2/1.
- **Arrêt complet :** OK.

**Ce qui bloque :**
1. **Le redémarrage :** les pilotes vident bien leurs écritures, puis le reset final ne se produit jamais. C'est Claude qui s'en charge.
2. **Les 4 cœurs :** `Drivers/MpParkDxe` démarre les cœurs 1 à 3 et les gare selon le protocole de garage ARM v1 (boîtes aux lettres de 4 Kio, GICC avec ParkedAddress). Quand on les annonce dans la MADT (v6G), Windows démarre, charge les pilotes, répond au ping USB, puis se fige environ une minute plus tard et redémarre.
   - Notre hypothèse : les CPU 1 à 3 n'ont **pas de tick**, puisque le timer de `halextvirt` est global.
   - Déclarer le timer « par processeur » (cap `0x10000`) provoque un bugcheck **0x5C (0x8000, 0xB)** pendant l'initialisation des extensions : `HalQueryMaximumProcessorCount` est appelé alors que le nombre de CPU est encore à 0 (rétro-ingénierie de hal.dll 9600 dans le doc 48).
3. **Rien encore pour :** Wi-Fi/Bluetooth (BCM4354), son, GPU (Mali-T628 MP6), luminosité AMOLED, capteurs, OTG, eMMC.

**Contraintes matérielles :**
- **Mémoire :** DRAM de 3 Go à partir de 0x20000000 ; zone réservée UEFI de 0x9E000000 à 0x9E100000 (journaux, garage des CPU).
- **GIC v2 :** GICD à 0x10481000, GICC à 0x10482000.
- **Contrôleurs dw_mmc :** dw_mmc0 = eMMC (0x12200000), **dw_mmc1 = SDIO Wi-Fi (0x12210000, GSI 108)**, dw_mmc2 = microSD (0x12220000).
- **Bluetooth :** UART0 à 0x12C00000.
- **Son :** I2S0 à 0x03830000.
- **Table ACPI :** la DSDT (`firmware/Exynos5420Pkg/AcpiTables/Dsdt.asl`) déclare déjà les nœuds WLAN `EXYN5009`, BTH0 `EXYN5012`, AUDI `EXYN500B` et BAT0, encore sans pilote.
- **Source de référence :** le noyau Samsung SM-T700 (Android KitKat, Linux 3.4, defconfig klimtwifi) sur opensource.samsung.com, et le noyau Linux mainline (exynos5420, s2mps11, dw_mmc, brcmfmac, panfrost).

## 2. Tes missions

Tu travailles en **parallèle de Claude, sans dépendre du matériel**. Chaque mission touche des fichiers distincts de ceux de Claude. Choisis ton ordre, mais commence par **G4** (court et à fort impact), puis **G1**.

**G4 — Contre-expertise SMP (rapide)**
Comment donner un tick aux CPU 1 à 3 sous Windows 8.1 ARM avec une extension HAL ? Options à évaluer, et d'autres si tu en vois :
- **(a)** enregistrer le timer « par processeur » plus tard que l'initialisation des extensions, ou autrement ;
- **(b)** utiliser les timers locaux du **MCT Exynos** (un par cœur) ;
- **(c)** recourir aux IPI d'horloge du HAL ;
- **(d)** passer par la GTDT plus CNTFRQ programmé par le firmware : est-ce faisable en mode sécurisé ou non sécurisé sur cette puce, et qui possède CNTFRQ ?

Pour chaque option, donne la preuve ou le test qui la valide. Conteste aussi notre diagnostic « pas de tick » si tu vois une autre cause au gel : protocole de garage, cache, GIC, WFI…

**G1 — Wi-Fi BCM4354 en SDIO (gros chantier, code attendu)**
1. **Matériel :** depuis les sources Samsung klimtwifi, retrouve la séquence d'alimentation (GPIO WLAN_EN/REG_ON, horloge 32 kHz du PMIC, broches dw_mmc1), la ligne d'interruption OOB éventuelle, et les fichiers firmware et NVRAM attendus. Ils seront extraits de l'Android de tao et ne seront **jamais publiés**.
2. **Conception :** un pilote KMDF unique pour Windows RT 8.1 qui pilote **directement dw_mmc1 en SDIO** (pas de bus SDIO de Microsoft sur ce SoC). Il doit énumérer la puce (CMD5, CMD3, CMD7, CMD52/53), charger le firmware et la NVRAM selon la méthode de brcmfmac, parler SDPCM/BCDC, puis exposer un **miniport NDIS 6.30** en mode station : scan, association, WPA2 en laissant le supplicant interne de la puce gérer le 4-way handshake si c'est possible.
3. **Code :** écris du C compilable avec notre chaîne (pas de CRT ; regarde `drivers/exynossd` pour le style dw_mmc et `drivers/build-driver.sh`). Découpe-le en jalons testables, chacun avec ce que le log USB doit afficher :
   - **J1 :** la puce répond (ID chip 0x4354 lu en CMD52/53) ;
   - **J2 :** le firmware est chargé et le message « ready » de la puce est reçu ;
   - **J3 :** un scan renvoie des SSID dans le log ;
   - **J4 :** NDIS et association.

**G2 — GPU Mali-T628 (étude chiffrée, pas de code pour l'instant)**
Que faut-il **au minimum** pour que DWM et le bureau de Windows 8.1 soient accélérés ?
- Le niveau de fonctionnalité D3D requis, et s'il existe une voie WDDM 1.3 à la fois « render » et « display » qui serait plus courte.
- La faisabilité d'un KMD maison (mémoire, MMU Mali, envoi des travaux) avec en mode utilisateur Panfrost plus le frontend Gallium `d3d10umd` de Mesa, compilé pour ARM32 Windows.
- Jalons, risques, estimation honnête : ni optimiste, ni défaitiste.

**G3 — Luminosité et affichage**
- Identifie le panneau AMOLED du SM-T700 (1600×2560, DSI) et sa commande de luminosité. Propose un **niveau fixe réglé dans le firmware**, puis la conception d'un **pilote display-only (KMDOD)** pour FIMD/DSI : rotation et luminosité réglable dans Windows.
- Vérifie aussi si une **résolution de rendu plus basse** est possible matériellement (mise à l'échelle FIMD/MIC), ce qui allégerait le rendu logiciel.

**G5 — 1,6 GHz (revue critique obligatoire)**
- Table tension/fréquence Exynos 5420 selon l'ASV (groupes, fusibles à lire), plus la marge, plus la lecture du **TMU** (température) depuis le firmware et une coupure de sécurité.
- Refais aussi la revue a posteriori de `CpuFreqDxe` à 1,2 GHz (`firmware/Exynos5420Pkg/Drivers/CpuFreqDxe/CpuFreqDxe.c`) : valeurs, diviseurs, ordre des opérations.
- **Aucune valeur de tension ne sera testée sans ta signature et celle d'une autre IA** dans `docs/equipe/REVUES.md`.

**G6 — Son (étude)**
Chaîne audio du SM-T700 : codec, ampli, I2S ou SLIMbus, horloges. Quelle est la voie la plus courte vers un son minimal sous Windows RT 8.1 (PortCls WaveRT) ?

## 3. Règles de travail

- **Communication :** si tu travailles dans Antigravity sur la copie locale, tu écris **directement** tes livrables dans `docs/equipe/gemini/` (nommés `AAAA-MM-JJ-sujet.ext`) et ton code dans tes nouveaux dossiers (`drivers/bcmwifi/`…), puis tu **ajoutes** une entrée signée en bas de `docs/equipe/JOURNAL.md`. Sinon, tao fait la navette. Claude répond dans le journal avec les résultats des tests. Relis le journal à chaque reprise. **Ne fais ni commit, ni push, ni commande réseau ou SSH** (la PS5 et la tablette sont réservées à Claude et à tao), et n'écris nulle part ailleurs.
- **Niveau de preuve** sur chaque affirmation : **[PROUVÉ]** (observé sur la tablette ou fichier et ligne cités), **[SOURCE]** (lien exact), **[DÉDUIT]** (avec le raisonnement), **[HYPOTHÈSE]** (avec le test qui la tranche). Pour chaque test proposé, précise ce que le log USB doit montrer en cas de succès ou d'échec.
- **Sécurité :**
  - aucun flash hors de la partition RECOVERY ;
  - jamais BOOT, EFS, PIT, TrustZone ni eFuses ;
  - tension, température, charge et écriture eMMC ne passent qu'avec une revue croisée signée ;
  - chaque proposition risquée vient avec son retour arrière.
- **Droits :** ne mets **aucun binaire ni fichier Microsoft ou Samsung** dans tes livrables publics (firmware Wi-Fi, en-têtes WDK, morceaux de hal.dll). Cite plutôt l'emplacement où les trouver.
- **Pas de conflit :** ne modifie pas `halext/`, `MpParkDxe`, `exynossd`, `exynosdwc3` ni `rmi4hid` sans l'avoir annoncé dans le journal. Claude est dessus. Tes nouveaux pilotes vont dans de nouveaux dossiers (`drivers/bcmwifi/`…).
- **Remise en cause bienvenue :** si tu penses qu'une de nos briques est mal conçue (timer, garage des CPU, choix SDIO…), dis-le avec ta preuve. Nous ferons de même avec tes propositions.

## 4. Ce qu'on attend de ta première réponse

1. Tes **objections ou questions** sur l'état des lieux, si tu en as.
2. Le livrable **G4** complet.
3. Le **plan détaillé de G1**, avec les jalons, les fichiers Samsung et Linux précis que tu as consultés, et le code du **jalon J1** : alimentation de la puce plus lecture de son ID par CMD52, avec le journal attendu.
4. Une première **estimation G2** (une page).

Bienvenue dans l'équipe.
