# boot.scr of fpga-sgpu (FLOW=boot make copy fills in @...@): kernel arguments from uEnv.txt, then the
# kernel and the device tree from the same FAT partition.
fatload ${devtype} ${devnum}:${distro_bootpart} 0x00200000 uEnv.txt
env import -t 0x00200000 ${filesize}
fatload ${devtype} ${devnum}:${distro_bootpart} 0x00200000 @KERNEL@
fatload ${devtype} ${devnum}:${distro_bootpart} 0x00100000 @DTB@
@BOOTCMD@ 0x00200000 - 0x00100000
