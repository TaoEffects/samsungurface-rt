#!/usr/bin/env bash
# ps5-prep-gpt-sd.sh — prépare une 2e microSD en GPT pour le test BCD (doc 49 §9.A)
#
#   ESP FAT32 ${ESP_MIB:-512} Mio (EF00, label RT81KIT) + MSR 16 Mio (0C01) + NTFS (0700, WindowsRT)
#   ESP remplie depuis une FAT source (carte actuelle ou image), puis :
#     sources/boot.wim  <- ~/stage4/boot-v7.wim  (kit diag BCD en lecture seule)
#     EFI/Microsoft/Boot/BCD <- ~/stage4/BCD.winre ({bootmgr} sans device, WinRE ramdisk, testsigning)
#
# Usage (sur la PS5) :
#   sudo bash ps5-prep-gpt-sd.sh /dev/sdX <dossier_FAT_source>          # preflight, n'écrit rien
#   sudo bash ps5-prep-gpt-sd.sh /dev/sdX <dossier_FAT_source> --go     # écrit
#
# Garde-fous : refuse le disque qui porte / ou /boot, tout disque monté, tout disque
# non amovible/non USB, et toute taille hors 7..260 Gio. NE PAS se fier au nom sdX
# (le 12/12/2026, /dev/sdb était le disque système de la PS5).
set -euo pipefail

DEV="${1:-}"; SRC="${2:-}"; GO="${3:-}"
WIM="${WIM:-$HOME/stage4/boot-v7.wim}"
BCD="${BCD:-$HOME/stage4/BCD.winre}"
ESP_MIB="${ESP_MIB:-512}"   # kit ≈ 238 Mo + exports DiagSeq

die() { echo "REFUS : $*" >&2; exit 1; }

[[ -b "$DEV" ]] || die "périphérique bloc absent : '$DEV'"
[[ "$DEV" =~ ^/dev/(sd[a-z]+|mmcblk[0-9]+)$ ]] || die "donner le disque entier (/dev/sdX ou /dev/mmcblkN)"
[[ -d "$SRC" && -f "$SRC/EFI/Microsoft/Boot/bootarm.efi" ]] || die "FAT source invalide (pas de EFI/Microsoft/Boot/bootarm.efi) : '$SRC'"
[[ -f "$WIM" ]] || die "boot.wim introuvable : $WIM"
[[ -f "$BCD" ]] || die "BCD introuvable : $BCD"
[[ $EUID -eq 0 ]] || die "lancer avec sudo"

NAME=$(basename "$DEV")
for m in / /boot /boot/efi /home; do
  src=$(findmnt -n -o SOURCE "$m" 2>/dev/null || true)
  [[ -n "$src" ]] || continue
  pk=$(lsblk -n -o PKNAME "$src" 2>/dev/null | head -1)
  [[ "$pk" != "$NAME" ]] || die "$DEV porte $m (disque système !)"
done
if lsblk -n -o MOUNTPOINTS "$DEV" | grep -q '[^[:space:]]'; then
  die "$DEV a des partitions montées : démonter d'abord"
fi
RM=$(cat "/sys/block/$NAME/removable" 2>/dev/null || echo 0)
TR=$(lsblk -d -n -o TRAN "$DEV" 2>/dev/null || true)
[[ "$RM" == 1 || "$TR" == usb || "$NAME" == mmcblk* ]] || die "$DEV n'est ni amovible ni USB (removable=$RM tran=$TR)"
BYTES=$(blockdev --getsize64 "$DEV")
GIB=$(( BYTES / 1073741824 ))
(( GIB >= 7 && GIB <= 260 )) || die "taille hors plage : ${GIB} Gio"

echo "=== Cible"
lsblk -o NAME,SIZE,TYPE,FSTYPE,LABEL,PTTYPE,TRAN,MODEL "$DEV"
echo "Signature MBR actuelle : $(dd if="$DEV" bs=1 skip=440 count=4 2>/dev/null | od -An -tx4 | tr -d ' ')"
echo "  (d16b51a8 = carte Windows RT actuelle : à NE PAS utiliser pour ce test)"
echo "=== Source : $SRC ($(du -sh --exclude='DJ_*' "$SRC" | cut -f1))"
echo "=== boot.wim : $WIM ($(sha256sum "$WIM" | cut -c1-16)…)"
echo "=== BCD      : $BCD ($(sha256sum "$BCD" | cut -c1-16)…)"
SIG=$(dd if="$DEV" bs=1 skip=440 count=4 2>/dev/null | od -An -tx4 | tr -d ' ')
[[ "$SIG" != d16b51a8 ]] || die "c'est la carte Windows RT actuelle (sig d16b51a8)"

if [[ "$GO" != "--go" ]]; then
  echo; echo "PREFLIGHT OK — rien n'a été écrit. Relancer avec --go pour effacer $DEV."
  exit 0
fi

echo "=== Partitionnement GPT de $DEV"
wipefs -a "$DEV"
# sfdisk (util-linux) : sgdisk n'est pas installé sur la PS5
sfdisk --wipe always --label gpt "$DEV" <<EOT
label: gpt
first-lba: 2048
start=2048, size=${ESP_MIB}MiB, type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B, name="EFI system partition"
size=16MiB, type=E3C9E316-0B5C-4DB8-817D-F92DF00215AE, name="Microsoft reserved partition"
type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7, name="WindowsRT"
EOT
partprobe "$DEV"; udevadm settle
P() { [[ "$NAME" == mmcblk* ]] && echo "${DEV}p$1" || echo "${DEV}$1"; }
mkfs.vfat -F 32 -n RT81KIT "$(P 1)"
mkfs.ntfs -Q -L WindowsRT "$(P 3)"

MNT=$(mktemp -d)
trap 'umount "$MNT" 2>/dev/null || true; rmdir "$MNT"' EXIT
mount "$(P 1)" "$MNT"
echo "=== Copie de la FAT (sans DJ_*.BIN)"
(cd "$SRC" && find . -mindepth 1 \( -name 'DJ_*' -o -iname '*.BIN' -o -name 'System Volume Information' -o -name 'BCD.*' -o -name 'BCD.LOG*' \) -prune -o -print0 \
   | cpio -0 -pdm --quiet "$MNT")
mkdir -p "$MNT/sources" "$MNT/EFI/Microsoft/Boot"
cp "$WIM" "$MNT/sources/boot.wim"
cp "$BCD" "$MNT/EFI/Microsoft/Boot/BCD"
sync
echo "=== Vérification"
for f in EFI/Microsoft/Boot/bootarm.efi EFI/Boot/bootarm.efi EFI/Microsoft/Boot/BCD boot/boot.sdi sources/boot.wim; do
  if [[ -f "$MNT/$f" ]]; then echo "  OK  $f"; else echo "  MANQUE  $f"; fi
done
cmp "$WIM" "$MNT/sources/boot.wim" && cmp "$BCD" "$MNT/EFI/Microsoft/Boot/BCD" && echo "  boot.wim et BCD identiques aux sources"
df -h "$MNT" | tail -1
sfdisk -l "$DEV"
echo "TERMINÉ — carte GPT prête pour le run WinRE v7."
