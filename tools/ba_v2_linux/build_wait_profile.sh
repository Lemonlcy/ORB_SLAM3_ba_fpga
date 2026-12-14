#!/usr/bin/env bash
# Build only diagnostics in a NEW VM directory; never rebuild/deploy an image.
set -Eeuo pipefail
export LC_ALL=C
P=$(cd "$(dirname "$0")/../.." && pwd)
S=$(mktemp -d "$HOME/ba_v2_cross_runs/20261028_wait_profile_XXXXXX")
echo "$S" > "$HOME/ba_v2_cross_runs/latest_wait_profile_build_path.txt"
exec > >(tee "$S/build.log") 2>&1
trap 'rc=$?; echo exit_status=$rc > "$S/build_result.txt"' EXIT
echo BUILD_ROOT="$S"
K=/home/zjf/ba_v2_cross_runs/20261027_transport_opt_JGbe6s/kernel-build
test -s "$K/Module.symvers"
mkdir -p "$S/before"
git -C "$P" status --porcelain -uall > "$S/before/orb_status.txt"
# The Windows-side audit already holds the complete user diff. Bound the VM
# shared-folder read to the diagnostic targets; some guest git versions produce
# enormous binary diffs for unrelated mapped files.
git -C "$P" diff --binary -- tools/ba_v2_linux/driver/ba_v2_platform.c Thirdparty/g2o/g2o/core/ba_v2/ioctl.h > "$S/before/orb_target_tracked.patch"
cp /home/zjf/ba_v2_cross_runs/20261027_transport_opt_JGbe6s/before/{peta_identity.sha256,kernel_identity.sha256,peta_git.txt} "$S/before/"
for n in tools/ba_v2_linux/driver/ba_v2_platform.c tools/ba_v2_linux/driver/Makefile Thirdparty/g2o/g2o/core/ba_v2/ioctl.h tools/ba_v2_linux/wait_profile.c; do
 install -Dm 0644 "$P/$n" "$S/source/$n"
done
set +u
unset LD_LIBRARY_PATH
source /opt/petalinux/2020.1/environment-setup-aarch64-xilinx-linux
set -u
set -x
make -C "$K" M="$S/source/tools/ba_v2_linux/driver" ARCH=arm64 CROSS_COMPILE=aarch64-xilinx-linux- -j1 modules
$CC -std=c11 -O2 -g1 -Wall -Wextra -Werror -fPIC -shared "$S/source/tools/ba_v2_linux/wait_profile.c" -ldl -o "$S/libba_wait_profile.so"
file "$S/libba_wait_profile.so" "$S/source/tools/ba_v2_linux/driver/ba_v2_platform.ko"
modinfo "$S/source/tools/ba_v2_linux/driver/ba_v2_platform.ko" | grep vermagic
sha256sum -c "$S/before/peta_identity.sha256"
sha256sum -c "$S/before/kernel_identity.sha256"
echo WAIT_PROFILE_CROSS_BUILD_PASS
