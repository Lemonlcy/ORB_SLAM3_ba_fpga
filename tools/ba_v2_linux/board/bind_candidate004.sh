#!/usr/bin/env bash
# Load only the prepared software module after controlled candidate004 boot.
set -Eeuo pipefail
export PATH=/usr/sbin:/usr/bin:/sbin:/bin LC_ALL=C
[ "$#" = 2 ] && [ "$(id -u)" = 0 ] && [ "$(uname -m)" = aarch64 ]
D=$(readlink -f "$1")
grep -qx 'candidate=004' "$2"
grep -qx 'controlled_boot_confirmed=yes' "$2"
grep -qx 'bit_sha256=ded3757b31b2ca1a399faeb84de0f5caf7196ee9f997677ed564ee7574866374' "$2"
test "$(uname -r)" = "$(cat "$D/expected_kernel_release.txt")"
(cd "$D"; sha256sum -c SHA256SUMS)
DT=/sys/firmware/devicetree/base/amba_pl@0
C="$DT/ba_v3_axi_bram_mailbox@80010000"
B="$DT/axi_bram_ctrl@80000000"
test -d "$C" && test -d "$B"
tr '\0' '\n' < "$C/compatible" | grep -qx xlnx,ba-v3-axi-bram-mailbox-3.0
test ! -f "$B/status" || tr '\0' '\n' < "$B/status" | grep -qx okay
for peer in /sys/bus/platform/devices/*80000000*; do
 if [ -e "$peer/driver" ]; then
  echo "BRAM already owned by $(readlink -f "$peer/driver"); refusing competing binding"
  exit 2
 fi
done
export LD_LIBRARY_PATH="$D/lib"
if [ -d /sys/module/ba_v2_platform ]; then
 if [ -e /dev/ba_v2 ]; then "$D/bin/driver_check" probe /dev/ba_v2; fi
 # An open client holds a module reference: rmmod must fail rather than force it.
 rmmod ba_v2_platform
fi
insmod "$D/driver/ba_v2_platform.ko" mailbox_node=/amba_pl@0/axi_bram_ctrl@80000000 fast_payload=0 measure_irq=0
"$D/bin/driver_check" probe /dev/ba_v2
"$D/bin/driver_check" features /dev/ba_v2
ls -l /sys/bus/platform/drivers/ba_v2
grep ba_v2 /proc/interrupts
dmesg | tail -n 14
echo CANDIDATE004_NATIVE_DT_DRIVER_BINDING_CHECK_COMPLETE
