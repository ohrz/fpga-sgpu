fpga-sgpu demo image for @PLATFORM@, built from https://github.com/ohrz/fpga-sgpu (@REVISION@)

1. Set the start from the SD card. Zybo Z7-20: jumper JP5 to SD. ZCU106: switch SW6 to SD. RK7100: the boot
   mode of the board. KR260: no switch, but remove all USB disks.
2. Connect a 1920x1080 60 Hz display. Zybo Z7-20, ZCU106, RK7100: the HDMI output. KR260: a DisplayPort monitor or an active
   DisplayPort to HDMI adapter (a passive adapter does not work).
3. Switch the board on. The scenes start after some seconds. The serial console (115200 baud) has a shell.

The system runs in memory and writes nothing to the card. There is no network and no password.

Licenses: the bitstream CERN-OHL-S-2.0, the scenes and the driver GPL-2.0-or-later. Linux, U-Boot and
BusyBox GPL-2.0, glibc LGPL-2.1. The sources and their revisions are in the repository and at its release.
There is NO WARRANTY.
