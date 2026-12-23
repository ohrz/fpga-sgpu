# Build

## Host

Ubuntu 24.04 (x86-64), about 10 GB of free disk space (without Vivado).

- Vivado and Vitis 2025.2. The flows use the compilers of Vitis.
- For the kernel, U-Boot and the image:

      sudo apt install build-essential bc bison flex libssl-dev libgnutls28-dev libelf-dev device-tree-compiler \
          u-boot-tools debhelper rsync kmod cpio git debootstrap qemu-user-static binfmt-support \
          mtools dosfstools e2fsprogs fdisk
- For the simulation: [NVC](https://github.com/nickg/nvc) or [GHDL](https://github.com/ghdl/ghdl).

## SD card images

| Image | Content | Command |
|---|---|---|
| Demo | Linux in memory, starts the show scenes. No network, no password | `make demo-image` |
| Ubuntu | Ubuntu 24.04 with SSH and the show scenes | `make image` (uses `sudo`) |

    source /opt/Xilinx/2025.2/Vivado/settings64.sh
    PLATFORM=zybo-z7-20 make demo-image
    PLATFORM=zybo-z7-20 FLOW=demo SDCARD=/dev/sdX make write

`make demo-image` and `make image` do all steps and continue after the last complete step. `make write` erases the card
(`FLOW=rootfs` for the image with Ubuntu).

| Step | Command (with `PLATFORM=<board>`) | Result in `firmware/build/<board>/` |
|---|---|---|
| 1 | `FLOW=vivado make setup`, `create`, `build`, `xsa-export` | `2025.2/hw/bins/<design>.bit`, `.bit.bin`, `.xsa` |
| 2 | `FLOW=uboot make build` (Zybo and RK7100) | `2025.2/u-boot-xlnx/u-boot.elf` |
| 3 | `FLOW=kernel make build` | `2025.2/kernel/`: kernel, device tree, packages |
| 4 | `FLOW=sgpu make package` | `sgpu-rootfs.tgz`: driver, scenes, demo service |
| 5 | `FLOW=boot make copy` | `2025.2/boot/`: the files of the FAT partition |
| Demo | `FLOW=demo make image` | `fpga-sgpu-demo-<board>.img.xz` |
| Ubuntu | `FLOW=rootfs make build` | `ubuntu24.04-console-rootfs/` |
| Ubuntu | `FLOW=rootfs make image` | `fpga-sgpu-<board>.img` |

For the ZCU106, use `PLATFORM=zcu106`. FSBL, PMU firmware, TF-A and U-Boot come from
[soc-prebuilt-firmware](https://github.com/Xilinx/soc-prebuilt-firmware) of AMD, thus `xsa-export` and step 2 are not necessary.
Set the boot mode switch SW6 to SD.

For the KR260, use `PLATFORM=kr260`. `xsa-export` and step 2 are not necessary: the board starts from the firmware in its
QSPI flash. There is no `BOOT.bin`, the boot script loads the bitstream from the card.

- The card slot is a USB device. Remove all USB disks before the start.
- Use a DisplayPort monitor or an **active** DisplayPort to HDMI adapter. A passive adapter does not work.
- The display must have the mode 1920×1080 at 60 Hz. `dp-live status` tells if it shows the picture of the FPGA.
- The fan operates at full speed. To decrease the speed, write 0 to 255 to `/sys/class/hwmon/hwmon*/pwm1` of `pwmfan`.
- `constraints/kr260_sgpu_placement.xdc` and `kr260_sgpu_late.xdc` keep some slices empty, as in the tested bitstream. You can
  delete the `PROHIBIT` lines, but then the build gives a different bitstream.

For the RK7100, use `PLATFORM=rk7100` with all steps. Set the board to the start from the SD card. The fan operates
at 50 %, without regulation.

`FLOW=<flow> make help` shows the actions and the variables of a flow. `firmware/common/checkouts.txt` has the external
sources.

## On the board

Both images start the show scenes on the video output. The demo image has a shell on the serial console (115200 baud). The
system is in memory, thus you can switch the board off at any time.

The image with Ubuntu:

- Stop the scenes with `sudo systemctl stop sgpu-demo`, switch them off with `sudo systemctl disable sgpu-demo`.
- Log in on the serial console (115200 baud) or with SSH (DHCP): user `fpga`, password `fpga`. The user can use `sudo`.
  **Change the password before you connect the board to an open network**, or set `ROOTFS_PASSWORD` for the build.
- For SSH as `root` with a key, copy the public key to the file `authorized_keys` on the FAT partition.
- Start a scene: `sudo hdmi-mode start` (Zybo) or `sudo dp-live start` (KR260) or `sudo adv7511 start` (RK7100), then `sudo sgpu_gltest -m space -l 3 -i`. `sgpu_gltest -L` lists the scenes.
- Measure the peak rates (fill rate, triangles, lights): `sudo sgpu_perf`. Give the core clock with `-c <MHz>` if it is not 150 MHz. Results of the Zybo Z7-20: [PERFORMANCE.md](PERFORMANCE.md).

## Tests

`make test` needs no board and no Vivado. It does the checks of the scripts, the links of the documents, the checks of the
driver and all test benches.

    sh firmware/common/sgpu/sw/build.sh host check gltest      # driver and C models
    make -C firmware/common/sgpu test-unit                     # test benches (NVC; SIM=ghdl: GHDL)

The driver can draw a scene on a PC into an image, with the same list format as the hardware:

    SGPU_BACKEND=ref SGPU_REF_SIZE=1920x1080 SGPU_REF_OUT=forest-%d.ppm \
        firmware/common/sgpu/sw/build-sgpugl/host/sgpu_gltest -m forest -l 1 -n 2
