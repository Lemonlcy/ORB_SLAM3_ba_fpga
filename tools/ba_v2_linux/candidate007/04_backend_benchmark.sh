#!/bin/bash
# Offline paired solve only: NEVER enabled inside a real ORB runtime.
set -Eeuo pipefail
test "$(uname -m)" = aarch64
W=$(cd "$(dirname "$0")/.." && pwd)
R=$(mktemp -d "$W/logs/backend_pair_XXXXXX")
exec > >(tee "$R/console.log") 2>&1
trap 'rc=$?; echo exit_status=$rc > "$R/result.txt"' EXIT
export LD_LIBRARY_PATH="$W/lib" ORB_BA_V2_TRANSPORT=ddr ORB_BA_V2_DEVICE=/dev/ba_v2
cat /proc/interrupts > "$R/irq_before.txt"
for variant in inline matched; do
  for i in $(seq 0 15); do
    F="$W/fixtures/real_orb_$i"
    (cd "$R"; "$W/bin/benchmark_backend_$variant" "$F/input.baf64" "$F/solution.baf64" 3 "${variant}_${i}.csv")
  done
done
cat /proc/interrupts > "$R/irq_after.txt"
echo "PAIRED_BACKEND_BENCHMARK_COMPLETE LOG=$R; compile-option variants must be reported separately"
