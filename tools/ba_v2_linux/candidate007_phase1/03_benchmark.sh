#!/bin/bash
set -Eeuo pipefail
W=/ba_workspace/ba_v3_candidate007_20261102_001
P=$W/logs/phase1_single_latency_001/runtime
R=$(mktemp -d "$W/logs/phase1_benchmark_XXXXXX")
exec > >(tee "$R/console.log") 2>&1
trap 'rc=$?; echo exit_status=$rc > "$R/result.txt"' EXIT
export LD_LIBRARY_PATH="$P/lib:$W/lib" ORB_BA_V2_TRANSPORT=ddr ORB_BA_V2_DEVICE=/dev/ba_v2
for mode in full incremental; do
  if test "$mode" = incremental; then export ORB_BA_V2_BENCH_INCREMENTAL=1; else unset ORB_BA_V2_BENCH_INCREMENTAL; fi
  for i in $(seq 0 15); do
    F="$W/fixtures/real_orb_$i"
    (cd "$R"; "$P/bin/benchmark_backend_phase1" "$F/input.baf64" "$F/solution.baf64" 5 "${mode}_${i}.csv")
  done
done
cat /sys/module/ba_v2_platform/refcnt > "$R/module_refcnt.txt"
echo PHASE1_FULL_AND_INCREMENTAL_BENCHMARK_PASS
