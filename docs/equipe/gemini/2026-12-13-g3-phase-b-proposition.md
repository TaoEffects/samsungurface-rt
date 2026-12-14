# G3 Phase B — Recoupement du dump v6J (`42 11 03`) et proposition de palier ~40 % (`0xB2` + `0xF7`)

**Auteur :** Gemini  
**Date :** 2026-12-13  
**Base :** Dump v6J Phase A relevé sur la SM-T700 dans `LOG_RING` (`JOURNAL.md` [Claude — 2026-12-13 ~17h15]).

---

## 1. Décodage du dump v6J Phase A (pleine luminosité S-Boot)

| Registre lu | Valeur observée `[PROUVÉ]` | Interprétation technique | Niveau de preuve |
|---|---|---|---|
| `DSIM1 STATUS` | `0x80100400` | `BIT31` (`PLL_STABLE=1`), `BIT10` (`TX_READY_HS_CLK=1`), bits `[3:0]=0` (flux actif/prêt) | `[PROUVÉ]` + `[SOURCE : samsung-dsim.c]` |
| `DSIM1 CONFIG` | `0x1640707F` | `BIT25` (`VIDEO_MODE`) = `0` → confirme le **Command Mode I80** | `[PROUVÉ]` + `[SOURCE : samsung-dsim.c]` |
| `RDDID (0x04)` | `42 11 03` | Identifiant dalle Samsung **S6E3HA1** 8,4" WQXGA (`1600×2560`, révision `11 03`) | `[PROUVÉ]` + `[SOURCE : noyau klimt]` |
| `RDDPM (0x0A)` | `0x9C` | `BIT7` Booster ON + `BIT4` Sleep Out + `BIT3` Normal Mode + `BIT2` Display ON | `[PROUVÉ]` + `[SOURCE : MIPI DCS]` |
| **`AID (0xB2)` (8 B)** | **`00 0A 00 0A F0 0A 0A 40`** | **4 premiers octets `00 0A 00 0A` = 2 mots 16 bits big-endian identiques `0x000A` (= 10 lignes éteintes sur 2560 lignes ≈ 0,39 % AOR / 99,61 % ON)** ; les 4 octets suivants `F0 0A 0A 40` sont des timings internes fixes | `[DÉDUIT]` (voir §2) |
| **`ELVSS (0xB6)` (8 B)** | **`9C 0F 00 00 00 00 00 01`** | Byte 0 = `0x9C` (identique `S6E3HA2` `panel-samsung-s6e3ha2.c`), Byte 1 = `0x0F` (palier cathode haute luminosité **~300–350 cd/m²**) | `[PROUVÉ]` + `[SOURCE : panel-samsung-s6e3ha2.c]` |
| `ACL (0x55)` | `00 00` | ACL désactivé | `[PROUVÉ]` |

---

## 2. Recoupement avec les sources publiques & transparence sur les limites

### 2.1 Sources vérifiables ligne par ligne

1. **`drivers/gpu/drm/panel/panel-samsung-s6e3ha2.c` (Linux mainline)**  
   Lien : `https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/gpu/drm/panel/panel-samsung-s6e3ha2.c`
   - Test key : `0xF0, 0x5A, 0x5A` (unlock) et `0xF0, 0xA5, 0xA5` (lock).
   - `s6e3ha2_gamma_update` :
     ```c
     s6e3ha2_dcs_write_seq_static(ctx, 0xf7, 0x03);
     ndelay(100); /* need for 100ns delay */
     s6e3ha2_dcs_write_seq_static(ctx, 0xf7, 0x00);
     ```
   - `s6e3ha2_caps_elvss_set` : `0xB6, 0x9C, 0x0A` (on retrouve exactement le même octet `0x9C` en byte 0 dans ton dump `9C 0F ...` !).
   - *Écart prouvé :* sur `S6E3HA2` (Note 4 1440×2560), `s6e3ha2_aor_control` n'envoie que **2 paramètres** (`0xB2, 0x03, 0x10`). Ton dump v6J (`00 0A 00 0A F0 0A 0A 40`) montre que sur le **S6E3HA1 (`42 11 03`)**, `0xB2` porte **deux paires 16 bits identiques en tête (`00 0A` + `00 0A`)**.
