#!/usr/bin/env bash
# Build in a new VM-local directory; never writes build products into hgfs.
set -eo pipefail

SOURCE=${SOURCE:-/mnt/hgfs/ORB_SLAM3_detailed_comments/tools/ba_v9_linux}
SDK=${SDK:-/opt/petalinux/2020.1/environment-setup-aarch64-xilinx-linux}
OUT=${1:-$HOME/ba_v9_linux_build_$(date -u +%Y%m%d_%H%M%S)}

test -d "$SOURCE"
test -f "$SDK"
test ! -e "$OUT"
mkdir -p "$OUT"
cp -a "$SOURCE"/. "$OUT"/

exec > >(tee "$OUT/build_vm.log") 2>&1
echo "SOURCE=$SOURCE"
echo "OUT=$OUT"
echo "UTC=$(date -u +%FT%TZ)"
find "$OUT" -maxdepth 1 -type f -print0 | sort -z | xargs -0 sha256sum

make -C "$OUT" host-contract
make -C "$OUT" host-review
unset LD_LIBRARY_PATH
# Do not enable nounset while sourcing the PetaLinux SDK environment.
source "$SDK"
make -C "$OUT" users
make -C "$OUT" module W=1

file "$OUT/ba_v8.ko" "$OUT/ba_v8_test" \
     "$OUT/ba_v9_dual_test" "$OUT/ba_v9_contract_test"
modinfo "$OUT/ba_v8.ko"
sha256sum "$OUT/ba_v8.ko" "$OUT/ba_v8_test" \
          "$OUT/ba_v9_dual_test" "$OUT/ba_v9_contract_test" \
          > "$OUT/SHA256SUMS.txt"
echo "V9_VM_BUILD_PASS; no target load or PL validation performed."
