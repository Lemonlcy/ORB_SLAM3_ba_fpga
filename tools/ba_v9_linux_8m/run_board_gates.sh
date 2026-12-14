#!/usr/bin/env bash
# Run only after module identity/vermagic/DT checks and an approved tmpfs load.
set -euo pipefail

if [[ ${1:-} != --confirm-v9-runtime || $# -ne 12 ]]; then
  echo "usage: $0 --confirm-v9-runtime BIN_DIR GOOD_PAYLOAD GOOD_GOLD M N E U NONPD_PAYLOAD NONPD_GOLD LOG_DIR RUN_LABEL" >&2
  exit 2
fi

BIN=$2
GOOD_PAYLOAD=$3
GOOD_GOLD=$4
M=$5
N=$6
E=$7
U=$8
NONPD_PAYLOAD=$9
NONPD_GOLD=${10}
LOG=${11}
RUN_LABEL=${12}
MODE=${V9_GATE_MODE:-smoke}

case "$MODE" in
  smoke|full) ;;
  *) echo "V9_GATE_MODE must be smoke or full" >&2; exit 2 ;;
esac

test -x "$BIN/ba_v8_test"
test -x "$BIN/ba_v9_dual_test"
test -s "$BIN/ba_v8.ko"
test -n "$RUN_LABEL"
test ! -e "$LOG"
mkdir -p "$LOG"
exec > >(tee "$LOG/board_gates.log") 2>&1

run_logged() {
  local name=$1 marker=$2
  shift 2
  "$@" 2>&1 | tee "$LOG/$name.log"
  grep -Fq "$marker" "$LOG/$name.log"
}

irq_total() {
  awk '/ba_v8|ba-v8/ {
         found=1;
         for (i=2; i<=NF && $i ~ /^[0-9]+$/; ++i) sum += $i;
       }
       END { if (!found) exit 3; print sum+0; }' /proc/interrupts
}

require_drained() {
  local file=$1 line
  line=$(grep '^cmd=' "$file" | tail -n 1)
  if [[ ! $line =~ cmd=([0-9]+)/([0-9]+)[[:space:]]cpl=([0-9]+)/([0-9]+) ]]; then
    echo "cannot parse queue counters from $file" >&2
    return 1
  fi
  [[ ${BASH_REMATCH[1]} == "${BASH_REMATCH[2]}" &&
     ${BASH_REMATCH[3]} == "${BASH_REMATCH[4]}" ]]
}

date -u +%FT%TZ
uname -a
printf 'mode=%s label=%s\n' "$MODE" "$RUN_LABEL"
sha256sum "$BIN/ba_v8.ko" "$BIN/ba_v8_test" "$BIN/ba_v9_dual_test" \
          "$GOOD_PAYLOAD" "$GOOD_GOLD" "$NONPD_PAYLOAD" "$NONPD_GOLD" \
  | tee "$LOG/input_and_binary_sha256.txt"

