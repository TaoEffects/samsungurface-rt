# Tableau des chantiers (13/12/2026)

États : `à faire` · `en cours` · `revue` · `test matériel` · `fait` · `bloqué`.
« Fichiers » = zone de code touchée ; deux chantiers ne touchent jamais les mêmes fichiers en même temps.

| # | Chantier | Responsable | Relecteur | État | Fichiers | Dépend de |
|---|---|---|---|---|---|---|
| C1 | **Redémarrage** : le reset final ne se produit pas après `exynossd: fence 0x07` (ResetSystem runtime UEFI ?) | Claude | Gemini | à faire | `firmware/…/ResetSystemLib*`, `DiagTraceDxe` (hook Reset) | — |
| C2 | **4 cœurs A15** : timer par processeur dans `halextvirt` (bugcheck 0x5C/0x8000 si cap 0x10000 à l'init), puis v6G | Claude | **Gemini (contre-expertise G4)** | en cours | `halext/halextvirt/*`, `MpParkDxe.c` | — |
| G1 | **Wi-Fi BCM4354 (SDIO)** : conception + code d'un pilote Windows RT (KMDF) : alimentation, SDIO sur dw_mmc1, chargement firmware/NVRAM, protocole brcmfmac (SDPCM/BCDC), miniport NDIS 6.30 station | **Gemini** | Claude | à faire | `drivers/bcmwifi/*` (nouveau) | — |
| G2 | **GPU Mali-T628** : étude de faisabilité chiffrée WDDM 1.3 (KMD noyau + Panfrost/Mesa `d3d10umd`), jalons minimaux, ce qu'exige DWM sous 8.1 | **Gemini** | Claude/Codex | à faire | `docs/equipe/gemini/` seulement | — |
| G3 | **Luminosité + affichage** : commandes du panneau AMOLED (DSI) pour un niveau fixe dans le firmware, puis conception d'un pilote display-only (KMDOD) : rotation, luminosité | **Gemini** | Claude | à faire | `docs/equipe/gemini/`, plus tard `drivers/exyfimd/*` | — |
| G4 | **Contre-expertise SMP** : options pour donner un tick aux CPU 1-3 sous Windows 8.1 ARM (timer par processeur différé, MCT local, autre) | **Gemini** | Claude | à faire | `docs/equipe/gemini/` | — |
| G5 | **1,6 GHz** : table tension/fréquence Exynos 5420 (ASV), surveillance thermique (TMU) côté firmware ; proposition chiffrée | **Gemini** | **Claude + Codex (obligatoire)** | à faire | `firmware/…/CpuFreqDxe/*` (après revue) | — |
| G6 | **Son** : chaîne audio SM-T700 (codec, I2S/SLIMbus, ampli), faisabilité d'un pilote PortCls/AVStream minimal | Gemini | Claude | à faire | `docs/equipe/gemini/` | — |
| R1 | **RE hal.dll 9600 : horloge des CPU secondaires**, timer par processeur depuis une extension (support de C2) | **Codex** | Claude/Gemini | en cours | `docs/equipe/codex/` | — |
| C3 | **OTG / USB hôte** (dongle Ethernet ou Wi-Fi USB) : MAX77888 MUIC + VBUS, xHCI PNP0D10 | Claude | Gemini | à faire | `firmware/AcpiTables/Dsdt.asl`, pilote MUIC | C1 |
| C4 | **Installation sur l'eMMC** (sans toucher bootloader/EFS/PIT/RECOVERY) | Claude | **Gemini (obligatoire, stockage)** | à faire | scripts + `drivers/exynosemmc` | sauvegarde complète |
| C5 | Petits correctifs : `exynosbtn` (journal), `cpuspeed.exe` ne se lance pas, action Power | Claude | — | à faire | `drivers/exynosbtn`, `tools/cpuspeed` | — |
| C6 | **Tactile : le 2e doigt part toujours en bas à droite** (tablette en portrait). Probablement l'analyse des enregistrements F12 pour les contacts au-delà du premier (pas, type d'objet ou bornage X/Y) | Claude | Gemini | à faire (non urgent, tao) | `drivers/rmi4hid` | — |
| C7 | **Banc de test** : `bench.py` (status/shot/run/watch), `agent.exe`, canal de commandes dans exynosdwc3 (kit v22) | Claude | Gemini/Codex | test matériel | `drivers/exynosdwc3`, `tools/agent`, PS5 `usbtools/bench.py` | — |
