# boot.scr of fpga-sgpu (FLOW=boot make copy fills in @...@): kernel arguments from uEnv.txt, then the
# kernel and the device tree from the same FAT partition. With initramfs.gz (demo image) the system runs in memory.
# A bitstream on the partition is for a board that has no BOOT.bin on the card (KR260).
if test -e ${devtype} ${devnum}:${distro_bootpart} @TOPLEVEL@.bit.bin; then
	fatload ${devtype} ${devnum}:${distro_bootpart} 0x04000000 @TOPLEVEL@.bit.bin
	fpga load 0 0x04000000 ${filesize}
fi
fatload ${devtype} ${devnum}:${distro_bootpart} 0x00200000 uEnv.txt
env import -t 0x00200000 ${filesize}
fatload ${devtype} ${devnum}:${distro_bootpart} 0x00200000 @KERNEL@
fatload ${devtype} ${devnum}:${distro_bootpart} 0x00100000 @DTB@
if test -e ${devtype} ${devnum}:${distro_bootpart} initramfs.gz; then
	fatload ${devtype} ${devnum}:${distro_bootpart} 0x04000000 initramfs.gz
	@BOOTCMD@ 0x00200000 0x04000000:${filesize} 0x00100000
fi
@BOOTCMD@ 0x00200000 - 0x00100000
