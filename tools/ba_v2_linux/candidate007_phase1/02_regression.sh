#!/bin/bash
set -Eeuo pipefail
W=/ba_workspace/ba_v3_candidate007_20261102_001
P=$W/logs/phase1_single_latency_001/runtime
R=$(mktemp -d "$W/logs/phase1_regression_XXXXXX")
exec > >(tee "$R/console.log") 2>&1
trap 'rc=$?; echo exit_status=$rc > "$R/result.txt"' EXIT
export LD_LIBRARY_PATH="$P/lib:$W/lib"
for i in $(seq 0 15); do
  F="$W/fixtures/real_orb_$i"
  "$P/bin/ba_ddr_fixture" capture /dev/ba_v2 "$F/input.baf64" "$F/solution.baf64" \
    "$F/baremetal.hex" 0 0 1 "$R/real_$i"
done
cat /sys/module/ba_v2_platform/refcnt > "$R/module_refcnt.txt"
echo PHASE1_16_REAL_WORD_EXACT_REGRESSION_PASS
