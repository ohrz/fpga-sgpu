#!/bin/bash
### Build the Ubuntu 24.04 (console) rootfs of an SGPU board
#
# Runs inside the chroot, started by create-ubuntu-rootfs.sh (FLOW=rootfs make build).
# Expects in /: platform.sh (PLATFORM, ROOTFS_BOOT_DEV, ROOTFS_EXTRA_PACKAGES), hostname, debian/*.deb (the
# kernel of FLOW=kernel make build) and sgpu-rootfs.tgz (FLOW=sgpu make package).  No questions; the passwords
# are set afterwards by create-ubuntu-rootfs.sh (chpasswd).
#
# systemd, SSH, DHCP (systemd-networkd), time sync and python3 (hdmi-mode.py).  Locale C.UTF-8, time zone UTC.

set -euo pipefail

source /platform.sh
echo "Build the Ubuntu 24.04 console rootfs for $PLATFORM"

export LANG=C.UTF-8
export DEBIAN_FRONTEND=noninteractive

#### APT

/debootstrap/debootstrap --second-stage

cat <<EOT > /etc/apt/sources.list
deb http://ports.ubuntu.com/ubuntu-ports noble main restricted universe
deb http://ports.ubuntu.com/ubuntu-ports noble-updates main restricted universe
deb http://ports.ubuntu.com/ubuntu-ports noble-security main restricted universe
EOT

cat <<EOT > /etc/apt/apt.conf.d/71-no-recommends
APT::Install-Recommends "0";
APT::Install-Suggests   "0";
EOT

# the OpenGL programs are 32-bit programs (SGPU_CROSS_COMPILE in Makefiles/arch-zynqmp.mk)
if [ "$ROOTFS_ARCH" = arm64 ]; then
    dpkg --add-architecture armhf
fi
apt-get update  -y
apt-get upgrade -y

#### Packages, in one go: systemd-resolved replaces /etc/resolv.conf, apt has no DNS afterwards
apt-get install -y \
    adduser systemd-sysv udev kmod dbus openssh-server sudo systemd-resolved systemd-timesyncd \
    dosfstools python3 \
    nano less iproute2 iputils-ping tzdata ca-certificates

if [ "$ROOTFS_ARCH" = arm64 ]; then
    apt-get install -y libc6:armhf
fi

#### More packages (ROOTFS_EXTRA_PACKAGES)
if [ -n "${ROOTFS_EXTRA_PACKAGES:-}" ]; then
    # shellcheck disable=SC2086
    apt-get install -y $ROOTFS_EXTRA_PACKAGES
fi

#### Kernel modules (the same build as zImage on the FAT partition)
debs=()
for deb in /debian/linux-image-*.deb; do
    [[ $deb == *-dbg_* ]] || debs+=("$deb")
done
dpkg -i "${debs[@]}"
rm -rf /debian

#### Locale and time zone
echo 'LANG=C.UTF-8' > /etc/default/locale
ln -sf /usr/share/zoneinfo/Etc/UTC /etc/localtime
echo 'Etc/UTC' > /etc/timezone

#### Host name
cp /hostname /etc/hostname
printf '127.0.0.1\tlocalhost\n127.0.1.1\t%s\n::1\t\tlocalhost ip6-localhost ip6-loopback\n' "$(cat /hostname)" > /etc/hosts

#### User fpga (sudo); the passwords come from create-ubuntu-rootfs.sh
adduser --disabled-password --gecos "" fpga
adduser fpga sudo

#### fstab: the FAT partition with the boot files
echo "${ROOTFS_BOOT_DEV}  /boot/firmware  vfat  defaults,noatime  0  2" > /etc/fstab
mkdir -p /boot/firmware

#### Network: DHCP on eth0 (net.ifnames=0 in uEnv.txt).
#### The client ID is the MAC, as in U-Boot: each new card (new machine-id) keeps the address
cat <<'EOT' > /etc/systemd/network/20-eth0.network
[Match]
Name=eth0

[Network]
DHCP=yes

[DHCPv4]
ClientIdentifier=mac
EOT
ln -sf ../run/systemd/resolve/stub-resolv.conf /etc/resolv.conf
systemctl enable systemd-networkd systemd-resolved systemd-timesyncd
# nothing waits for the network (no cable must not delay the boot)
systemctl disable systemd-networkd-wait-online.service || true
# no questions on the console at the first boot (empty machine-id = first boot)
systemctl mask systemd-firstboot.service

#### SSH: no host keys in the image (every card would share them), made at the first boot
#### (about 40 s on a Cortex-A9): only sshd waits for them, not the socket and with it not the boot
rm -f /etc/ssh/ssh_host_*
cat <<'EOT' > /etc/systemd/system/ssh-host-keys.service
[Unit]
Description=Generate the SSH host keys at the first boot
DefaultDependencies=no
After=local-fs.target
Before=ssh.service
ConditionPathExists=!/etc/ssh/ssh_host_ed25519_key

[Service]
Type=oneshot
ExecStart=/usr/bin/ssh-keygen -A

[Install]
WantedBy=sysinit.target
EOT
systemctl enable ssh-host-keys.service

#### SSH keys from the FAT partition: /boot/firmware/authorized_keys (written on any PC)
#### becomes /root/.ssh/authorized_keys at every boot, for key login without a console
cat <<'EOT' > /etc/systemd/system/ssh-authorized-keys.service
[Unit]
Description=SSH keys of root from /boot/firmware/authorized_keys
RequiresMountsFor=/boot/firmware
ConditionPathExists=/boot/firmware/authorized_keys
Before=ssh.service

[Service]
Type=oneshot
ExecStart=/bin/sh -c 'install -d -m 700 /root/.ssh && tr -d "\\r" < /boot/firmware/authorized_keys > /root/.ssh/authorized_keys && chmod 600 /root/.ssh/authorized_keys'

[Install]
WantedBy=multi-user.target
EOT
systemctl enable ssh-authorized-keys.service

#### SGPU: the OpenGL scenes, the scripts and the demo service
tar -xzf /sgpu-rootfs.tgz --no-overwrite-dir --no-same-owner -C /
rm -f /sgpu-rootfs.tgz
systemctl enable sgpu-demo.service

#### Clean up: no machine-id (made at the first boot), no apt lists
rm -f /hostname /platform.sh
apt-get clean
rm -rf /var/lib/apt/lists/*
truncate -s 0 /etc/machine-id
rm -f /var/lib/dbus/machine-id

##### Package list
dpkg -l > /dpkg-console-list.txt
