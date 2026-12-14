#!/usr/bin/env bash
# Invoke only after the human approves this specific SD staging operation.
# Never replaces FAT boot files or loads hardware/modules.
set -Eeuo pipefail
export LC_ALL=C PATH=/usr/sbin:/usr/bin:/sbin:/bin
[ "$(id -u)" = 0 ] && [ "${1:-}" = --approved-stage-runtime ]
S=$(cat /home/zjf/ba_v2_cross_runs/latest_v3c004_prepare_path.txt)
D=/media/zjf/EXT/ba_workspace/ba_v3_candidate004_20261028_001
test ! -e "$D"
test "$(findmnt -rn -S /dev/sdb2 -o TARGET)" = /media/zjf/EXT
test "$(findmnt -rn -S /dev/sdb1 -o TARGET)" = /media/zjf/FAT
test "$(cat /sys/class/block/sdb/size)" = 123473920
udevadm info --query=property --name=/dev/sdb | grep -qx ID_SERIAL_SHORT=121220160204
test "$(sha256sum /media/zjf/FAT/BOOT.BIN | cut -d' ' -f1)" = ea3b86994e419aad99f2b5908baba4b482294a7eff687e9b2b3a08d1af6e79c6
test "$(sha256sum /media/zjf/FAT/image.ub | cut -d' ' -f1)" = 8a0b9f2a4fca4835604923127cba735ab40e070000ccc581f779a170a3ad1a67
test "$(sha256sum "$S/v3_candidate004_runtime.tar.gz" | cut -d' ' -f1)" = df322c21f2c09486ff304db6fa215b8768ed04b99441da69d9cf3f244f80007d
mkdir -p "$D/runtime" "$D/recovery" "$D/logs"
tar -xzf "$S/v3_candidate004_runtime.tar.gz" --no-same-owner -C "$D/runtime"
(cd "$D/runtime"; sha256sum -c SHA256SUMS > "$D/logs/runtime_readback.log")
cp -a "$S/sd_boot_backup" "$D/recovery/before_this_task"
cp -a "$S/rollback_v2" "$D/recovery/v2_original"
cp -a "$S/baseline_v2/modules" "$D/recovery/v2_modules"
find "$D/recovery" -type f -exec sha256sum {} + > "$D/logs/recovery_hashes.txt"
cmp /media/zjf/FAT/BOOT.BIN "$S/sd_boot_backup/BOOT.BIN"
cmp /media/zjf/FAT/image.ub "$S/sd_boot_backup/image.ub"
cmp /media/zjf/FAT/boot.scr "$S/sd_boot_backup/boot.scr"
sync
echo SD_NEW_WORKSPACE_READBACK_PASS_FAT_UNCHANGED
echo SD_WORKSPACE="$D"
echo 'Do not boot candidate004 until the approved controlled deployment step.'
