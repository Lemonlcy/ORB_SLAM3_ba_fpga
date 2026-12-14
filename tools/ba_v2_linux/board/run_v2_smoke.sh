#!/usr/bin/env bash
# Run on the board using an isolated runtime bundle, without changing boot files.
set -Eeuo pipefail
export LC_ALL=C
[ "$#" -ge 2 ] && [ "$#" -le 3 ] || {
 echo 'Usage: run_v2_smoke.sh RUNTIME_DIRECTORY off|shadow|commit [FRAMES=60]'; exit 2;
}
R=$(readlink -f "$1")
mode=$2
frames=${3:-60}
case "$mode" in off|shadow|commit) ;; *) exit 2;; esac
if [ "$mode" = commit ]; then
 [ "${ORB_BA_V2_MAX_RESIDUAL:-}" = 1e-8 ] || {
  echo 'This experiment requires the explicitly selected ORB_BA_V2_MAX_RESIDUAL=1e-8.'; exit 2;
 }
 export ORB_BA_V2_MAX_RESIDUAL
 threshold=$ORB_BA_V2_MAX_RESIDUAL
else
 unset ORB_BA_V2_MAX_RESIDUAL
 threshold=NOT_SET
fi
case "$frames" in ''|*[!0-9]*) exit 2;; esac
[ "$frames" -ge 20 ] && [ "$frames" -le 798 ] || exit 2
W=${BA_V2_BOARD_WORKSPACE:-/ba_workspace/ba_cpu_stage_20261027_001}
[ "$(uname -m)" = aarch64 ]
[ -s "$R/bin/mono_tum" ] && [ -s "$R/lib/libg2o.so" ]
[ -s "$W/datasets/rgbd_dataset_freiburg1_xyz/rgb.txt" ]
RUN=$(mktemp -d "$W/logs/orb_v2_${mode}_XXXXXX")
echo "$RUN" > "$W/logs/latest_orb_v2_${mode}_path.txt"
echo "LOG_DIR=$RUN"
trap 'rc=$?; printf "workflow_exit_status=%s\n" "$rc" >> "$RUN/result.txt"' EXIT
export LD_LIBRARY_PATH="$R/lib:$W/lib"
export ORB_SLAM3_HEADLESS=1 ORB_BA_V2_MODE="$mode" ORB_BA_V2_DEVICE=/dev/ba_v2
unset ORB_BA_FPGA_CAPTURE_DIR
mkdir "$RUN/sequence"
head -n "$((frames + 3))" "$W/datasets/rgbd_dataset_freiburg1_xyz/rgb.txt" > "$RUN/sequence/rgb.txt"
ln -s "$W/datasets/rgbd_dataset_freiburg1_xyz/rgb" "$RUN/sequence/rgb"
cd "$RUN"
{
 echo "mode=$mode frames=$frames runtime=$R threshold=$threshold"
 uname -a
 sha256sum "$R/bin/mono_tum" "$R/lib/"*.so "$W/configs/TUM1.yaml" sequence/rgb.txt
 cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq 2>/dev/null || true
} > run_info.txt
ldd "$R/bin/mono_tum" > ldd.log 2>&1
if grep -q 'not found' ldd.log; then cat ldd.log; exit 2; fi
grep ba_v2 /proc/interrupts > irq_before.txt || true
start=$(date +%s)
set +e
"$R/bin/mono_tum" "$W/vocabulary/ORBvoc.txt" "$W/configs/TUM1.yaml" "$RUN/sequence" 2>&1 | tee run.log
status=("${PIPESTATUS[@]}")
set -e
printf 'orb_exit_status=%s\ntee_exit_status=%s\nelapsed_seconds=%s\n' \
 "${status[0]}" "${status[1]}" "$(($(date +%s) - start))" > result.txt
grep ba_v2 /proc/interrupts > irq_after.txt || true
[ "${status[0]}" = 0 ] || exit "${status[0]}"
[ "${status[1]}" = 0 ] || exit "${status[1]}"
if [ "$mode" = shadow ]; then
 grep -q '\[ba-v2\] SHADOW_CPU_RETAINED' run.log
 grep -q '\[ba-v2\] SHADOW comparison.*CPU result preserved' run.log
 ! grep -q '\[ba-v2\] COMMIT' run.log
 echo 'ORB_LINUX_FPGA_SHADOW_CALL_PASS; CPU retained; numerical acceptance NOT established.'
elif [ "$mode" = commit ]; then
 grep -q '\[ba-v2\] COMMIT.*configured_limit=1e-08' run.log
 ! grep -q '\[ba-v2\] SHADOW_CPU_RETAINED' run.log
 echo 'ORB_LINUX_FPGA_COMMIT_EXPERIMENT_PROCESS_PASS_LIMIT_1E_MINUS_8; formal numerical acceptance pending.'
else
 ! grep -q '\[ba-v2\] SHADOW_CPU_RETAINED\|\[ba-v2\] COMMIT' run.log
 echo 'ORB_V2_BUILD_CPU_MODE_PROCESS_PASS; inspect IRQ counts separately.'
fi
