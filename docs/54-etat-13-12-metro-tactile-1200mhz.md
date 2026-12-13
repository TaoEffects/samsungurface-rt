# 54 — État au 13/12/2026 : Metro, tactile, bouton Home, 1,2 GHz

Session du 12 au 13/12/2026 (tao + Claude). Carte microSD GPT (ESP + MSR + NTFS), firmware **v6F** sur RECOVERY.

## Ce qui marche maintenant

- **Démarrage direct** (firmware v6, tâche E de Codex) : S-Boot → UEFI → `bootarm.efi` sans étape DiagSeq ni bouton. DiagSeq ne se lance que si Vol+ est maintenu quand l'UEFI prend la main.
- **Tactile** (`rmi4hid`, Synaptics S5707 sur I2C0 0x20, ATTN GPX1(6)) : 10 points, précis, glisser OK. Utilisable dans le menu de démarrage Metro de Windows.
- **Interface Metro, écran Démarrer, Office RT, Panneau de configuration.**
- **Bouton Home** (`exynosbtn`, nouveau) : touche Windows.
- **Processeur à 1,2 GHz** (Gestionnaire des tâches) au lieu de 800 MHz : `CpuFreqDxe`, déjà présent dans la version complète chagalllte, ajouté au firmware allégé (`chagallmin`). BUCK2 S2MPS11 à 1,0625 V avant la montée d'APLL (200/2/1), garde-fous : reste à 800 MHz si le PMIC ne répond pas.
- **Arrêt complet propre** : les pilotes SD et USB ne plantent plus à l'arrêt (`patches/01`, `02`).

## Ce qui ne marche pas encore

| Sujet | État |
|---|---|
| Redémarrage | bloque après le vidage des écritures (`exynossd: fence 0x07`). Le reset final n'a pas lieu. Piste : ResetSystem runtime du firmware. |
| 4 cœurs | `MpParkDxe` démarre et gare les cœurs 1-3 (protocole de garage ARM v1). Annoncés à Windows (v6G, `PUBLISH_PARKED_CPUS=1`), Windows démarre puis se fige environ une minute après les pilotes, et redémarre. Hypothèse : les cœurs secondaires n'ont pas de tick, car `halextvirt` enregistre un timer global (caps 0x230). Il faut un timer par processeur (0x10000), qui provoquait un bugcheck 0x5C/0x8000 à l'initialisation (doc 48). |
| Vol+/Vol− | rapports HID Consumer envoyés, aucun effet visible : aucun périphérique audio. |
| Power | rapport System Power Down ; action réglée sur « ne rien faire » tant que la veille et le redémarrage ne marchent pas. |
| GPU, son, Wi-Fi, capteurs, OTG, rotation | non commencés. |

## Pièges trouvés pendant cette session

1. **`HKLM\SYSTEM\Setup\OOBEInProgress=1`** est resté après notre contournement `Setup\CmdLine`. Windows ouvrait alors chaque session avec un **profil temporaire** (aucun `C:\Users\<compte>`, `ProfileList` vide). Metro, le clavier tactile et certains panneaux échouaient avec `CO_E_RUNAS_LOGONFAILURE` (0x8000401A, « The server process could not be started because the configured identity is incorrect »). Correction hors ligne dans WinRE : `OOBEInProgress=0`, `SetupPhase=0` (kit v15). Le premier démarrage suivant crée le profil (« Installing your apps » pendant longtemps sur un seul cœur), et Metro fonctionne ensuite.
2. **Après un arrêt brutal, Linux lit un état périmé du volume NTFS et des ruches** (journaux NTFS et `.LOG1/.LOG2` non rejoués). Pour connaître l'état réel, lire depuis WinRE, qui rejoue les journaux.
3. **WinRE n'a ni `findstr`, ni `certutil`, ni WMI.** Un `for /f` sur `dism … | findstr` bloque indéfiniment. Il faut parser la sortie en pur cmd (kit v13).
4. **Interruptions tactiles** : le gel du 12/12 au soir ne venait pas du tactile (seulement 5 interruptions normales). Le garde anti-tempête (`patches/05`) reste en place.

## Kits WinRE de la session (`winre-kit/`)

| Kit | Rôle |
|---|---|
| v13 | `rmi4probe` → `rmi4hid` (patch 04), sans `findstr`, test du redémarrage. |
| v14 | Remplacement du fichier `rmi4hid.sys` (patch 05 : journal et frein des IRQ). |
| v15 | Diagnostic Metro (profils, journaux hors ligne) et sortie de l'OOBE ; mise en veille de l'écran désactivée. |
| v16 | Pilote `exynosbtn`, action du bouton Power, mesures. |

Chaque kit passe par un démarrage unique sur WinRE (`bootsequence` du `{bootmgr}` vers `{7619dcc9-fafe-11d9-b411-000476eba25f}`), puis un script `Setup\CmdLine` lancé avant l'ouverture de session qui envoie ses rapports par le log USB.
