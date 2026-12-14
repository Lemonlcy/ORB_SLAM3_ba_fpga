#!/bin/bash
set -Eeuo pipefail
test "$(uname -m)" = aarch64 && test "$(id -u)" = 0
W=$(cd "$(dirname "$0")/.." && pwd)
R=$(mktemp -d "$W/logs/ddr_regression_XXXXXX")
exec > >(tee "$R/console.log") 2>&1
trap 'rc=$?; echo exit_status=$rc > "$R/result.txt"; dmesg > "$R/dmesg_after.txt"' EXIT
export LD_LIBRARY_PATH="$W/lib"
"$W/bin/ba_ddr_fixture" info /dev/ba_v2
cat /proc/interrupts > "$R/irq_before.txt"
replay() {
  local case=$1 route=$2 flags=$3
  "$W/bin/ba_ddr_fixture" replay /dev/ba_v2 "$W/fixtures/$case" "$route" "$flags" 2 "$R/${case}_r${route}_f${flags}"
}
for case in n0 prefix_1 prefix_877; do
  for route in 1 2; do for flags in 0 1; do replay "$case" "$route" "$flags"; done; done
done
for i in $(seq 0 15); do
  for flags in 0 1; do
    routes=2; test "$i" -ge 10 || routes='1 2'
    for route in $routes; do
      F="$W/fixtures/real_orb_$i"
      "$W/bin/ba_ddr_fixture" capture /dev/ba_v2 "$F/input.baf64" "$F/solution.baf64" "$F/baremetal.hex" "$route" "$flags" 2 "$R/real_${i}_r${route}_f${flags}"
    done
  done
done
for case in output240 output243 m2_max degree64 general_max; do
  routes=2; case "$case" in output*|m2_max) routes='1 2';; esac
  for route in $routes; do for flags in 0 1; do replay "$case" "$route" "$flags"; done; done
done
"$W/bin/ba_ddr_lifecycle" /dev/ba_v2 "$W/fixtures/real_orb_10" | tee "$R/lifecycle.log"
irqcount() { awk '/ba_v2/{for(i=2;i<=NF && $i ~ /^[0-9]+$/;i++)s+=$i}END{print s+0}' /proc/interrupts; }
before=$(irqcount); sleep 2; after=$(irqcount)
echo "IDLE_IRQ before=$before after=$after"; test "$before" = "$after"
cat /proc/interrupts > "$R/irq_after.txt"
echo "LINUX_DDR_WORD_AND_LIFECYCLE_REGRESSION_PASS LOG=$R FORMAL_PRECISION_NOT_ACCEPTED"
