#!/usr/bin/env bash
set -Eeuo pipefail
export LC_ALL=C
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
export LD_LIBRARY_PATH="$ROOT/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export ORB_BA_V2_MODE=off ORB_SLAM3_HEADLESS=1
unset ORB_BA_FPGA_CAPTURE_DIR
case "$(uname -m)" in aarch64) ;; *) echo 'Run on AXU15EG'; exit 2;; esac
case "${1:-smoke}" in
 smoke) SEQ="$ROOT/data/tum_mono_smoke_120";;
 full) SEQ="$ROOT/datasets/rgbd_dataset_freiburg1_xyz";;
 *) echo 'Usage: run_cpu_baseline.sh smoke|full'; exit 2;;
esac
RUN=$(mktemp -d "$ROOT/logs/cpu_${1:-smoke}_XXXXXX")
cd "$RUN"
printf 'CPU_ONLY HEADLESS=1 SEQUENCE=%s LOG_DIR=%s\n' "$SEQ" "$RUN"
uname -a > system.txt
sha256sum "$ROOT/bin/mono_tum" "$ROOT/lib/"*.so* > elf_sha256.txt
ldd "$ROOT/bin/mono_tum" > ldd.log 2>&1
if grep -q 'not found' ldd.log; then cat ldd.log; echo 'Missing libraries'; exit 2; fi
set +e
"$ROOT/bin/mono_tum" "$ROOT/vocabulary/ORBvoc.txt" "$ROOT/configs/TUM1.yaml" "$SEQ" 2>&1 | tee run.log
status=("${PIPESTATUS[@]}")
set -e
printf 'orb_exit_status=%s\ntee_exit_status=%s\n' "${status[0]}" "${status[1]}" > result.txt
echo "LOG_DIR=$RUN ORB_EXIT=${status[0]}"
if [ "${status[0]}" != 0 ]; then
 echo 'CPU run failed. Preserve log/core; do not treat trajectory output alone as success.'
 exit "${status[0]}"
fi
[ "${status[1]}" = 0 ] || exit "${status[1]}"
echo 'CPU_SEQUENCE_PROCESS_EXIT_0; this is not FPGA validation or trajectory accuracy acceptance.'
