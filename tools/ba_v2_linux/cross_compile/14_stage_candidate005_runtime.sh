#!/bin/bash
# Software-only EXT staging; never writes FAT startup files or loads hardware.
set -Eeuo pipefail
export LC_ALL=C
[ "$#" = 3 ] && [ "$(id -u)" = 0 ]
F=$(readlink -f "$1");E=$(readlink -f "$2");A=$(readlink -f "$3")
mountpoint -q "$F";mountpoint -q "$E"
fdev=$(findmnt -n -o SOURCE --target "$F");edev=$(findmnt -n -o SOURCE --target "$E")
parent=$(lsblk -no PKNAME "$fdev")
test -n "$parent" && test "$parent" = "$(lsblk -no PKNAME "$edev")"
test "$(lsblk -dn -o SERIAL "/dev/$parent" | xargs)" = 121220160204
test "$(blockdev --getsize64 "/dev/$parent")" = 63218647040
check_fat() {
 test "$(sha256sum "$F/BOOT.BIN" | cut -d' ' -f1)" = bdd8da395bc0e03a46a2ce4fc84c8c42bb8fe8b8307cfb6cf70f6f2dc2f1cfe4
 test "$(sha256sum "$F/image.ub" | cut -d' ' -f1)" = f4358c3d8bb57a2279d78406d6fd3eb39e1db99d87ea7c9877c791604f298c77
 test "$(sha256sum "$F/boot.scr" | cut -d' ' -f1)" = e280a3edab05cb12c5c3be4f0ced7aed9a92da9ff3385a48bcab64913365762e
}
check_fat
test "$(sha256sum "$A" | cut -d' ' -f1)" = 795a675a20f82ccf726f4544af1175023e0c0546e0b84229474b177669179770
W="$E/ba_workspace/ba_v3_candidate005_20261029_001"
test ! -e "$W";mkdir "$W";mkdir "$W/runtime" "$W/logs" "$W/recovery"
python3 - "$A" <<'PY'
import sys,tarfile
with tarfile.open(sys.argv[1]) as t:
 for m in t.getmembers():assert not m.name.startswith('/') and '..' not in m.name.split('/') and (m.isfile() or m.isdir())
PY
tar -xzf "$A" -C "$W/runtime"
(cd "$W/runtime";sha256sum -c SHA256SUMS > "$W/logs/stage_readback.log")
cp "$F/BOOT.BIN" "$F/image.ub" "$F/boot.scr" "$W/recovery/"
(cd "$W/recovery";sha256sum BOOT.BIN image.ub boot.scr > SHA256SUMS)
sync
check_fat
echo VERIFIED_RUNTIME_FILES=$(wc -l < "$W/logs/stage_readback.log")
echo EXT_SOFTWARE_STAGED_FAT_UNCHANGED_NO_HARDWARE_LOADED
