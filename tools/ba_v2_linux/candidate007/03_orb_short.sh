#!/bin/bash
# Explicit user invocation only, after Linux fixture regression passes.
set -Eeuo pipefail
test "$(uname -m)" = aarch64
W=$(cd "$(dirname "$0")/.." && pwd)
frames=${1:-60}; case "$frames" in ''|*[!0-9]*) exit 2;; esac
test "$frames" -ge 20 && test "$frames" -le 798
R=$(mktemp -d "$W/logs/orb_ddr_XXXXXX")
exec > >(tee "$R/console.log") 2>&1
trap 'rc=$?; echo workflow_exit_status=$rc >> "$R/result.txt"; dmesg > "$R/dmesg.txt"' EXIT
export LD_LIBRARY_PATH="$W/lib" ORB_SLAM3_HEADLESS=1 ORB_BA_V2_MODE=fpga_only ORB_BA_V2_TRANSPORT=ddr ORB_BA_V2_DEVICE=/dev/ba_v2 ORB_BA_V2_TIMING=1 ORB_BA_V2_IO_TIMING=0
unset ORB_BA_V2_MAX_RESIDUAL ORB_BA_FPGA_CAPTURE_DIR
mkdir "$R/sequence"
head -n "$((frames+3))" "$W/datasets/rgbd_dataset_freiburg1_xyz/rgb.txt" > "$R/sequence/rgb.txt"
ln -s "$W/datasets/rgbd_dataset_freiburg1_xyz/rgb" "$R/sequence/rgb"
cd "$R"
ldd "$W/bin/mono_tum" > ldd.txt; ! grep -q 'not found' ldd.txt
sha256sum "$W/bin/mono_tum" "$W/lib/libg2o.so" "$W/lib/libORB_SLAM3.so" "$W/configs/TUM1.yaml" sequence/rgb.txt > runtime_inputs.sha256
"$W/bin/mono_tum" "$W/vocabulary/ORBvoc.txt" "$W/configs/TUM1.yaml" "$R/sequence" 2>&1 | tee run.log
grep -q 'FPGA_ONLY_COMMIT' run.log
! grep -q 'CPU fallback:\|FPGA_ONLY_ERROR\|FPGA_ONLY_SOLVE_FAILED' run.log
echo 'ORB_DDR_PROCESS_PASS; no residual gate, no Local BA CPU fallback; not formal trajectory acceptance'
