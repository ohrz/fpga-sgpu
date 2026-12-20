#!/bin/bash
# All steps from the sources to the SD card image of one board (make image, make demo-image):
#
#   firmware/common/scripts/build-image.sh <board>         image with Ubuntu
#   firmware/common/scripts/build-image.sh <board> demo    small image that starts the scenes
#
# The steps run in sequence and stop at the first error. The bitstream, U-Boot and the kernel are built
# only if they are missing. Needs the Xilinx environment, and sudo for the image with Ubuntu.
set -euo pipefail
PLATFORM=${1:?usage: build-image.sh <board> [demo]}
kind=${2:-ubuntu}
export PLATFORM
cd "$(dirname "$0")/../../.."

profile() { make -s --no-print-directory -f Makefiles/boot/Makefile -f - pv <<< "pv: ; @echo \$($1)"; }

build=firmware/build/$PLATFORM/$(profile VIVADO_VER)
design=$(profile BOOT_DEFAULT_TOPLEVEL)

if [ ! -f "$build/hw/bins/$design.bit" ]; then
    make FLOW=vivado setup
    make FLOW=vivado create
    make FLOW=vivado build
fi
if [ "$(profile BOOT_FIRMWARE)" = files ]; then
    [ -f "$build/hw/$design.xsa" ] || make FLOW=vivado xsa-export
    [ -f "$build/u-boot-xlnx/u-boot.elf" ] || make FLOW=uboot build
fi
[ -f "$build/kernel/kernel.release" ] || make FLOW=kernel build
make FLOW=sgpu package
make FLOW=boot copy
if [ "$kind" = demo ]; then
    make FLOW=demo image
    exit
fi
[ -f "firmware/build/$PLATFORM/ubuntu24.04-console-dpkg-list.txt" ] || make FLOW=rootfs build
make FLOW=rootfs image
