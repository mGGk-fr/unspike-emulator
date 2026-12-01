#!/bin/bash
# build_vmroot.sh - build the ARM guest for the qemu-system-arm test (phase 0,
# task 1), inside the spike2-ref WSL distro. Run as root.
#
#   1. a minimal Debian bookworm armhf rootfs (debootstrap, second stage under
#      the qemu-arm binfmt handler) with the generic LPAE kernel for `virt`
#   2. serial autologin, DHCP, sshd with one authorized key, no password
#   3. the SAME guest tree the WSL reference runs: /home/pad/spike2root (OS
#      partition + hwshim.so + glraster/eglshim + derived tables) and the
#      spike2-vpx rig at /opt/spike2-vpx, plus this repo's tools at /opt/phase0
#   4. an ext4 image made with mkfs.ext4 -d (no loop mount), and the kernel +
#      initrd beside it, all copied to $OUTWIN
#
# Nothing from the card goes into the image except what the WSL reference
# already extracted into spike2root (the card's OS partition); the games
# partition is attached read-only at run time and never copied.
set -eu
V=${V:-/srv/vmroot}
OUT=${OUT:-/srv/vmout}
OUTWIN=${OUTWIN:-/mnt/c/Users/mggk/spike2-work/vm}
REPO=${REPO:-/mnt/c/Users/mggk/dev/spike2-native}
SUITE=bookworm
MIRROR=${MIRROR:-http://deb.debian.org/debian}
SIZE=${SIZE:-6G}
PKGS=linux-image-armmp-lpae,systemd-sysv,udev,kmod,openssh-server,python3,procps,psmisc,util-linux,e2fsprogs,iproute2,ca-certificates,less,file,time,strace

# debootstrap and the Debian keyring are taken from deb.debian.org (the
# runtime image's Ubuntu snapshot mirror is too slow to install them from)
DBS=${DBS:-/srv/dl/debootstrap/root}
KEYRING=${KEYRING:-/srv/dl/keyring/root/usr/share/keyrings/debian-archive-keyring.gpg}
export DEBOOTSTRAP_DIR="$DBS/usr/share/debootstrap"
# ...and no wget there either: debootstrap gets a curl-backed one
if ! command -v wget >/dev/null 2>&1; then
    mkdir -p /srv/dl/bin
    install -m 755 "$REPO/tools/vm/wget-shim.sh" /srv/dl/bin/wget
    export PATH="/srv/dl/bin:$PATH"
fi

if [ ! -x "$V/bin/bash" ] || [ ! -e "$V/.stage2-done" ]; then
    rm -rf "$V"; mkdir -p "$V"
    "$DBS/usr/sbin/debootstrap" --arch=armhf --foreign --keyring="$KEYRING" \
        --include="$PKGS" "$SUITE" "$V" "$MIRROR"
    env -u DEBOOTSTRAP_DIR chroot "$V" /debootstrap/debootstrap --second-stage
    touch "$V/.stage2-done"
fi

# --- base configuration ---
echo spike2vm > "$V/etc/hostname"
# by LABEL: virt enumerates virtio-mmio disks in reverse order, so /dev/vda is
# the card (attached second) and the root is /dev/vdb
printf 'LABEL=vmroot / ext4 rw,noatime 0 1\n' > "$V/etc/fstab"
printf 'virtio_mmio\nvirtio_blk\nvirtio_net\next4\n' > "$V/etc/initramfs-tools/modules"
chroot "$V" update-initramfs -u -k all >/dev/null 2>&1
chroot "$V" passwd -d root >/dev/null
mkdir -p "$V/etc/systemd/system/serial-getty@ttyAMA0.service.d"
cat > "$V/etc/systemd/system/serial-getty@ttyAMA0.service.d/autologin.conf" <<'EOF'
[Service]
ExecStart=
ExecStart=-/sbin/agetty --autologin root --keep-baud 115200,57600,38400,9600 %I $TERM
EOF
mkdir -p "$V/etc/systemd/network"
cat > "$V/etc/systemd/network/10-eth.network" <<'EOF'
[Match]
Name=e*
[Network]
DHCP=yes
EOF
chroot "$V" systemctl enable systemd-networkd >/dev/null 2>&1 || true
mkdir -p "$V/root/.ssh"; chmod 700 "$V/root/.ssh"
cp "$OUTWIN/ssh/id_ed25519.pub" "$V/root/.ssh/authorized_keys"
chmod 600 "$V/root/.ssh/authorized_keys"
# no swap, no periodic jobs that would steal CPU during a measurement
chroot "$V" systemctl mask apt-daily.timer apt-daily-upgrade.timer e2scrub_all.timer fstrim.timer man-db.timer >/dev/null 2>&1 || true

# --- the same guest tree as the WSL reference ---
id pad >/dev/null 2>&1 || true
chroot "$V" sh -c 'id pad >/dev/null 2>&1 || useradd -m -u 1000 -s /bin/bash pad'
rm -rf "$V/home/pad/spike2root" "$V/opt/spike2-vpx" "$V/opt/phase0"
cp -a /home/pad/spike2root "$V/home/pad/"
rm -rf "$V/home/pad/spike2root/dump/shots" "$V/home/pad/spike2root/dump/log"
mkdir -p "$V/opt"
cp -a /opt/spike2-vpx "$V/opt/"
cp -a "$REPO/tools" "$V/opt/phase0"
mkdir -p "$V/home/pad/phase0"
chroot "$V" chown -R pad:pad /home/pad

# --- image + kernel ---
mkdir -p "$OUT"
KVER=$(ls "$V/lib/modules" | sort -V | tail -1)
cp "$V/boot/vmlinuz-$KVER" "$OUT/vmlinuz"
cp "$V/boot/initrd.img-$KVER" "$OUT/initrd.img"
rm -f "$OUT/vmroot.raw"
mkfs.ext4 -q -F -L vmroot -d "$V" "$OUT/vmroot.raw" "$SIZE"
ls -la "$OUT"
cp "$OUT/vmlinuz" "$OUT/initrd.img" "$OUTWIN/"
cp --sparse=always "$OUT/vmroot.raw" "$OUTWIN/vmroot.raw"
echo "kernel $KVER"
