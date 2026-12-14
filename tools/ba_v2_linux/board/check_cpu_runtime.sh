#!/usr/bin/env bash
set -Eeuo pipefail
export LC_ALL=C
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
export LD_LIBRARY_PATH="$ROOT/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export ORB_BA_V2_MODE=off ORB_SLAM3_HEADLESS=1
unset ORB_BA_FPGA_CAPTURE_DIR
RUN=$(mktemp -d "$ROOT/logs/cpu_check_XXXXXX")
exec > >(tee "$RUN/console.log") 2>&1
trap 'rc=$?; printf "exit_status=%s\n" "$rc" > "$RUN/result.txt"; printf "EXIT=%s LOG_DIR=%s\n" "$rc" "$RUN"' EXIT
echo "CPU_RUNTIME_CHECK ROOT=$ROOT"
uname -a
case "$(uname -m)" in aarch64) ;; *) echo 'Run this on the AXU15EG, not the VM'; exit 2;; esac
ldd "$ROOT/bin/mono_tum" > "$RUN/ldd.log" 2>&1
cat "$RUN/ldd.log"
if grep -q 'not found' "$RUN/ldd.log"; then echo 'Missing libraries; no ORB run'; exit 2; fi
set +e
"$ROOT/bin/mono_tum" > "$RUN/usage.log" 2>&1
rc=$?
set -e
cat "$RUN/usage.log"
[ "$rc" = 1 ] || { echo "Unexpected usage-test exit=$rc (expected 1)"; exit 2; }
echo 'CPU_LOADER_USAGE_PASS; no dataset or FPGA run performed.'
