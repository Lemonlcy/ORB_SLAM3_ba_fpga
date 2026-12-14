#!/usr/bin/env bash
# Destructive ONLY with --format, and ONLY the exact USB card inspected on Windows.
# Does not copy boot files, deploy an image, or access the FPGA.
set -Eeuo pipefail
export LC_ALL=C
# PetaLinux/SDK shells may prepend obsolete host utilities (e.g. blkid 1.0).
export PATH=/usr/sbin:/usr/bin:/sbin:/bin
expected_bytes=63218647040
expected_serial=121220160204
dev=$(readlink -f "${1:?Usage: sudo bash 05_prepare_sd.sh /dev/sdX [--format]}")
mode=${2:---inspect}
[[ "$dev" =~ ^/dev/sd[a-z]+$ ]] || { echo 'Expected a whole USB disk /dev/sdX'; exit 2; }
[ "$(id -u)" = 0 ] || { echo 'Run using sudo'; exit 2; }
for tool in lsblk blockdev udevadm findmnt parted partprobe mkfs.vfat mkfs.ext4 blkid sha256sum; do
  command -v "$tool" >/dev/null || { echo "Missing $tool. Install the corresponding tool first; disk unchanged."; exit 2; }
done
[ -b "$dev" ] || exit 2
[ "$(lsblk -dn -o TYPE "$dev")" = disk ] || exit 2
[ "$(blockdev --getsize64 "$dev")" = "$expected_bytes" ] || { echo 'Card size differs from verified Windows card. Refusing.'; exit 2; }
[ "$(blockdev --getss "$dev")" = 512 ] || { echo 'Expected 512-byte logical sectors'; exit 2; }
props=$(udevadm info --query=property --name="$dev")
grep -qx 'ID_BUS=usb' <<< "$props" || { echo 'Not a verified USB device'; exit 2; }
serial=$(sed -n 's/^ID_SERIAL_SHORT=//p' <<< "$props")
[ "$serial" = "$expected_serial" ] || { echo "USB serial mismatch: $serial; expected $expected_serial. Disk unchanged."; exit 2; }
base=${SUDO_USER:+/home/$SUDO_USER}
base=${BA_V2_SD_LOG_ROOT:-${base:-/root}/ba_v2_sd_prepare}
mkdir -p "$base"
logdir=$(mktemp -d "$base/$(date +%Y%m%d_%H%M%S)_XXXXXX")
exec > >(tee "$logdir/console.log") 2>&1
trap 'rc=$?; printf "exit_status=%s\n" "$rc" > "$logdir/result.txt"; printf "EXIT=%s LOG_DIR=%s\n" "$rc" "$logdir"' EXIT
printf 'VERIFIED_CARD=%s SIZE=%s SERIAL=%s MODE=%s\n' "$dev" "$expected_bytes" "$serial" "$mode"
lsblk -o NAME,SIZE,FSTYPE,LABEL,MOUNTPOINT,MODEL "$dev"
udevadm info --query=property --name="$dev" > "$logdir/device.properties"
parted -s "$dev" unit s print > "$logdir/partitions_before.txt"
if [ "$mode" = --inspect ]; then echo 'INSPECT_ONLY: no disk writes'; exit 0; fi
[ "$mode" = --format ] || { echo 'Unknown option'; exit 2; }
# Only ordinary removable-media mounts may be unmounted. Reject system/data mounts.
mapfile -t nodes < <(lsblk -nrpo NAME "$dev")
for node in "${nodes[@]}"; do
  if mountpoint=$(findmnt -rn -S "$node" -o TARGET); then
    case "$mountpoint" in /media/*|/run/media/*) ;; *) echo "Unexpected mount $mountpoint; refusing to format."; exit 2;; esac
  fi
  if [ -d "/sys/class/block/$(basename "$node")/holders" ] && \
     [ -n "$(ls -A "/sys/class/block/$(basename "$node")/holders")" ]; then
    echo "Device has holders: $node; refusing"; exit 2
  fi
  if awk -v d="$node" 'NR>1 && $1==d {found=1} END {exit !found}' /proc/swaps; then
    echo 'Device used as swap; refusing'; exit 2
  fi
done
for node in "${nodes[@]}"; do
  if findmnt -rn -S "$node" >/dev/null; then umount -- "$node"; fi
done
# Save current partition table and leading sectors for diagnosis; NOT a data backup.
dd if="$dev" of="$logdir/first_1MiB_before.bin" bs=1M count=1 status=none
sha256sum "$logdir/first_1MiB_before.bin"
# Recheck identity immediately before the first destructive write.
[ "$(blockdev --getsize64 "$dev")" = "$expected_bytes" ] || exit 2
udevadm info --query=property --name="$dev" | grep -qx "ID_SERIAL_SHORT=$expected_serial" || exit 2
echo 'FORMATTING AUTHORIZED CARD: all previous files on this card will be lost.'
set -x
parted -s "$dev" mklabel msdos
parted -s "$dev" mkpart primary fat32 1MiB 20481MiB
parted -s "$dev" set 1 boot on
parted -s "$dev" mkpart primary ext4 20481MiB 100%
partprobe "$dev"
udevadm settle
set +x
for p in "${dev}1" "${dev}2"; do
  [ -b "$p" ] || { echo "Missing partition $p; stop, do not format another device."; exit 2; }
  [ "$(lsblk -dn -o PKNAME "$p")" = "$(basename "$dev")" ] || exit 2
  if findmnt -rn -S "$p" >/dev/null; then echo "Partition automounted: $p; stop before formatting."; exit 2; fi
done
[ "$(blockdev --getsize64 "${dev}1")" = 21474836480 ] || { echo 'FAT partition is not exactly 20 GiB'; exit 2; }
set -x
mkfs.vfat -F 32 -n FAT "${dev}1"
mkfs.ext4 -L EXT "${dev}2"
sync
set +x
blkid -c /dev/null -w /dev/null "${dev}1" | tee "$logdir/fat_blkid.txt"
blkid -c /dev/null -w /dev/null "${dev}2" | tee "$logdir/ext_blkid.txt"
[ "$(blkid -c /dev/null -w /dev/null -s TYPE -o value "${dev}1")" = vfat ]
[ "$(blkid -c /dev/null -w /dev/null -s LABEL -o value "${dev}1")" = FAT ]
[ "$(blkid -c /dev/null -w /dev/null -s TYPE -o value "${dev}2")" = ext4 ]
[ "$(blkid -c /dev/null -w /dev/null -s LABEL -o value "${dev}2")" = EXT ]
parted -s "$dev" unit MiB print
lsblk -o NAME,SIZE,FSTYPE,LABEL,MOUNTPOINT "$dev"
echo 'SD_FORMAT_COMPLETE: FAT32 20 GiB label FAT; remaining ext4 label EXT. No boot files deployed.'
