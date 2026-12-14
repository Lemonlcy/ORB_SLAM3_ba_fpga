#!/bin/bash
set -Eeuo pipefail
W=/ba_workspace/ba_v3_candidate007_20261102_001
P=$W/logs/phase1_single_latency_001/runtime
R=$(mktemp -d "$W/logs/orb_phase1_XXXXXX")
exec > >(tee "$R/console.log") 2>&1
trap 'rc=$?; echo workflow_exit_status=$rc >> "$R/result.txt"; dmesg > "$R/dmesg.txt"' EXIT
test "$(uname -m)" = aarch64
test -z "$(pgrep -x mono_tum || true)"
export LD_LIBRARY_PATH="$P/lib:$W/lib"
export ORB_SLAM3_HEADLESS=1 ORB_BA_V2_MODE=fpga_only ORB_BA_V2_TRANSPORT=ddr
export ORB_BA_V2_DEVICE=/dev/ba_v2 ORB_BA_V2_TIMING=1 ORB_BA_V2_IO_TIMING=0
unset ORB_BA_V2_MAX_RESIDUAL ORB_BA_FPGA_CAPTURE_DIR
mkdir "$R/sequence"
head -n 63 "$W/datasets/rgbd_dataset_freiburg1_xyz/rgb.txt" > "$R/sequence/rgb.txt"
ln -s "$W/datasets/rgbd_dataset_freiburg1_xyz/rgb" "$R/sequence/rgb"
cat /proc/interrupts > "$R/irq_before.txt"
cd "$R"
ldd "$P/bin/mono_tum" > ldd.txt
! grep -q 'not found' ldd.txt
sha256sum "$P/bin/mono_tum" "$P/lib/libg2o.so" "$P/lib/libORB_SLAM3.so" sequence/rgb.txt > runtime_inputs.sha256
"$P/bin/mono_tum" "$W/vocabulary/ORBvoc.txt" "$W/configs/TUM1.yaml" "$R/sequence" 2>&1 | tee run.log
cat /proc/interrupts > "$R/irq_after.txt"
cat /sys/module/ba_v2_platform/refcnt > "$R/module_refcnt.txt"
grep -q 'FPGA_ONLY_COMMIT' run.log
! grep -q 'CPU fallback:\|FPGA_ONLY_ERROR\|FPGA_ONLY_SOLVE_FAILED' run.log
full_count=$(grep -c 'pack_mode=full' run.log || true)
patch_count=$(grep -c 'pack_mode=lambda_patch' run.log || true)
commit_count=$(grep -c 'FPGA_ONLY_COMMIT' run.log || true)
printf 'commit_count=%s\nfull_count=%s\nlambda_patch_count=%s\n' "$commit_count" "$full_count" "$patch_count" | tee "$R/pack_modes.txt"
echo 'PHASE1_ORB60_PASS; fpga_only, LM pack modes recorded, no residual gate, no CPU fallback' | tee "$R/result.txt"
