#!/bin/bash
set -Eeuo pipefail
W=/ba_workspace/ba_v3_candidate007_20261102_001
S=$W/logs/phase1_single_latency_001
P=$S/runtime
test "$(uname -r)" = 5.4.0-xilinx-v2020.1
if test -d /sys/module/ba_v2_platform; then
  echo 'REFUSE: ba_v2_platform already loaded; phase1 requires a fresh boot before first load' >&2
  exit 3
fi
insmod "$P/source/tools/ba_v2_linux/driver/ba_v2_platform.ko" mailbox_node=/amba_pl@0/axi_bram_ctrl@80000000 measure_irq=1
"$P/bin/ba_ddr_fixture" info /dev/ba_v2
grep ba_v2 /proc/interrupts
echo PHASE1_DRIVER_FRESH_BOOT_LOAD_PASS