if [[ $MODE == full ]]; then
  : "${V9_RUNTIME_MANIFEST:?full mode requires V9_RUNTIME_MANIFEST}"
  : "${V9_EXPECTED_BIT_SHA256:?full mode requires V9_EXPECTED_BIT_SHA256}"
  : "${V9_DUAL_PAYLOAD_B:?full mode requires a distinct valid B payload}"
  : "${V9_DUAL_GOLD_B:?full mode requires the B golden output}"
  : "${V9_LARGE_CASES_TSV:?full mode requires V9_LARGE_CASES_TSV}"
  : "${V9_RTL_NEGATIVE_EVIDENCE:?full mode requires separate RTL-negative evidence}"
  test -s "$V9_RUNTIME_MANIFEST"
  test -s "$V9_DUAL_PAYLOAD_B"
  test -s "$V9_DUAL_GOLD_B"
  test -s "$V9_LARGE_CASES_TSV"
  test -s "$V9_RTL_NEGATIVE_EVIDENCE"
  test "$(sha256sum "$GOOD_PAYLOAD" | cut -d' ' -f1)" != \
       "$(sha256sum "$V9_DUAL_PAYLOAD_B" | cut -d' ' -f1)"
  test "$(sha256sum "$GOOD_GOLD" | cut -d' ' -f1)" != \
       "$(sha256sum "$V9_DUAL_GOLD_B" | cut -d' ' -f1)"
  [[ $V9_EXPECTED_BIT_SHA256 =~ ^[0-9a-fA-F]{64}$ ]]
  grep -Fxq 'PL_RELEASE=V9' "$V9_RUNTIME_MANIFEST"
  grep -Fxiq "PL_BIT_SHA256=$V9_EXPECTED_BIT_SHA256" "$V9_RUNTIME_MANIFEST"
  for key in XSA_SHA256 BOOT_SOURCE KERNEL_UNAME DTB_SHA256; do
    grep -Eq "^${key}=.+" "$V9_RUNTIME_MANIFEST"
  done
  for key in XSA_SHA256 DTB_SHA256; do
    value=$(sed -n "s/^${key}=//p" "$V9_RUNTIME_MANIFEST")
    [[ $value =~ ^[0-9a-fA-F]{64}$ ]]
  done
  grep -Fxq 'V9_RTL_NEGATIVE_PASS' "$V9_RTL_NEGATIVE_EVIDENCE"
  test "$(sed -n 's/^KERNEL_UNAME=//p' "$V9_RUNTIME_MANIFEST")" = "$(uname -r)"
  sha256sum "$V9_RUNTIME_MANIFEST" "$V9_DUAL_PAYLOAD_B" "$V9_DUAL_GOLD_B" \
            "$V9_LARGE_CASES_TSV" "$V9_RTL_NEGATIVE_EVIDENCE" \
    | tee "$LOG/full_gate_input_sha256.txt"
  grep -E 'ba_v8|ba-v8' /proc/interrupts > "$LOG/interrupts_before.txt"
  IRQ_BEFORE=$(irq_total)
fi

run_logged info_before V9_INFO_RESULT=PASS "$BIN/ba_v8_test" info

echo '=== valid baseline ==='
run_logged baseline V9_SINGLE_RESULT=PASS \
  "$BIN/ba_v8_test" run "$GOOD_PAYLOAD" "$GOOD_GOLD" "$M" "$N" "$E" "$U"

if [[ $MODE == full ]]; then
  echo '=== copy-mode parity baseline ==='
  run_logged baseline_copy V9_SINGLE_RESULT=PASS \
    "$BIN/ba_v8_test" run "$GOOD_PAYLOAD" "$GOOD_GOLD" "$M" "$N" "$E" "$U" \
    0 0 0 1 0 user copy
fi

if [[ $MODE == smoke ]]; then
  run_logged info_after V9_INFO_RESULT=PASS "$BIN/ba_v8_test" info
  require_drained "$LOG/info_after.log"
  dmesg | tail -n 300 > "$LOG/dmesg_tail.txt"
  echo "V9_BOARD_SMOKE_PASS label=$RUN_LABEL"
  exit 0
fi

echo '=== explicit reset and recovery ==='
run_logged reset_before V9_RESET_RESULT=PASS "$BIN/ba_v8_test" reset
run_logged recovery_after_reset V9_SINGLE_RESULT=PASS \
  "$BIN/ba_v8_test" run "$GOOD_PAYLOAD" "$GOOD_GOLD" "$M" "$N" "$E" "$U"

echo '=== undersized workspace: user preflight ==='
WS=$(( (18 * M * (M + 1) + 6 * M) * 4 ))
test "$WS" -ge 8
run_logged reject_user USER_CAPACITY_REJECT_PASS \
  "$BIN/ba_v8_test" run "$GOOD_PAYLOAD" "$GOOD_GOLD" "$M" "$N" "$E" "$U" \
  0 0 "$((WS - 4))" 1 22 user

