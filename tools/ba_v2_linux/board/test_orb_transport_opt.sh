#!/usr/bin/env bash
# Explicit board-only offload A/B: same ELF/settings/60 frames; reload staged module.
set -Eeuo pipefail
export PATH=/usr/sbin:/usr/bin:/sbin:/bin LC_ALL=C
[ "$#" = 1 ] && [ "$(id -u)" = 0 ] && [ "$(uname -m)" = aarch64 ]
W=${BA_V2_BOARD_WORKSPACE:-/ba_workspace/ba_cpu_stage_20261027_001}
D=$(readlink -f "$1")
case "$D" in "$W"/transport_opt_*) ;; *) exit 2;; esac
S=$(cat "$W/logs/latest_commit_support_path.txt")
OLD=$(cat "$W/logs/latest_linux_diag_v2_path.txt")/ba_v2_platform.ko
export LD_LIBRARY_PATH="$D/lib:$W/lib"
finish() {
 rc=$?
 echo "exit_status=$rc" > "$D/orb_ab_result.txt"
 if [ "$rc" != 0 ]; then
  dmesg | tail -n 30 > "$D/orb_failure_dmesg.log"
  if "$D/bin/driver_check" probe /dev/ba_v2 > "$D/orb_failure_probe.log" 2>&1; then
   if rmmod ba_v2_platform && insmod "$OLD" mailbox_node=/amba_pl@0/axi_bram_ctrl@80000000; then
    echo ORIGINAL_MODULE_RESTORED > "$D/orb_restoration.txt"
   fi
  fi
 fi
}
trap finish EXIT
unset ORB_BA_FPGA_CAPTURE_DIR ORB_BA_V2_IO_TIMING
export ORB_BA_V2_TIMING=1
for mode in base opt; do
 fast=0; combined=0
 if [ "$mode" = opt ]; then fast=1; combined=1; fi
 "$D/bin/driver_check" probe /dev/ba_v2 > "$D/orb_${mode}_before_reload.log"
 rmmod ba_v2_platform
 insmod "$D/driver/ba_v2_platform.ko" mailbox_node=/amba_pl@0/axi_bram_ctrl@80000000 fast_payload="$fast"
 "$D/bin/driver_check" features /dev/ba_v2 > "$D/orb_${mode}_features.log"
 ORB_BA_V2_COMBINED_SUBMIT="$combined" ORB_BA_V2_MAX_RESIDUAL=1e-8 \
  bash "$S/run_v2_smoke.sh" "$D" commit 60 > "$D/orb_${mode}_console.log" 2>&1
 cat "$W/logs/latest_orb_v2_commit_path.txt" > "$D/orb_${mode}_run_path.txt"
 echo "ORB_TRANSPORT_MODE_PASS mode=$mode fast=$fast combined=$combined"
done
"$D/bin/driver_check" probe /dev/ba_v2 > "$D/orb_final_probe.log"
grep ba_v2 /proc/interrupts > "$D/orb_irq_idle_1.txt"
sleep 2
grep ba_v2 /proc/interrupts > "$D/orb_irq_idle_2.txt"
cmp "$D/orb_irq_idle_1.txt" "$D/orb_irq_idle_2.txt"
echo ORB_TRANSPORT_BASE_AND_OPT_PROCESS_PASS
