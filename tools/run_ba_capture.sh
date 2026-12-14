#!/usr/bin/env bash
set -euo pipefail
if [ "$#" -lt 4 ]; then
  echo "Usage: bash $0 baseline|capture euroc|kitti|tum_vi|tum_rgbd|tum_mono SETTINGS SEQUENCE [TIMESTAMPS_OR_ASSOCIATIONS]" >&2
  exit 2
fi
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
mode=$1; dataset=$2; settings=$(readlink -f "$3"); sequence=$(readlink -f "$4")
debug=${BA_CAPTURE_GDB:-0}
segfault_trace=${BA_CAPTURE_SEGFAULT_TRACE:-0}
case "$debug" in 0|1) ;; *) echo 'BA_CAPTURE_GDB must be 0 or 1.' >&2; exit 2 ;; esac
case "$segfault_trace" in 0|1) ;; *) echo 'BA_CAPTURE_SEGFAULT_TRACE must be 0 or 1.' >&2; exit 2 ;; esac
if [ "$debug" = 1 ] && [ "$segfault_trace" = 1 ]; then
  echo 'Choose GDB or catchsegv diagnostics, not both.' >&2; exit 2
fi
if [ "$segfault_trace" = 1 ] && ! command -v catchsegv >/dev/null 2>&1; then
  echo 'catchsegv not found in this VM. Report: command -v catchsegv; cat /proc/sys/kernel/core_pattern' >&2; exit 2
fi
if [ "$debug" = 1 ] && ! command -v gdb >/dev/null 2>&1; then
  echo 'GDB not found. Install gdb in the VM, then repeat this command.' >&2; exit 2
fi
build=$(readlink -f "${BA_CAPTURE_BUILD_DIR:-$root/build_ba_capture_cpu}")
case "$mode" in baseline|capture) ;; *) echo 'Mode must be baseline or capture.' >&2; exit 2 ;; esac
case "$dataset" in euroc|kitti|tum_vi|tum_rgbd|tum_mono) ;; *) echo 'Unsupported visual example.' >&2; exit 2 ;; esac
if [ "$dataset" = tum_mono ]; then
  exe="$build/bin/mono_tum"
elif [ "$dataset" = tum_rgbd ]; then
  exe="$build/bin/rgbd_tum"
else
  exe="$build/bin/stereo_$dataset"
fi
vocab="$root/Vocabulary/ORBvoc.txt"
for file in "$settings" "$vocab" "$exe"; do
  [ -f "$file" ] || { echo "Missing file: $file" >&2; exit 2; }
done
[ -d "$sequence" ] || { echo "Missing sequence directory: $sequence" >&2; exit 2; }
args=("$vocab" "$settings" "$sequence")
if [ "$dataset" = tum_mono ]; then
  [ "$#" -eq 4 ] || { echo 'TUM monocular reads rgb.txt; no association argument is needed.' >&2; exit 2; }
  [ -f "$sequence/rgb.txt" ] && [ -d "$sequence/rgb" ] || {
    echo 'TUM monocular requires rgb.txt and rgb/.' >&2; exit 2; }
elif [ "$dataset" = tum_rgbd ]; then
  [ "$#" -eq 5 ] || { echo 'TUM RGB-D requires an RGB/depth association file.' >&2; exit 2; }
  association=$(readlink -f "$5")
  [ -f "$association" ] && [ -d "$sequence/rgb" ] && [ -d "$sequence/depth" ] || {
    echo 'TUM RGB-D needs rgb/, depth/ and an association file.' >&2; exit 2; }
  args+=("$association")
elif [ "$dataset" != kitti ]; then
  [ "$#" -eq 5 ] || { echo 'EuRoC/TUM-VI requires timestamp file.' >&2; exit 2; }
  times=$(readlink -f "$5")
  [ -f "$times" ] || { echo 'Timestamp file not found.' >&2; exit 2; }
  [ -d "$sequence/mav0/cam0/data" ] && [ -d "$sequence/mav0/cam1/data" ] || {
    echo 'Sequence must contain mav0/cam0/data and mav0/cam1/data.' >&2; exit 2; }
  if [ "$dataset" = tum_vi ]; then
    # This repository's TUM-VI example takes left/right folders separately.
    args=("$vocab" "$settings" "$sequence/mav0/cam0/data" "$sequence/mav0/cam1/data" "$times")
  else
    args+=("$times")
  fi