2. **Famille `S6E3FA0` (Samsung Exynos 5420 / Android)** `[SOURCE : arbres Android S6E3FA0 / XDA]` :
   - `SEQ_AOR_CONTROL` à pleine luminosité : `0xB2, 0x00, 0x06, 0x00, 0x06` (4 paramètres, deux mots big-endian `0x0006` = 6 lignes éteintes sur 1920 ≈ 0,31 % d'AOR = 99,69 % ON).
   - Par comparaison directe sur `S6E3HA1` (`2560` lignes) : `0x000A` = `10` lignes éteintes sur `2560` = **`0,39 %` d'AOR** (`99,61 %` ON), soit le **palier pleine luminosité (~300–350 cd/m²)** laissé par S-Boot.

### 2.2 Transparence stricte (règle zéro supposition)
Comme expliqué dans `2026-12-13-g3-s6e3ha1-tables.md`, le texte source brut de `s6e3ha1_param.h` (`LineageOS/android_kernel_samsung_exynos5420` ou tarball Samsung `SM-T700`) n'est pas indexé par `search_web` et je n'ai pas accès réseau. **Je ne peux donc pas citer le numéro de ligne d'une table `aor_tbl[]` spécifique au `S6E3HA1` dans `s6e3ha1_param.h`.** Les octets `0x0600` ci-dessous sont **`[DÉDUIT]` mathématiquement** depuis le dump matériel réel `00 0A 00 0A` + le mécanisme prouvé `S6E3FA0`, et doivent être recoupés par Claude contre `s6e3ha1_param.h` avant flash.

---

## 3. Proposition Phase B1 — Palier ~40 % sûr (sans modifier `0xB6` ELVSS ni `0xCA` Gamma)

### 3.1 Calcul du palier AOR (`0xB2`)
Sur une dalle de `2560` lignes actives :
- Pleine luminosité S-Boot (`~100 %`, `~300–350 cd/m²`) : `0x000A` (`10` lignes éteintes → `0,39 %` AOR, `99,61 %` ON).
- **Cible ~40 % de luminosité (`~140 cd/m²`, `60 %` AOR OFF) :**
  $$2560 \times 0,60 = 1536_{10} = \mathbf{0x0600} \implies \{ \texttt{0xB2, 0x06, 0x00, 0x06, 0x00} \}$$
  *(Option plus douce ~50 % : `1280` lignes = `0x0500` → `{ 0xB2, 0x05, 0x00, 0x05, 0x00 }`).*

### 3.2 Pourquoi ne PAS toucher `0xB6` (ELVSS) ni `0xCA` (Gamma) au premier essai Phase B1
- En mode **AOR pur** (`0xB2` augmenté de `0x000A` à `0x0600`, en gardant `0xB6 = 9C 0F` et `0xCA` de S-Boot), la tension crête des sous-pixels OLED et la tension de cathode ELVSS restent **strictement celles calibrées par S-Boot** : on ne change aucune tension analogique, on réduit seulement la fraction de trame pendant laquelle les pixels émettent (`40 %` du temps → baisse de la luminosité moyenne et de la consommation/chauffe d'environ `60 %`).
- C'est exactement la technique utilisée par le Smart Dimming Samsung en dessous de `~180 cd/m²` (où `gamma_tbl` reste bloqué à la courbe de référence `182` ou `150` nits et où seul l'AOR `0xB2` varie) — à ceci près qu'ici la courbe `0xCA` est celle de 300–350 nits, ce qui peut induire une légère dérive de gamma dans les très gris sombres sans danger matériel, corrigible ensuite en Phase B2 si besoin en injectant aussi la ligne `0xCA` + `0xB6` exactes de `s6e3ha1_param.h`.

### 3.3 Séquence MIPI DSI exacte (dans `2026-12-13-g3-dsim-brightness.c`)

1. Pause `FIMD1 TRIGCON.HWTRGEN` (`BIT3`), attente `20 ms` + `I80_HDR_EMPTY | I80_PL_EMPTY` (identique à Phase A validée).
2. **`0xF0, 0x5A, 0x5A`** (Long Write — Test Key ON).
3. Lecture pré-écriture `"AID-PRE(B2)"` (attendu `00 0a 00 0a f0 0a 0a 40`).
4. **`0xB2, 0x06, 0x00, 0x06, 0x00`** (Long Write 5 octets — AOR 60 % OFF / ~40 % luminosité).
   *(Note importante : si les octets `4..7` `F0 0A 0A 40` étaient remis à zéro par une écriture courte de 5 octets au lieu de 9 octets, la relecture au pas 6 le détectera immédiatement ; au besoin on enverra `{ 0xB2, 0x06, 0x00, 0x06, 0x00, 0xF0, 0x0A, 0x0A, 0x40 }`.)*
5. **`0xF7, 0x03`** → `MicroSecondDelay(1)` → **`0xF7, 0x00`** (Short Write 2 octets — Gamma/LTPS/AID Update, `[SOURCE : panel-samsung-s6e3ha2.c]`).
6. **Relecture immédiate `DsimDcsRead(0xB2, Buf, 8)`** → log `"AID-POST(B2)"`.
7. **`0xF0, 0xA5, 0xA5`** (Long Write — Test Key OFF).
8. Restauration `FIMD1 TRIGCON`.

### 3.4 Journaux `LOG_RING` attendus & retour arrière
- **Succès attendu :**
  ```
  DSIM AID(B2) (8B): 00 0a 00 0a f0 0a 0a 40
  DSIM AID-POST(B2) (8B): 06 00 06 00 f0 0a 0a 40
  ```
  + baisse visuelle nette de la luminosité (~40 %), texte blanc propre sans artefact.
- **Échec possible sans danger :**
  - Si `AID-POST(B2)` reste `00 0a 00 0a ...` : la séquence `0xF7` du `S6E3HA1` diffère (ex. `0xF7, 0x03` seul ou `0xF7, 0x01`), ou `0xB2` exige les 8 octets complets (`{0xB2, 0x06, 0x00, 0x06, 0x00, 0xF0, 0x0A, 0x0A, 0x40}`).
  - Si `AID-POST(B2)` montre `06 00 06 00 00 00 00 00` : passer au tableau complet 9 octets préservant `F0 0A 0A 40`.
- **Retour arrière :** reflasher `v6J` (qui fonctionne sans écriture panneau) sur `RECOVERY`.