echo '=== undersized workspace: real driver ioctl ==='
run_logged reject_driver DRIVER_REJECT_PASS \
  "$BIN/ba_v8_test" run "$GOOD_PAYLOAD" "$GOOD_GOLD" "$M" "$N" "$E" "$U" \
  0 0 "$((WS - 4))" 1 22 driver

echo '=== illegal E/U: real driver ioctl ==='
run_logged reject_e DRIVER_REJECT_PASS \
  "$BIN/ba_v8_test" run "$GOOD_PAYLOAD" "$GOOD_GOLD" "$M" "$N" 32769 "$U" \
  0 0 0 1 22 driver
BAD_U=$(( M * (M + 1) / 2 + 1 ))
run_logged reject_u DRIVER_REJECT_PASS \
  "$BIN/ba_v8_test" run "$GOOD_PAYLOAD" "$GOOD_GOLD" "$M" "$N" "$E" "$BAD_U" \
  0 0 0 1 22 driver

echo '=== recovery after software and ioctl rejection ==='
run_logged recovery_after_reject V9_SINGLE_RESULT=PASS \
  "$BIN/ba_v8_test" run "$GOOD_PAYLOAD" "$GOOD_GOLD" "$M" "$N" "$E" "$U"

echo '=== PE_NUMERIC clean failure and recovery ==='
run_logged pe_numeric V9_SINGLE_RESULT=PASS \
  "$BIN/ba_v8_test" run "$NONPD_PAYLOAD" "$NONPD_GOLD" "$M" "$N" "$E" "$U" \
  1 13 0 1
run_logged recovery_after_pe V9_SINGLE_RESULT=PASS \
  "$BIN/ba_v8_test" run "$GOOD_PAYLOAD" "$GOOD_GOLD" "$M" "$N" "$E" "$U"

echo '=== dual-slot distinct A/B, per-round 2-out ==='
run_logged dual V9_DUAL_RESULT=PASS \
  "$BIN/ba_v9_dual_test" "$GOOD_PAYLOAD" "$GOOD_GOLD" \
  "$V9_DUAL_PAYLOAD_B" "$V9_DUAL_GOLD_B" "$M" "$N" "$E" "$U" 3

echo '=== mandatory large-window cases ==='
CASE_COUNT=0
while IFS=$'\t' read -r name payload gold cm cn ce cu; do
  [[ -z $name || $name == \#* ]] && continue
  CASE_COUNT=$((CASE_COUNT + 1))
  echo "CASE=$name M=$cm N=$cn E=$ce U=$cu"
  sha256sum "$payload" "$gold"
  run_logged "large_${CASE_COUNT}" V9_SINGLE_RESULT=PASS \
    "$BIN/ba_v8_test" run "$payload" "$gold" "$cm" "$cn" "$ce" "$cu"
done < "$V9_LARGE_CASES_TSV"
test "$CASE_COUNT" -ge "${V9_MIN_LARGE_CASES:-1}"

grep -E 'ba_v8|ba-v8' /proc/interrupts > "$LOG/interrupts_after.txt"
IRQ_AFTER=$(irq_total)
test "$IRQ_AFTER" -gt "$IRQ_BEFORE"
printf 'irq_before=%s irq_after=%s delta=%s\n' \
       "$IRQ_BEFORE" "$IRQ_AFTER" "$((IRQ_AFTER - IRQ_BEFORE))" \
  | tee "$LOG/irq_delta.txt"

run_logged info_after V9_INFO_RESULT=PASS "$BIN/ba_v8_test" info
require_drained "$LOG/info_after.log"
dmesg | tail -n 300 > "$LOG/dmesg_tail.txt"
echo "V9_BOARD_FULL_GATES_PASS label=$RUN_LABEL cases=$CASE_COUNT irq_delta=$((IRQ_AFTER - IRQ_BEFORE))"
