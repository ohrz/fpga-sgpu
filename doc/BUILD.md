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
| 2 | `FLOW=uboot make build` (not for the ZCU106) | `2025.2/u-boot-xlnx/u-boot.elf` |
| 3 | `FLOW=kernel make build` | `2025.2/kernel/`: kernel, device tree, packages |
| 4 | `FLOW=sgpu make package` | `sgpu-rootfs.tgz`: driver, scenes, demo service |
| 5 | `FLOW=boot make copy` | `2025.2/boot/`: `BOOT.bin` and the files of the FAT partition |
| Demo | `FLOW=demo make image` | `fpga-sgpu-demo-<board>.img.xz` |
| Ubuntu | `FLOW=rootfs make build` | `ubuntu24.04-console-rootfs/` |
| Ubuntu | `FLOW=rootfs make image` | `fpga-sgpu-<board>.img` |

For the ZCU106, use `PLATFORM=zcu106`. FSBL, PMU firmware, TF-A and U-Boot come from
[soc-prebuilt-firmware](https://github.com/Xilinx/soc-prebuilt-firmware) of AMD, thus `xsa-export` and step 2 are not necessary.
Set the boot mode switch SW6 to SD. The start from the SD card is not tested yet on this board.

`FLOW=<flow> make help` shows the actions and the variables of a flow. `firmware/common/checkouts.txt` has the external
sources.

## On the board

Both images start the show scenes on the HDMI output. The demo image has a shell on the serial console (115200 baud). The
system is in memory, thus you can switch the board off at any time.

The image with Ubuntu:

- Stop the scenes with `sudo systemctl stop sgpu-demo`, switch them off with `sudo systemctl disable sgpu-demo`.
- Log in on the serial console (115200 baud) or with SSH (DHCP): user `fpga`, password `fpga`. The user can use `sudo`.
  **Change the password before you connect the board to an open network**, or set `ROOTFS_PASSWORD` for the build.
- For SSH as `root` with a key, copy the public key to the file `authorized_keys` on the FAT partition.
- Start a scene: `sudo hdmi-mode start`, then `sudo sgpu_gltest -m space -l 3 -i`. `sgpu_gltest -L` lists the scenes.

## Tests

`make test` needs no board and no Vivado. It does the checks of the scripts, the links of the documents, the checks of the
driver and all test benches.

    sh firmware/common/sgpu/sw/build.sh host check gltest      # driver and C models
    make -C firmware/common/sgpu test-unit                     # test benches (NVC; SIM=ghdl: GHDL)

The driver can draw a scene on a PC into an image, with the same list format as the hardware:

    SGPU_BACKEND=ref SGPU_REF_SIZE=1920x1080 SGPU_REF_OUT=forest-%d.ppm \
        firmware/common/sgpu/sw/build-sgpugl/host/sgpu_gltest -m forest -l 1 -n 2
