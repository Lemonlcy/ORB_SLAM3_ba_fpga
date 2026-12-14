#!/usr/bin/env bash
# Explicit board-only test: temporarily reloads the staged BA module.
set -Eeuo pipefail
export PATH=/usr/sbin:/usr/bin:/sbin:/bin LC_ALL=C
[ "$#" = 1 ] && [ "$(id -u)" = 0 ] && [ "$(uname -m)" = aarch64 ]
W=${BA_V2_BOARD_WORKSPACE:-/ba_workspace/ba_cpu_stage_20261027_001}
D=$(readlink -f "$1")
case "$D" in "$W"/transport_opt_*) ;; *) exit 2;; esac
G=$(cat "$W/logs/latest_linux_fpga_path.txt")
OLD=$(cat "$W/logs/latest_linux_diag_v2_path.txt")/ba_v2_platform.ko
export LD_LIBRARY_PATH="$D/lib:$W/lib"
unset ORB_BA_FPGA_CAPTURE_DIR ORB_BA_V2_MAX_RESIDUAL
finish() {
 rc=$?
 printf 'exit_status=%s\n' "$rc" > "$D/transport_test_result.txt"
 if [ "$rc" != 0 ]; then
  dmesg | tail -n 30 > "$D/failure_dmesg.log"
  # Only change modules after a successful exclusive idle open.
  if "$D/bin/driver_check" probe /dev/ba_v2 > "$D/failure_probe.log" 2>&1; then
   if rmmod ba_v2_platform && insmod "$OLD" mailbox_node=/amba_pl@0/axi_bram_ctrl@80000000; then
    echo ORIGINAL_MODULE_RESTORED > "$D/restoration.txt"
   fi
  fi
 fi
}
trap finish EXIT
(cd "$D"; sha256sum -c SHA256SUMS > pre_test_hashes.log)
current=-1
load_mode() {
 local fast=$1
 if [ "$current" != "$fast" ]; then
  "$D/bin/driver_check" probe /dev/ba_v2 > "$D/before_reload_${fast}_$(date +%s).log"
  rmmod ba_v2_platform
  insmod "$D/driver/ba_v2_platform.ko" mailbox_node=/amba_pl@0/axi_bram_ctrl@80000000 fast_payload="$fast"
  current=$fast
  "$D/bin/driver_check" features /dev/ba_v2 | tee -a "$D/features.log"
 fi
}
checks() {
 local fast=$1
 for mode in scratch exclusive bounds irq combined format_error; do
  "$D/bin/driver_check" "$mode" /dev/ba_v2 >> "$D/checks_fast${fast}.log" 2>&1
 done
}
load_mode 0
checks 0
export ORB_BA_V2_MODE=shadow ORB_BA_V2_TIMING=1 ORB_BA_V2_IO_TIMING=1
group=0
for spec in base:0:0 combo:0:1 fast:1:0 both:1:1 both:1:1 fast:1:0 combo:0:1 base:0:0; do
 IFS=: read -r name fast combined <<< "$spec"
 load_mode "$fast"
 if [ "$group" = 2 ]; then checks 1; fi
 export ORB_BA_V2_COMBINED_SUBMIT=$combined
 O="$D/ab_${group}_${name}"
 mkdir "$O"
 printf 'fast=%s\ncombined=%s\n' "$fast" "$combined" > "$O/mode.txt"
 i=0
 while IFS=$'\t' read -r input solution; do
  "$D/bin/profile_transport" "$W/fixtures/captures/$input" "$O/case_$i.hex" > "$O/case_$i.log" 2>&1
  cmp "$O/case_$i.hex" "$G/case_$i.hex.0"
  i=$((i+1))
 done < "$W/fixtures/cases.tsv"
 test "$i" = 16
 echo "AB_GROUP_PASS group=$group mode=$name fast=$fast combined=$combined"
 group=$((group+1))
done
load_mode 1
export ORB_BA_V2_COMBINED_SUBMIT=1
a=$(head -n 1 "$W/fixtures/cases.tsv" | cut -f1)
b=$(head -n 1 "$W/fixtures/cases.tsv" | cut -f2)
c=$(tail -n 1 "$W/fixtures/cases.tsv" | cut -f1)
e=$(tail -n 1 "$W/fixtures/cases.tsv" | cut -f2)
for chunk in 127 13; do
 "$D/bin/ba_v2_fixture" device "$W/fixtures/captures/$c" "$W/fixtures/captures/$e" /dev/ba_v2 "$D/chunk${chunk}.hex" metrics 2 "$chunk" > "$D/chunk${chunk}.log" 2>&1
 cmp "$D/chunk${chunk}.hex.0" "$G/case_15.hex.0"
 cmp "$D/chunk${chunk}.hex.1" "$G/case_15.hex.0"
done
set +e
BA_V2_FIXTURE_TIMEOUT_MS=1 "$D/bin/ba_v2_fixture" device "$W/fixtures/captures/$a" "$W/fixtures/captures/$b" /dev/ba_v2 "$D/timeout_candidate.hex" metrics 1 736 > "$D/timeout.log" 2>&1
timeout_rc=$?
"$D/bin/ba_v2_fixture" device "$W/fixtures/captures/$a" "$W/fixtures/captures/$b" /dev/ba_v2 "$D/cancel_candidate.hex" metrics 1 736 2 > "$D/cancel.log" 2>&1
cancel_rc=$?
set -e
test "$timeout_rc" != 0 && test "$cancel_rc" != 0
grep -qi timeout "$D/timeout.log"
grep -qi cancel "$D/cancel.log"
test ! -e "$D/timeout_candidate.hex" && test ! -e "$D/cancel_candidate.hex"
"$D/bin/ba_v2_fixture" device "$W/fixtures/captures/$a" "$W/fixtures/captures/$b" /dev/ba_v2 "$D/killed_candidate.hex" metrics 1 1 > "$D/killed.log" 2>&1 &
p=$!
for i in $(seq 1 100); do
 if ls -l /proc/$p/fd 2>/dev/null | grep -q /dev/ba_v2; then break; fi
 sleep 0.02
done
ls -l /proc/$p/fd | grep /dev/ba_v2
sleep 0.2
kill -KILL "$p"
set +e
wait "$p"
kill_rc=$?
set -e
test "$kill_rc" = 137 && test ! -e "$D/killed_candidate.hex"
dmesg | tail -n 15 > "$D/kill_dmesg.log"
grep -q 'owner close cleanup.*recovered=1' "$D/kill_dmesg.log"
"$D/bin/ba_v2_fixture" device "$W/fixtures/captures/$a" "$W/fixtures/captures/$b" /dev/ba_v2 "$D/after_faults.hex" metrics 1 736 > "$D/after_faults.log" 2>&1
cmp "$D/after_faults.hex" "$G/case_0.hex.0"
"$D/bin/driver_check" probe /dev/ba_v2 > "$D/final_probe.log"
grep ba_v2 /proc/interrupts > "$D/irq_idle_1.txt"
sleep 2
grep ba_v2 /proc/interrupts > "$D/irq_idle_2.txt"
cmp "$D/irq_idle_1.txt" "$D/irq_idle_2.txt"
echo TRANSPORT_OPT_AB_128_JOBS_CHUNK_FAULT_RECOVERY_PASS
