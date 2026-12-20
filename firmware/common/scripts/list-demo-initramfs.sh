#!/bin/bash
# File list of the demo system for usr/gen_init_cpio of the kernel (FLOW=demo make build):
#
#   list-demo-initramfs.sh <board> <busybox dir> <dir with the programs of the board>
#
# The archive needs no directory on the disk and no root.
set -euo pipefail
usage="usage: list-demo-initramfs.sh <board> <busybox dir> <program dir>"
board=${1:?$usage}
busybox=${2:?$usage}
programs=${3:?$usage}

for d in /bin /sbin /dev /proc /sys /run /tmp /root /etc /usr /usr/bin /usr/sbin /usr/local /usr/local/bin /var /var/log; do
    echo "dir $d 0755 0 0"
done
echo "nod /dev/console 0600 0 0 c 5 1"

echo "file /bin/busybox $busybox/busybox 0755 0 0"
while read -r link; do
    echo "slink $link /bin/busybox 0777 0 0"
done < "$busybox/busybox.links"
echo "slink /init /sbin/init 0777 0 0"

for f in firmware/common/demo/etc/*; do
    mode=0644
    [ -x "$f" ] && mode=0755
    echo "file /etc/${f##*/} $f $mode 0 0"
done
for f in "$programs"/* firmware/common/files/rootfs/usr/local/bin/* "firmware/targets/$board/files/rootfs/usr/local/bin"/*; do
    if [ -f "$f" ]; then
        echo "file /usr/local/bin/${f##*/} $f 0755 0 0"
    fi
done
