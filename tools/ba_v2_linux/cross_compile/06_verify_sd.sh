#!/usr/bin/env bash
# READ ONLY: verify already-formatted card; never partition, format or mount it.
set -Eeuo pipefail
export LC_ALL=C
export PATH=/usr/sbin:/usr/bin:/sbin:/bin
dev=$(readlink -f "${1:?Usage: sudo bash 06_verify_sd.sh /dev/sdX}")
[[ "$dev" =~ ^/dev/sd[a-z]+$ ]] || exit 2
[ "$(id -u)" = 0 ] || { echo 'Run using sudo'; exit 2; }
[ -b "$dev" ] || exit 2
[ "$(blockdev --getsize64 "$dev")" = 63218647040 ] || { echo 'Unexpected device capacity'; exit 2; }
props=$(udevadm info --query=property --name="$dev")
grep -qx 'ID_BUS=usb' <<< "$props"
grep -qx 'ID_SERIAL_SHORT=121220160204' <<< "$props"
base=${SUDO_USER:+/home/$SUDO_USER}
base=${BA_V2_SD_LOG_ROOT:-${base:-/root}/ba_v2_sd_prepare}
mkdir -p "$base"
logdir=$(mktemp -d "$base/$(date +%Y%m%d_%H%M%S)_verify_XXXXXX")
exec > >(tee "$logdir/console.log") 2>&1
trap 'rc=$?; printf "exit_status=%s\n" "$rc" > "$logdir/result.txt"; printf "EXIT=%s LOG_DIR=%s\n" "$rc" "$logdir"' EXIT
printf 'READ_ONLY_VERIFY DEVICE=%s\n' "$dev"
command -v python3 lsblk
lsblk -o NAME,SIZE,FSTYPE,LABEL,MOUNTPOINT,MODEL "$dev"
python3 - "$dev" <<'PY' | tee "$logdir/raw_filesystem_verification.txt"
import struct, sys
def require(ok, message):
    if not ok:
        raise RuntimeError(message)
def u16(data, offset):
    return struct.unpack_from('<H', data, offset)[0]
def u32(data, offset):
    return struct.unpack_from('<I', data, offset)[0]
with open(sys.argv[1], 'rb', buffering=0) as disk:
    def read_at(offset, count):
        disk.seek(offset)
        data = disk.read(count)
        require(len(data) == count, 'short device read')
        return data
    mbr = read_at(0, 512)
    require(mbr[510:512] == b'\x55\xaa', 'MBR signature')
    entries = []
    for i in range(4):
        entry = mbr[446+i*16:462+i*16]
        entries.append((entry[0], entry[4], u32(entry, 8), u32(entry, 12)))
    fat, ext = entries[:2]
    require(entries[2] == (0, 0, 0, 0) and entries[3] == (0, 0, 0, 0), 'unexpected extra partition')
    require(fat[0] == 0x80 and fat[1] in (0x0b, 0x0c), 'FAT32 partition type/boot flag')
    require(fat[2:] == (2048, 41943040), 'FAT start/size must be 1MiB/20GiB')
    require(ext[1] == 0x83 and ext[2] == 41945088 and ext[3] > 0, 'Linux partition type/start')
    require(0 <= 63218647040 - (ext[2]+ext[3])*512 < 1048576, 'EXT must cover remaining aligned space')
    boot = read_at(fat[2]*512, 512)
    require(boot[510:] == b'\x55\xaa' and boot[82:90] == b'FAT32   ', 'FAT32 boot sector')
    require(boot[71:82].rstrip(b' \0') == b'FAT', 'FAT volume label')
    require(u16(boot,11) == 512 and u16(boot,17) == 0 and u16(boot,22) == 0 and u32(boot,36) > 0, 'FAT32 geometry')
    require(0 < u32(boot,32) <= fat[3], 'FAT total sectors')
    sb = read_at(ext[2]*512+1024, 1024)
    require(u16(sb,56) == 0xef53, 'EXT superblock magic')
    require(sb[120:136].rstrip(b'\0') == b'EXT', 'EXT volume label')
    require(u32(sb,96) & 0x40, 'EXT extents feature expected')
    require(u32(sb,92) & 0x4, 'EXT journal expected')
    block_count = u32(sb,4)
    if u32(sb,96) & 0x80:
        block_count += u32(sb,336) << 32
    block_size = 1024 << u32(sb,24)
    require(0 < block_count*block_size <= ext[3]*512, 'EXT filesystem capacity')
    print('MBR PASS; partition 1 bootable, FAT32 label=FAT bytes={}'.format(fat[3]*512))
    print('EXT PASS; partition 2 label=EXT bytes={} fs_block_size={}'.format(ext[3]*512, block_size))
    print('Raw on-disk checks passed; no blkid or cached filesystem metadata used.')
PY
echo 'SD_LAYOUT_VERIFY_PASS: MBR; boot FAT32 20 GiB label FAT; remaining ext4 label EXT.'
echo 'No partition/format/mount/boot-image writes performed by this verification script.'
