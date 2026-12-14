#!/usr/bin/env bash
set -Eeuo pipefail
export PATH=/usr/sbin:/usr/bin:/sbin:/bin LC_ALL=C
[ "$#" = 1 ] && [ "$(id -u)" = 0 ] && [ "$(uname -m)" = aarch64 ]
W=${BA_V2_BOARD_WORKSPACE:-/ba_workspace/ba_cpu_stage_20261027_001}
D=$(readlink -f "$1")
case "$D" in "$W"/wait_profile_*) ;; *) exit 2;; esac
O=$(cat "$W/logs/latest_transport_opt_path.txt")
G=$(cat "$W/logs/latest_linux_fpga_path.txt")
export LD_LIBRARY_PATH="$O/lib:$W/lib"
finish() {
 rc=$?
 unset LD_PRELOAD BA_V2_WAIT_PROFILE BA_V2_WAIT_PROFILE_CSV
 if "$O/bin/driver_check" probe /dev/ba_v2 > "$D/before_restore.log" 2>&1; then
  if rmmod ba_v2_platform && insmod "$O/driver/ba_v2_platform.ko" mailbox_node=/amba_pl@0/axi_bram_ctrl@80000000 fast_payload=1; then
   echo ORIGINAL_OPTIMIZED_MODULE_RESTORED > "$D/restored.txt"
   "$O/bin/driver_check" features /dev/ba_v2 >> "$D/restored.txt" || rc=1
  else rc=1; fi
 else rc=1; fi
 echo exit_status="$rc" > "$D/result.txt"
}
trap finish EXIT
(cd "$D"; sha256sum -c SHA256SUMS > verification.log)
export ORB_BA_V2_MODE=shadow ORB_BA_V2_TIMING=1 ORB_BA_V2_IO_TIMING=1 ORB_BA_V2_COMBINED_SUBMIT=1
group=0
for mode in control irq_only profile profile irq_only control; do
 measure=0; [ "$mode" = control ] || measure=1
 "$O/bin/driver_check" probe /dev/ba_v2 > "$D/before_reload_$group.log"
 rmmod ba_v2_platform
 insmod "$D/ba_v2_platform.ko" mailbox_node=/amba_pl@0/axi_bram_ctrl@80000000 fast_payload=1 measure_irq="$measure"
 "$O/bin/driver_check" features /dev/ba_v2 > "$D/features_$group.log"
 mkdir "$D/group_${group}_${mode}"
 i=0
 while IFS=$'\t' read -r input solution; do
  B="$D/group_${group}_${mode}/case_$i"
  if [ "$mode" = profile ]; then
   LD_PRELOAD="$D/libba_wait_profile.so" BA_V2_WAIT_PROFILE=1 BA_V2_WAIT_PROFILE_CSV="$B.csv" \
    "$O/bin/profile_transport" "$W/fixtures/captures/$input" "$B.hex" > "$B.log" 2>&1
   grep -q 'dropped=0' "$B.log"
   test -s "$B.csv"
  else
   "$O/bin/profile_transport" "$W/fixtures/captures/$input" "$B.hex" > "$B.log" 2>&1
  fi
  cmp "$B.hex" "$G/case_$i.hex.0"
  i=$((i+1))
 done < "$W/fixtures/cases.tsv"
 test "$i" = 16
 echo "WAIT_GROUP_PASS group=$group mode=$mode jobs=$i"
 group=$((group+1))
done
for mode in exclusive bounds irq combined format_error; do
 "$O/bin/driver_check" "$mode" /dev/ba_v2 >> "$D/driver_checks.log" 2>&1
done
"$O/bin/driver_check" probe /dev/ba_v2 > "$D/final_probe.log"
grep ba_v2 /proc/interrupts > "$D/irq_idle_1.txt"
sleep 2
grep ba_v2 /proc/interrupts > "$D/irq_idle_2.txt"
cmp "$D/irq_idle_1.txt" "$D/irq_idle_2.txt"
echo WAIT_PROFILE_96_BITWISE_JOBS_AND_IRQ_TESTS_PASS
