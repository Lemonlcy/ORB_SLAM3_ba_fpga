#!/bin/sh
# Read-only. Run on the AXU15EG Linux shell, not on the Ubuntu ORB VM.
# Does not load modules, access /dev/mem, program PL, or change DT/boot files.
set -u
printf '\n=== KERNEL ===\n'; uname -a; cat /etc/os-release 2>/dev/null
printf '\n=== MODEL ===\n'; tr '\000' '\n' </proc/device-tree/model 2>/dev/null
printf '\n=== IRQ ===\n'; cat /proc/interrupts
printf '\n=== IOMEM ===\n'; cat /proc/iomem
printf '\n=== MODULES ===\n'; cat /proc/modules
printf '\n=== UIO ===\n'; ls -l /dev/uio* /dev/ba_v2 /sys/class/uio 2>/dev/null
for d in /sys/class/uio/uio*; do
 [ -d "$d" ] || continue
 for p in "$d/name" "$d/version" "$d"/maps/map*/name "$d"/maps/map*/addr "$d"/maps/map*/size "$d"/maps/map*/offset; do [ ! -f "$p" ] || { printf '%s: ' "$p"; cat "$p"; }; done
 readlink -f "$d/device/driver" 2>/dev/null
 done
printf '\n=== KERNEL CONFIG ===\n'
if [ -r /proc/config.gz ]; then zcat /proc/config.gz | grep -E 'CONFIG_(UIO|OF|IKCONFIG|ARM_GIC|PREEMPT)';
elif [ -r "/boot/config-$(uname -r)" ]; then grep -E 'CONFIG_(UIO|OF|IKCONFIG|ARM_GIC|PREEMPT)' "/boot/config-$(uname -r)"; fi
printf '\n=== PLATFORM RESOURCES ===\n'
for d in /sys/bus/platform/devices/*80000000* /sys/bus/platform/devices/*80010000*; do
 [ -d "$d" ] || continue; printf '%s\n' "$d"; cat "$d/resource" 2>/dev/null; readlink -f "$d/driver" 2>/dev/null
done
printf '\n=== DT (dtc if installed) ===\n'
if command -v dtc >/dev/null 2>&1; then dtc -I fs -O dts /sys/firmware/devicetree/base 2>/dev/null;
else
 find /sys/firmware/devicetree/base -type f 2>/dev/null | grep -E '80000000|80010000|interrupt-controller' | while IFS= read -r p; do
   printf '\n%s\n' "$p"; od -An -tx1 "$p" 2>/dev/null
 done
fi
printf '\n=== DMESG ===\n'; dmesg | tail -n 250
printf '\n=== BUILD HEADERS ===\n'; ls -ld "/lib/modules/$(uname -r)/build" 2>/dev/null
