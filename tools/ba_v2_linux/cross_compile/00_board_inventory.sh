#!/bin/sh
# Standalone: copy ONLY this script to AXU15EG and run with sh. No MMIO writes.
set -u
umask 077
base=${BA_V2_BOARD_LOG_ROOT:-/tmp}
run_dir=$(mktemp -d "$base/ba_v2_board_XXXXXX") || exit 2
exec 3>&1
exec >"$run_dir/console.log" 2>&1
trap 'rc=$?; printf "exit_status=%s\n" "$rc" > "$run_dir/result.txt"; printf "BOARD_SURVEY_LOG=%s/console.log EXIT=%s\n" "$run_dir" "$rc" >&3' 0
section() { printf '\n=== %s ===\n' "$1"; }
section 'READ ONLY: running Linux, not VM/project build'
date -u; uname -a; cat /etc/os-release 2>/dev/null
cat /proc/cmdline
tr '\000' '\n' </proc/device-tree/model 2>/dev/null
section 'IRQ/resources/modules'
cat /proc/interrupts; cat /proc/iomem; cat /proc/modules
ls -l /dev/uio* /dev/ba_v2 /dev/mem 2>/dev/null
for d in /sys/class/uio/uio* /sys/bus/platform/devices/*80000000* /sys/bus/platform/devices/*80010000*; do
  [ -d "$d" ] || continue
  printf '\nDEVICE=%s\n' "$d"; readlink -f "$d/driver" 2>/dev/null
  for p in "$d/resource" "$d/name" "$d/version" "$d"/maps/map*/addr "$d"/maps/map*/size "$d"/maps/map*/name; do
    [ ! -f "$p" ] || { printf '%s: ' "$p"; cat "$p"; }
  done
done
section 'Kernel config'
if [ -r /proc/config.gz ]; then
  zcat /proc/config.gz > "$run_dir/kernel.config"
elif [ -r "/boot/config-$(uname -r)" ]; then
  cat "/boot/config-$(uname -r)" > "$run_dir/kernel.config"
fi
if [ -f "$run_dir/kernel.config" ]; then
  grep -E 'CONFIG_(UIO|UIO_PDRV_GENIRQ|OF|GPIOLIB|ARM_GIC|IKCONFIG)' "$run_dir/kernel.config"
else echo 'Running kernel config unavailable'; fi
section 'Running DT (not build output)'
if command -v dtc >/dev/null 2>&1; then
  dtc -I fs -O dts -o "$run_dir/running.dts" /sys/firmware/devicetree/base
else
  find /sys/firmware/devicetree/base -type f 2>/dev/null | grep -E '80000000|80010000|interrupt-controller' |
  while IFS= read -r p; do printf '\n%s\n' "$p"; od -An -tx1 "$p"; done
fi
[ ! -r /sys/firmware/fdt ] || { cat /sys/firmware/fdt > "$run_dir/running.dtb"; sha256sum "$run_dir/running.dtb"; }
section 'Target dependency files (absence is not CPU-only ORB success)'
find /usr/lib /lib /usr/local/lib -maxdepth 4 \( -name '*opencv*.so*' -o -name '*pangolin*.so*' -o -name 'libGL.so*' -o -name 'libX11.so*' -o -name 'libstdc++.so*' -o -name 'libboost_serialization.so*' \) -print 2>/dev/null
command -v ldconfig >/dev/null 2>&1 && ldconfig -p 2>/dev/null
section 'Kernel headers/dmesg'
ls -ld "/lib/modules/$(uname -r)/build" 2>/dev/null
dmesg | tail -n 250
echo 'READ_ONLY_SURVEY_COMPLETE; no driver loaded, PL accessed, or boot files changed.'
