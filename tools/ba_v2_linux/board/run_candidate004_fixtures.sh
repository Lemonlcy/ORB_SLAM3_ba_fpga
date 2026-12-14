#!/usr/bin/env bash
# Run only AFTER the operator has confirmed candidate004 was loaded and bound.
# Does not load PL, alter DT, mount media, or load/unload a kernel module.
set -Eeuo pipefail
export LC_ALL=C PATH=/usr/sbin:/usr/bin:/sbin:/bin
[ "$#" = 2 ] || { echo 'Usage: SCRIPT RUNTIME DEPLOYMENT_RECEIPT'; exit 2; }
D=$(readlink -f "$1")
RECEIPT=$(readlink -f "$2")
[ "$(uname -m)" = aarch64 ] && [ "$(id -u)" = 0 ]
test -f "$RECEIPT"
grep -qx 'candidate=004' "$RECEIPT"
grep -qx 'bit_sha256=ded3757b31b2ca1a399faeb84de0f5caf7196ee9f997677ed564ee7574866374' "$RECEIPT"
grep -qx 'controlled_boot_confirmed=yes' "$RECEIPT"
# An operator-created receipt is provenance, not a hardware attestation register.
W=${BA_V2_BOARD_WORKSPACE:-/ba_workspace/ba_cpu_stage_20261027_001}
RUN=$(mktemp -d "$W/logs/v3c004_fixture_XXXXXX")
exec > >(tee "$RUN/console.log") 2>&1
trap 'rc=$?; echo exit_status=$rc > "$RUN/result.txt"' EXIT
echo RUN_DIR="$RUN"
cp "$RECEIPT" "$RUN/deployment_receipt.txt"
uname -a
export LD_LIBRARY_PATH="$D/lib:$W/lib"
(cd "$D"; sha256sum -c SHA256SUMS)
unset ORB_BA_FPGA_CAPTURE_DIR ORB_BA_V2_MAX_RESIDUAL
# Start with the original submission path. Toggle optimizations only in a
# subsequent separately logged run after this baseline passes.
export ORB_BA_V2_MODE=shadow ORB_BA_V2_COMBINED_SUBMIT=0
for mode in probe features scratch exclusive bounds irq; do
 "$D/bin/driver_check" "$mode" /dev/ba_v2 > "$RUN/driver_$mode.log" 2>&1
done
grep ba_v2 /proc/interrupts > "$RUN/irq_before.txt"
i=0
while IFS=$'\t' read -r input solution; do
 "$D/bin/ba_v2_fixture" device "$D/fixtures/captures/$input" "$D/fixtures/captures/$solution" \
  /dev/ba_v2 "$RUN/case_$i.hex" metrics 1 736 > "$RUN/case_$i.log" 2>&1
 cmp "$RUN/case_$i.hex" "$D/baseline_v2/golden16/case_$i.hex"
 echo REAL_INPUT_V2_GOLDEN_BITWISE_PASS case="$i"
 i=$((i+1))
done < "$D/fixtures/cases.tsv"
test "$i" = 16
for name in n0_m1 d0_n1 block_exact240 block_tail243; do
 "$D/bin/ba_v2_fixture" device "$D/fixtures/synthetic/$name.input.baf64" \
  "$D/fixtures/synthetic/$name.solution.baf64" /dev/ba_v2 "$RUN/$name.hex" metrics 1 736 > "$RUN/$name.log" 2>&1
 cmp "$RUN/$name.hex" "$D/fixtures/synthetic/$name.expected.hex"
 echo SYNTHETIC_EXACT_REFERENCE_PASS case="$name"
done
input=$(head -n 1 "$D/fixtures/cases.tsv" | cut -f1)
solution=$(head -n 1 "$D/fixtures/cases.tsv" | cut -f2)
for chunk in 127 13; do
 "$D/bin/ba_v2_fixture" device "$D/fixtures/captures/$input" "$D/fixtures/captures/$solution" \
  /dev/ba_v2 "$RUN/chunk_$chunk.hex" metrics 2 "$chunk" > "$RUN/chunk_$chunk.log" 2>&1
 for n in 0 1; do cmp "$RUN/chunk_$chunk.hex.$n" "$D/baseline_v2/golden16/case_0.hex"; done
done
set +e
BA_V2_FIXTURE_TIMEOUT_MS=1 "$D/bin/ba_v2_fixture" device "$D/fixtures/captures/$input" "$D/fixtures/captures/$solution" \
 /dev/ba_v2 "$RUN/timeout_candidate.hex" metrics 1 736 > "$RUN/timeout.log" 2>&1
timeout_rc=$?
"$D/bin/ba_v2_fixture" device "$D/fixtures/captures/$input" "$D/fixtures/captures/$solution" \
 /dev/ba_v2 "$RUN/cancel_candidate.hex" metrics 1 736 2 > "$RUN/cancel.log" 2>&1
cancel_rc=$?
set -e
test "$timeout_rc" != 0 && test "$cancel_rc" != 0
grep -qi timeout "$RUN/timeout.log"
grep -qi cancel "$RUN/cancel.log"
test ! -e "$RUN/timeout_candidate.hex" && test ! -e "$RUN/cancel_candidate.hex"
"$D/bin/driver_check" format_error /dev/ba_v2 > "$RUN/format_error.log" 2>&1
"$D/bin/ba_v2_fixture" device "$D/fixtures/captures/$input" "$D/fixtures/captures/$solution" \
 /dev/ba_v2 "$RUN/after_faults.hex" metrics 1 736 > "$RUN/after_faults.log" 2>&1
cmp "$RUN/after_faults.hex" "$D/baseline_v2/golden16/case_0.hex"
"$D/bin/driver_check" probe /dev/ba_v2 > "$RUN/final_probe.log"
grep ba_v2 /proc/interrupts > "$RUN/irq_idle_1.txt"
sleep 2
grep ba_v2 /proc/interrupts > "$RUN/irq_idle_2.txt"
cmp "$RUN/irq_idle_1.txt" "$RUN/irq_idle_2.txt"
echo V3_C004_FIXTURE_FUNCTIONAL_PASS_FORMAL_PRECISION_PENDING
