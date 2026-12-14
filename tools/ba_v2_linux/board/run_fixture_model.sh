#!/usr/bin/env bash
# Explicit SOFTWARE MODEL regression on saved data, not Linux FPGA testing.
set -Eeuo pipefail
export LC_ALL=C
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
RUN=$(mktemp -d "$ROOT/logs/fixture_model_XXXXXX")
exec > >(tee "$RUN/console.log") 2>&1
trap 'rc=$?; printf "exit_status=%s\n" "$rc" > "$RUN/result.txt"; printf "EXIT=%s LOG_DIR=%s\n" "$rc" "$RUN"' EXIT
echo 'SOFTWARE_MODEL_ONLY: no device, MMIO, or PL access'
count=0
while IFS=$'\t' read -r input solution; do
 "$ROOT/bin/ba_v2_fixture" test "$ROOT/fixtures/captures/$input" "$ROOT/fixtures/captures/$solution"
 count=$((count+1))
done < "$ROOT/fixtures/cases.tsv"
[ "$count" = 16 ]
echo 'SAVED_16_FIXTURE_SOFTWARE_MODEL_PASS; not a Linux FPGA replay.'
