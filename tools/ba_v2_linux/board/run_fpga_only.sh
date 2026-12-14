#!/bin/bash
# User-selected no-residual-gate/no-CPU-Schur-fallback Local BA experiment.
set -Eeuo pipefail
export LC_ALL=C
D=$(readlink -f "${1:?runtime}")
W=$(readlink -f "${2:?workspace}")
frames=${3:-60}
case "$frames" in ''|*[!0-9]*) exit 2;; esac
[ "$frames" -ge 20 ] && [ "$frames" -le 798 ]
R=$(mktemp -d "$W/logs/orb_fpga_only_XXXXXX")
echo "$R" > "$W/logs/latest_fpga_only_path.txt"
exec > >(tee "$R/console.log") 2>&1
trap 'rc=$?; echo workflow_exit_status=$rc >> "$R/result.txt"' EXIT
export LD_LIBRARY_PATH="$D/lib:$W/lib" ORB_SLAM3_HEADLESS=1 ORB_BA_V2_MODE=fpga_only ORB_BA_V2_DEVICE=/dev/ba_v2 ORB_BA_V2_TIMING=1 ORB_BA_V2_IO_TIMING=0
unset ORB_BA_V2_MAX_RESIDUAL ORB_BA_FPGA_CAPTURE_DIR
mkdir "$R/sequence"
head -n "$((frames+3))" "$W/datasets/rgbd_dataset_freiburg1_xyz/rgb.txt" > "$R/sequence/rgb.txt"
ln -s "$W/datasets/rgbd_dataset_freiburg1_xyz/rgb" "$R/sequence/rgb"
cd "$R"
ldd "$D/bin/mono_tum" > ldd.log
! grep -q 'not found' ldd.log
sha256sum "$D/bin/mono_tum" "$D/lib/libg2o.so" "$D/lib/libORB_SLAM3.so" "$W/configs/TUM1.yaml" sequence/rgb.txt > input_runtime_sha256.txt
grep ba_v2 /proc/interrupts > irq_before.txt
start=$(date +%s)
set +e
"$D/bin/mono_tum" "$W/vocabulary/ORBvoc.txt" "$W/configs/TUM1.yaml" "$R/sequence" 2>&1 | tee run.log
status=("${PIPESTATUS[@]}")
set -e
printf 'orb_exit_status=%s\ntee_exit_status=%s\nelapsed_seconds=%s\n' "${status[0]}" "${status[1]}" "$(($(date +%s)-start))" > result.txt
grep ba_v2 /proc/interrupts > irq_after.txt
test "${status[0]}" = 0 && test "${status[1]}" = 0
grep -q '\[ba-v2\] FPGA_ONLY_COMMIT' run.log
! grep -q '\[ba-v2\] CPU fallback:\|SHADOW_CPU_RETAINED\|SHADOW comparison' run.log
echo FPGA_ONLY_PROCESS_PASS_NO_RESIDUAL_GATE_NO_CPU_SCHUR_FALLBACK
