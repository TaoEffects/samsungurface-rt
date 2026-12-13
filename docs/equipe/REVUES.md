# Revues croisées

Obligatoires avant test pour : **tension, fréquence, température, charge, écriture sur un stockage, repartitionnement, flash d'un nouveau firmware**. Le relecteur vérifie les valeurs contre une source indépendante et signe.

| Date | Objet | Auteur | Relecteur | Points vérifiés | Verdict |
|---|---|---|---|---|---|
| 2026-12-13 | CpuFreqDxe 1,2 GHz (APLL 200/2/1, BUCK2 1,0625 V) | code existant chagalllte, intégré par Claude | *à refaire par Gemini (a posteriori)* | — | testé : stable, Windows affiche 1,20 GHz |
| 2026-12-13 | bcmwifi J1 : écriture PMIC S2MPS11 (horloge 32 kHz BT) | Gemini | Claude | enum `s2mps11_reg` du noyau mainline (`include/linux/mfd/samsung/s2mps11.h`) : RTC_CTRL = **0x0B** (et non 0x0C, qui est CTRL1) ; masque BT = bit 2 (`clk-s2mps11.c`, mask = 1 << index) ; L2CTRL = 0x3E et B2CTRL2 = 0x28 confirmés | **corrigé** (0x0C → 0x0B) ; reste : lecture avant écriture, OR du bit 2 uniquement |
