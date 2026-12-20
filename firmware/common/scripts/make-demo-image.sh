#!/bin/bash
# SD card image with one bootable FAT32 partition (FLOW=demo make image, no root):
#
#   make-demo-image.sh <image> <FAT MiB> <file>...
set -euo pipefail
export PATH=$PATH:/usr/sbin:/sbin
usage="usage: make-demo-image.sh <image> <FAT MiB> <file>..."
img=${1:?$usage}
fat_mb=${2:?$usage}
shift 2
[ $# -gt 0 ] || { echo "$usage" >&2; exit 1; }

for t in mkfs.vfat mcopy sfdisk; do
    command -v $t > /dev/null || { echo "ERROR: $t missing (sudo apt install dosfstools mtools fdisk)" >&2; exit 1; }
done
for f in "$@"; do
    [ -f "$f" ] || { echo "ERROR: $f missing" >&2; exit 1; }
done

# the partition starts at 1 MiB
truncate -s 0 "$img"
truncate -s $(( 1 + fat_mb ))M "$img"
sfdisk -q "$img" <<EOT
label: dos
label-id: 0x53475055
start=2048, size=$(( fat_mb * 2048 )), type=c, bootable
EOT
mkfs.vfat -F 32 -n SGPU -i 53475055 --offset 2048 "$img" $(( fat_mb * 1024 )) > /dev/null
export MTOOLS_SKIP_CHECK=1
mcopy -i "$img@@1M" -m "$@" ::
mdir -i "$img@@1M" ::
