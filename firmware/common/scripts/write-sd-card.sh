#!/bin/bash
# Write an image to an SD card (FLOW=demo|rootfs make write). The whole card is overwritten after a question.
#
#   write-sd-card.sh <image> </dev/sdX or /dev/mmcblkN>
#
# The card must be removable (or USB/MMC) and must not be mounted.
set -euo pipefail
img=${1:?usage: write-sd-card.sh <image> <card>}
dev=${2:-}

[ -n "$dev" ] || { echo "ERROR: SDCARD is not set, for example SDCARD=/dev/sdX (see lsblk)" >&2; exit 1; }
[ -f "$img" ] || { echo "ERROR: $img not found, run make image first" >&2; exit 1; }
[ -b "$dev" ] || { echo "ERROR: $dev is not a block device" >&2; exit 1; }
[ "$(lsblk -dno TYPE "$dev")" = disk ] || { echo "ERROR: $dev is not a whole card" >&2; exit 1; }
rm=$(lsblk -dno RM "$dev" | tr -d ' ')
tran=$(lsblk -dno TRAN "$dev" | tr -d ' ')
case "$rm/$tran/$dev" in
    1/*|*/usb/*|*/mmc/*|*/mmcblk*) ;;
    *) echo "ERROR: $dev is neither removable nor USB/MMC (RM=$rm TRAN=$tran)" >&2; exit 1 ;;
esac
if lsblk -no MOUNTPOINT "$dev" | grep -q .; then
    echo "ERROR: $dev is mounted, unmount it first" >&2
    exit 1
fi
lsblk -o NAME,SIZE,TRAN,MODEL,FSTYPE,LABEL "$dev"
read -rp "Overwrite the whole card $dev with ${img##*/}? [y/N] " answer
[ "$answer" = y ] || { echo "aborted"; exit 1; }
sudo dd if="$img" of="$dev" bs=4M conv=fsync status=progress
sync
echo "done, the card can be removed"
