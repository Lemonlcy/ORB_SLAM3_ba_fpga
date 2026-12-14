#!/bin/bash
# Run ONLY after the user has approved booting this SD candidate007 image.
set -Eeuo pipefail
test "${1:-}" = --confirm-candidate007-sd-boot
test "$(id -u)" = 0 && test "$(uname -m)" = aarch64
W=$(cd "$(dirname "$0")/.." && pwd)
test "$(uname -r)" = 5.4.0-xilinx-v2020.1
cd "$W"; sha256sum -c SHA256SUMS.txt > /dev/null
NODE=/sys/firmware/devicetree/base/amba_pl@0/ba_v3_ddr_mailbox@80010000
grep -aq 'xlnx,ba-v3-ddr-mailbox-7.0' "$NODE/compatible"
test ! -e "$NODE/dma-coherent"
if test -r /proc/config.gz; then
  test "$(zcat /proc/config.gz | sha256sum | cut -d' ' -f1)" = 09aee10b7057fc1891e41387b8f5159ac5fa22b1188926f09edb786f1c9989b5
fi
if ! test -d /sys/module/ba_v2_platform; then
  insmod "$W/driver/ba_v2_platform.ko" mailbox_node=/amba_pl@0/axi_bram_ctrl@80000000 measure_irq=1
fi
export LD_LIBRARY_PATH="$W/lib"
"$W/bin/ba_ddr_fixture" info /dev/ba_v2 | tee "$W/logs/probe_info_$(date +%Y%m%d_%H%M%S).txt"
dmesg | tail -n 60
echo 'Probe checked; NOT a numerical, DMA, IRQ, or regression PASS.'
