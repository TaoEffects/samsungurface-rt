# 55 — Banc de test à distance (13/12/2026)

But : développer sans toucher la tablette. Tout passe par le câble USB entre la tablette et la PS5 (Linux), via le canal de debug du pilote `exynosdwc3` (VID:PID 1209:0001).

## Ce qui est disponible

| Côté | Fonction | Outil |
|---|---|---|
| Windows | Flux de log de tous nos pilotes (anneau OS 0x9E090000) | `usblog.py` → `~/logusb/boot-*.log` |
| Windows | `PING` (vivacité), `READ` (4 Kio, adresse physique), `WRITE32`, `RESET` (redémarrage par le firmware) | `usbdbg.py` |
| Windows | **Commandes** : `USBDBG_CMDPUT` (5) dépose un texte, `agent.exe` le lit sur `\\.\UsbLog`, l'exécute (`cmd /c`, 120 s maximum) et renvoie la sortie entre `@@BEGIN n` et `@@END n rc=…` | `bench.py run "…"` |
| Windows | **Envoi de fichiers** : `@new <chemin>` puis `@put <chemin> <hex>` (environ 1 Ko/s) | `bench.py put local C:\chemin` |
| Windows | État : PONG, fréquence A15 (APLL_CON0), températures TMU cpu0-3/gpu | `bench.py status` |
| Windows | Capture d'écran : framebuffer 0x67000000 (1600×2560 BGRA) → PNG, remis en paysage | `bench.py shot` (1,6 s) |
| Windows | Surveillance : vivacité, alertes de température (≥ 85 °C), sauvegarde du log en cas de blocage | `bench.py watch` |
| UEFI | Les mêmes commandes, plus les fichiers FAT (`push`/`pull`) et `reboot normal\|download\|recovery` | `usbdbg.py` |

## Pièges

- **Windows RT refuse les exécutables non signés** (« The system cannot execute the specified program », code 9020). Il faut signer avec le certificat de test (`osslsigncode`).
- Une tâche planifiée créée par `schtasks /create /sc onstart` **ne démarre pas sur batterie** (état « Queued »). Il faut une définition XML avec `DisallowStartIfOnBatteries=false` et `ExecutionTimeLimit=PT0S`.
- `bench.py` est lancé avec `sudo` (accès libusb) : les chemins doivent être absolus (`~` = /root).
- Le capteur TMU est éteint par défaut. `bench.py` active uniquement CORE_EN (bit 0), sans la coupure thermique (bit 12).

## Cycle de développement d'un pilote

1. Compilation sur le Mac (`build-driver.sh`), signature de test.
2. `bench.py put` vers `C:\diag\…`, puis `bench.py run` pour renommer l'ancien .sys dans System32\drivers et copier le nouveau.
3. `bench.py run "shutdown /r /t 3 /f"`, puis lecture du log USB du démarrage suivant.
4. En cas d'échec au démarrage : kit WinRE (carte sur la PS5) pour restaurer.

Les changements de classe de pilote (par exemple System → Net) se font hors ligne par DISM dans un kit WinRE.

## Règles inchangées

Flash du firmware (RECOVERY seulement), partitions, tensions, températures et charge : validation explicite de tao.
