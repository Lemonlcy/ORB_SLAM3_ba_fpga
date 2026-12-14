#!/usr/bin/env bash
# Only run FPGA modes after Linux fixture / IRQ / recovery tests are accepted.
set -euo pipefail
[ "$#" -eq 3 ] || { echo 'Usage: run_orb_v2.sh off|shadow|commit SETTINGS SEQUENCE' >&2; exit 2; }
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
mode=$1;settings=$(readlink -f "$2");sequence=$(readlink -f "$3")
case "$mode" in off|shadow|commit) ;; *) exit 2;; esac
build=$(readlink -f "${BA_V2_ORB_BUILD_DIR:-$HOME/orb_ba_v2_build}")
[ -f "$build/bin/mono_tum" ] && [ -f "$sequence/rgb.txt" ] && [ -f "$settings" ] || { echo 'Missing build/settings/sequence.' >&2; exit 2; }
if [ "$mode" = commit ]; then
 [ -n "${ORB_BA_V2_MAX_RESIDUAL:-}" ] || { echo 'No numerical threshold: commit prohibited; use shadow.' >&2; exit 2; }
 if [ -n "${ORB_BA_FPGA_CAPTURE_DIR:-}" ]; then echo 'CPU capture forces shadow behavior; unset capture directory before commit.' >&2; exit 2; fi
fi
export ORB_BA_V2_MODE="$mode"
export LD_LIBRARY_PATH="$build/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
mkdir -p "$root/Data"
run=$(mktemp -d "$root/Data/BA_v2_${mode}_$(date +%Y%m%d_%H%M%S)_XXXXXX")
{
 printf 'mode=%s\ndevice=%s\nresidual_limit=%s\n' "$mode" "${ORB_BA_V2_DEVICE:-/dev/ba_v2}" "${ORB_BA_V2_MAX_RESIDUAL:-NOT_SET}"
 uname -a
 git -C "$root" rev-parse HEAD
 sha256sum "$build/bin/mono_tum" "$build/lib/libg2o.so" "$settings"
 ldd "$build/bin/mono_tum"
} > "$run/run_info.txt"
echo "Run directory: $run"
cd "$run"
set +e
"$build/bin/mono_tum" "$root/Vocabulary/ORBvoc.txt" "$settings" "$sequence" 2>&1 | tee run.log
result=("${PIPESTATUS[@]}")
set -e
printf 'process=%s\ntee=%s\n' "${result[0]}" "${result[1]}" > exit_status.txt
[ "${result[0]}" -eq 0 ] || exit "${result[0]}"
[ "${result[1]}" -eq 0 ] || exit "${result[1]}"
echo 'PROCESS EXIT 0; inspect numeric/trajectory and fallback logs separately.'
