#!/bin/bash
# Read-only target survey; does not load a module or access PL MMIO.
set -Eeuo pipefail
W=$(cd "$(dirname "$0")/.." && pwd)
test "$(uname -m)" = aarch64
R=$(mktemp -d "$W/logs/inventory_XXXXXX")
exec > >(tee "$R/console.log") 2>&1
uname -a
cat /proc/cmdline /proc/meminfo
cat /proc/interrupts
find /sys/bus/platform/devices -maxdepth 2 -name '*80010000*' -o -name '*80000000*'
for f in /sys/firmware/devicetree/base/amba_pl@0/*800*/compatible /sys/firmware/devicetree/base/amba_pl@0/*800*/status; do
  test -f "$f" || continue; echo "$f"; tr '\0' '\n' < "$f"
done
for f in /sys/firmware/devicetree/base/amba_pl@0/ranges /sys/firmware/devicetree/base/amba_pl@0/dma-ranges /sys/firmware/devicetree/base/amba_pl@0/*800*/reg /sys/firmware/devicetree/base/amba_pl@0/*800*/interrupts; do
  test -f "$f" || continue; echo "$f"; od -An -tx1 "$f"
done
ls -l /sys/bus/platform/devices/*800*/driver /sys/bus/platform/devices/*800*/iommu_group 2>/dev/null || true
lsmod
if test -r /proc/config.gz; then zcat /proc/config.gz > "$R/running_kernel.config"; sha256sum "$R/running_kernel.config"; fi
dmesg > "$R/dmesg.txt"
echo "READ_ONLY_TARGET_SURVEY_COMPLETE LOG=$R"
