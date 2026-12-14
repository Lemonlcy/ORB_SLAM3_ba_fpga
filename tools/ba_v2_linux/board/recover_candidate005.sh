#!/bin/bash
# Run after candidate005 identity/binding/replay gates, never loads hardware.
set -Eeuo pipefail
D=$(readlink -f "${1:?runtime}")
R=${2:?new output directory}
mkdir "$R"
export LD_LIBRARY_PATH="$D/lib" ORB_BA_V2_COMBINED_SUBMIT=0
I="$D/fixtures/prefix_877/input.baf64"
S="$D/fixtures/prefix_877/solution.baf64"
for mode in cancel timeout format_error; do
 set +e
 if [ "$mode" = cancel ]; then
  "$D/bin/ba_v2_fixture" device "$I" "$S" /dev/ba_v2 "$R/cancel.hex" metrics 1 13 2 > "$R/cancel.log" 2>&1
 elif [ "$mode" = timeout ]; then
  BA_V2_FIXTURE_TIMEOUT_MS=1 "$D/bin/ba_v2_fixture" device "$I" "$S" /dev/ba_v2 "$R/timeout.hex" metrics 1 1 > "$R/timeout.log" 2>&1
 else
  "$D/bin/driver_check" format_error /dev/ba_v2 > "$R/format_error.log" 2>&1
 fi
 rc=$?
 set -e
 echo "$mode exit_status=$rc" >> "$R/results.txt"
 if [ "$mode" = format_error ]; then test "$rc" = 0; else test "$rc" != 0; grep -qi "$mode" "$R/$mode.log"; test ! -e "$R/$mode.hex"; fi
 "$D/bin/driver_check" probe /dev/ba_v2 > "$R/${mode}_state.log"
 "$D/bin/ba_v2_fixture" device "$I" "$S" /dev/ba_v2 "$R/after_$mode.hex" metrics 2 127 > "$R/after_$mode.log" 2>&1
 for n in 0 1; do cmp "$R/after_$mode.hex.$n" <(tr -d '\r' < "$D/fixtures/prefix_877/baremetal.hex"); done
done
grep ba_v2 /proc/interrupts > "$R/irq1.txt"
sleep 2
grep ba_v2 /proc/interrupts > "$R/irq2.txt"
cmp "$R/irq1.txt" "$R/irq2.txt"
echo RECOVERY_FUNCTIONAL_TEST_PASS_FORMAL_PRECISION_PENDING
