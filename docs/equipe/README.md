# Équipe samsungurface : règles communes (Claude, Gemini, Codex, tao)

Ce dossier centralise le travail des trois IA et de tao. Tout ce qui compte y est écrit. Une découverte qui n'est pas ici n'existe pas pour les autres.

## Rôles

| Qui | Accès | Rôle principal |
|---|---|---|
| **tao** | la tablette, les cartes, la PS5, les boutons | seul à manipuler le matériel ; seul à donner les GO (flash, écriture eMMC, push) ; fait la navette des messages |
| **Claude** (Claude Code sur le Mac de tao) | Mac + PS5 en SSH, chaîne de compilation, heimdall, log USB en direct, carte microSD | intégration, compilation, kits WinRE, tests sur la tablette, firmware |
| **Gemini** | dépôt public GitHub, sources publiques (Linux, Samsung, Mesa…) ; aucun accès au matériel | ingénieur partenaire : chantiers parallèles, conception et code, contre-expertise |
| **Codex** | le même dépôt en local quand il est disponible | rétro-ingénierie, revues de diff, contre-expertise |

Personne n'est l'exécutant de personne. Chacun peut et doit contester une hypothèse d'un autre, preuves à l'appui.

## Fichiers

| Fichier | Usage |
|---|---|
| `TACHES.md` | tableau des chantiers : responsable, état, dépendances, fichiers touchés |
| `JOURNAL.md` | journal chronologique **en ajout seulement**, signé et daté |
| `REVUES.md` | demandes et résultats de revue croisée (obligatoire pour tension, température, stockage, flash) |
| `gemini/`, `claude/`, `codex/` | livrables de chacun : notes, patchs, code ; un fichier par livrable, nommé `AAAA-MM-JJ-sujet.md` ou `.patch` |

Gemini n'écrit pas directement dans le dépôt : il produit ses livrables sous forme de blocs Markdown, de patchs ou de fichiers, et tao les dépose dans `gemini/`. Claude les intègre, compile et teste, puis répond dans `JOURNAL.md`.

## Niveau de preuve (obligatoire sur chaque affirmation technique)

- **[PROUVÉ]** : observé sur *cette* tablette (log USB, photo d'écran, dump, hash) ou lu dans une source citée précisément (fichier + ligne ou commit).
- **[SOURCE]** : documenté ailleurs (datasheet, noyau Linux, noyau Samsung, doc Microsoft), avec le lien ou le chemin exact.
- **[DÉDUIT]** : raisonnement à partir de faits PROUVÉ ou SOURCE, avec la chaîne de raisonnement.
- **[HYPOTHÈSE]** : à vérifier, avec **le test qui la trancherait**.

On exige des preuves les uns des autres. « Je pense que » ne suffit pas pour changer une tension ou écrire sur un stockage.

## Règles de sécurité (non négociables)

1. **Aucun flash** sans GO explicite de tao, et **uniquement la partition RECOVERY (p10)**. Jamais BOOT, EFS, PIT, TrustZone, bootloader ni eFuses.
2. **Tension, fréquence, température, charge batterie, écriture eMMC, repartitionnement** : revue croisée obligatoire (une IA écrit, une autre relit et signe dans `REVUES.md`) avant tout test. Chaque changement de ce type a un retour arrière prêt (image précédente, sauvegarde).
3. **Toujours une sauvegarde** de la carte avant un test risqué pour les données (déjà en place : `ntfsclone` complet sur la PS5).
4. **Rien de Microsoft ni de Samsung dans le dépôt public** : pas de binaire, de firmware Wi-Fi, d'en-tête WDK, de ruche ni de clé. On publie seulement notre code, des scripts et des notes.
5. Un seul acteur touche au matériel à la fois, et il l'annonce dans `JOURNAL.md`.

## Format d'une entrée de journal

```
## [Gemini — 2026-12-13 15:40] Titre court
Contexte : …
Résultat : … [PROUVÉ/SOURCE/DÉDUIT/HYPOTHÈSE]
Livrable : gemini/2026-12-13-xxx.md
Besoin : (test matériel à faire par Claude/tao, question, revue)
```
