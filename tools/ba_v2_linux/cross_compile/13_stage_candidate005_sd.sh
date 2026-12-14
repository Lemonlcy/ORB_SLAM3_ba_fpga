#!/bin/bash
# Execute only after the user approves DEPLOYMENT_PLAN.md and actual card identity.
set -Eeuo pipefail
[ "$#" = 6 ] || { echo 'Usage: SCRIPT FAT_MOUNT EXT_MOUNT RUNTIME_TAR BOOT005 BACKUP_NEW_DIR --approved'; exit 2; }
[ "$6" = --approved ] && [ "$(id -u)" = 0 ]
F=$(readlink -f "$1");E=$(readlink -f "$2");A=$(readlink -f "$3");B=$(readlink -f "$4");K=$5
test "$F" != "$E"
for d in "$F" "$E"; do mountpoint -q "$d"; done
fdev=$(findmnt -n -o SOURCE --target "$F");edev=$(findmnt -n -o SOURCE --target "$E")
test "$(lsblk -no PKNAME "$fdev")" = "$(lsblk -no PKNAME "$edev")"
test -n "$(lsblk -no PKNAME "$fdev")"
test "$(sha256sum "$A" | cut -d' ' -f1)" = 795a675a20f82ccf726f4544af1175023e0c0546e0b84229474b177669179770
test "$(sha256sum "$F/BOOT.BIN" | cut -d' ' -f1)" = ea3b86994e419aad99f2b5908baba4b482294a7eff687e9b2b3a08d1af6e79c6
test "$(sha256sum "$F/image.ub" | cut -d' ' -f1)" = 8a0b9f2a4fca4835604923127cba735ab40e070000ccc581f779a170a3ad1a67
test "$(sha256sum "$F/boot.scr" | cut -d' ' -f1)" = e280a3edab05cb12c5c3be4f0ced7aed9a92da9ff3385a48bcab64913365762e
test "$(sha256sum "$B" | cut -d' ' -f1)" = 75242a8fe5697a2d2d37c68eebf3bca9e0e41ed1fb00f4f345f49fa4ab96fa48
test ! -e "$K";mkdir "$K"
cp "$F/BOOT.BIN" "$F/image.ub" "$F/boot.scr" "$K/"
(cd "$K"; sha256sum BOOT.BIN image.ub boot.scr > SHA256SUMS)
W="$E/ba_workspace/ba_v3_candidate005_20261029_001"
test ! -e "$W";mkdir "$W";mkdir "$W/runtime" "$W/logs" "$W/recovery"
# Reject absolute paths, parent escapes and links before privileged extraction.
python3 - "$A" <<'PY'
import tarfile,sys
with tarfile.open(sys.argv[1]) as t:
 for m in t.getmembers():
  assert not m.name.startswith('/') and '..' not in m.name.split('/') and (m.isfile() or m.isdir())
PY
tar -xzf "$A" -C "$W/runtime"
(cd "$W/runtime";sha256sum -c SHA256SUMS > "$W/logs/readback.log")
cp "$K/"* "$W/recovery/"
test ! -e "$F/BOOT.candidate005.pending"
cp --no-clobber "$B" "$F/BOOT.candidate005.pending"
cmp "$B" "$F/BOOT.candidate005.pending"
sync
mv -T "$F/BOOT.candidate005.pending" "$F/BOOT.BIN"
cmp "$B" "$F/BOOT.BIN"
cmp "$K/image.ub" "$F/image.ub";cmp "$K/boot.scr" "$F/boot.scr"
sync
echo SD_WRITE_COMPLETE_READBACK_VERIFIED_UNMOUNT_BEFORE_REMOVAL