else
  [ "$#" -eq 4 ] || { echo 'KITTI does not take a separate timestamp argument.' >&2; exit 2; }
  [ -f "$sequence/times.txt" ] && [ -d "$sequence/image_0" ] && [ -d "$sequence/image_1" ] || {
    echo 'KITTI sequence must contain times.txt, image_0 and image_1.' >&2; exit 2; }
fi
grep -q '^ORB_SLAM3_CAPTURE_CPU_REFERENCE:BOOL=ON' "$build/CMakeCache.txt"
grep -q '^ORB_SLAM3_SCHUR_FPGA:BOOL=OFF' "$build/CMakeCache.txt"
if grep -q 'DG2O_USE_SCHUR_FPGA' "$build/compile_commands.json"; then
  echo 'Legacy FPGA macro present; rebuild the CPU reference.' >&2; exit 1
fi
# Every invocation gets a new directory; old captures are never overwritten.
mkdir -p "$root/Data"
run=$(mktemp -d "$root/Data/BA_${mode}_$(date +%Y%m%d_%H%M%S)_XXXXXX")
unset ORB_BA_FPGA_CAPTURE_DIR ORB_BA_FPGA_CAPTURE_MAX
if [ "$mode" = capture ]; then
  export ORB_BA_FPGA_CAPTURE_DIR="$run/records"
  export ORB_BA_FPGA_CAPTURE_MAX=${BA_CAPTURE_MAX:-16}
  mkdir "$ORB_BA_FPGA_CAPTURE_DIR"
fi
export LD_LIBRARY_PATH="$build/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
{
  printf 'mode=%s\ndataset=%s\n' "$mode" "$dataset"
  printf 'gdb=%s\n' "$debug"
  printf 'catchsegv=%s\n' "$segfault_trace"
  printf 'command='; printf '%q ' "$exe" "${args[@]}"; printf '\n'
  printf 'capture_dir=%s\ncapture_max=%s\n' "${ORB_BA_FPGA_CAPTURE_DIR:-disabled}" "${ORB_BA_FPGA_CAPTURE_MAX:-disabled}"
  git -C "$root" rev-parse HEAD
  sha256sum "$exe" "$build/lib/libORB_SLAM3.so" "$build/lib/libg2o.so" "$settings"
  ldd "$exe"
} > "$run/run_info.txt"
echo "Run directory: $run"
cd "$run" # Trajectories and existing user statistics stay with this run.
launcher=("$exe" "${args[@]}")
if [ "$debug" = 1 ]; then
  # Reuse the failing executable. No rebuild or algorithm change is needed.
  # A signal stop remains a failure via -return-child-result.
  launcher=(gdb -q -batch -return-child-result
    -ex 'set pagination off' -ex 'set confirm off'
    -ex 'set print thread-events off'
    -ex 'set logging file gdb_backtrace.log' -ex 'set logging overwrite on' -ex 'set logging on'
    -ex 'handle SIGPIPE nostop noprint pass'
    -ex 'handle SIGSEGV stop print nopass'
    -ex run -ex 'bt 20' -ex 'thread apply all bt 10' -ex 'info registers' -ex 'info sharedlibrary'
    -ex 'set logging off'
    --args "$exe" "${args[@]}")
elif [ "$segfault_trace" = 1 ]; then
  # Native glibc signal diagnostics, independent of GDB's unwinder.
  launcher=(catchsegv "$exe" "${args[@]}")
fi
set +e
"${launcher[@]}" 2>&1 | tee run.log
result=("${PIPESTATUS[@]}")
set -e
printf 'launcher_exit=%s\ntee_exit=%s\ngdb=%s\ncatchsegv=%s\n' "${result[0]}" "${result[1]}" "$debug" "$segfault_trace" > exit_status.txt
if [ "${result[0]}" -ne 0 ]; then
  echo "Run FAILED (launcher exit ${result[0]}). Evidence: $run/run.log and exit_status.txt" >&2
  exit "${result[0]}"
fi
if [ "${result[1]}" -ne 0 ]; then
  echo "Log write FAILED. Inspect $run." >&2
  exit "${result[1]}"
fi
echo 'PROCESS EXIT PASS (code 0); numeric/trajectory acceptance is a separate check.'
if [ "$mode" = capture ]; then
  count=$(find records -maxdepth 1 -name '*.input.baf64' | wc -l)
  echo "Captured input records: $count"
  if [ "$count" -eq 0 ]; then
    echo 'No qualifying LM trial captured. Inspect tracking/Local BA in run.log; do not report success.' >&2
    exit 3
  fi
fi
