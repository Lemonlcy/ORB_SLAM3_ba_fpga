#!/usr/bin/env bash
# Software-only preparation. No module load, target MMIO or SD/image writes.
set -Eeuo pipefail
export LC_ALL=C GIT_OPTIONAL_LOCKS=0
S=${1:?Pass a new VM-local preparation root}
SDK=${2:?Pass the AArch64 SDK setup}
K=${3:?Pass the matching prepared target kernel build tree}
ORB=$(cd "$(dirname "$0")/../../.." && pwd)
case "$S" in /mnt/hgfs/*) echo 'Use VM local Linux storage'; exit 2;; esac
test -d "$S" && test ! -e "$S/cross_result.txt"
exec > >(tee "$S/cross_build.log") 2>&1
trap 'rc=$?; echo exit_status=$rc > "$S/cross_result.txt"' EXIT
run() { printf '\nCOMMAND:'; printf ' %q' "$@"; printf '\n'; "$@"; }
mkdir "$S/module_source" "$S/bin" "$S/native" "$S/provenance"
run git -C "$ORB" status --short
git -C "$ORB" diff --binary -- tools/ba_v2_linux/driver/ba_v2_platform.c Thirdparty/g2o/g2o/core/ba_v2 > "$S/provenance/target_tracked_before.patch"
for d in tools/ba_v2_linux Thirdparty/g2o; do
 while IFS= read -r -d '' f; do
  n=${f#"$ORB/"}; install -Dm 0644 "$f" "$S/module_source/$n"
 done < <(find "$ORB/$d" -type f \( -name '*.c' -o -name '*.cpp' -o -name '*.h' -o -name '*.hpp' -o -name '*.hh' -o -name '*.inc' -o -name '*.inl' -o -name '*.py' -o -name '*.sh' -o -name '*.bash' -o -name Makefile \) -print0)
done
run sha256sum "$K/.config" "$K/Module.symvers" "$K/include/generated/utsrelease.h" "$SDK"
sha256sum "$K/.config" "$K/Module.symvers" "$K/include/generated/utsrelease.h" > "$S/provenance/original_kernel.sha256"
run cp -a "$K" "$S/kernel-build"
set +u
unset LD_LIBRARY_PATH
source "$SDK"
set -u
run $CC --version
run $CXX --version
printf 'SDKTARGETSYSROOT=%s\nOECORE_NATIVE_SYSROOT=%s\n' "$SDKTARGETSYSROOT" "$OECORE_NATIVE_SYSROOT"
T="$S/module_source/tools/ba_v2_linux"
C="$S/module_source/Thirdparty/g2o/g2o/core/ba_v2"
run make -C "$S/kernel-build" M="$T/driver" ARCH=arm64 CROSS_COMPILE=aarch64-xilinx-linux- -j1 modules
run $CXX -std=c++11 -O1 -g1 -Wall -Wextra -pthread "$T/fixture.cpp" "$C/core.cpp" "$C/linux_transport.cpp" -o "$S/bin/ba_v2_fixture"
run $CXX -std=c++11 -O1 -g1 -Wall -Wextra "$T/driver_check.cpp" -o "$S/bin/driver_check"
run /usr/bin/g++ -std=c++11 -O1 -pthread "$T/fixture.cpp" "$C/core.cpp" "$C/linux_transport.cpp" -o "$S/native/fixture"
run /usr/bin/g++ -std=c++11 -O1 -pthread -I/usr/include/eigen3 -I"$S/module_source/Thirdparty/g2o" \
 "$T/test_backend.cpp" "$C/core.cpp" "$C/backend.cpp" "$C/../ba_capture_context.cpp" -o "$S/native/test_backend"
input=$(find "$ORB/Data/BA_capture_20261026_215749_3Y1buq/records" -type f -name '*.input.baf64' -print -quit)
solution=${input%.input.baf64}.solution.baf64
test -s "$input" && test -s "$solution"
run "$S/native/fixture" test "$input" "$solution"
run "$S/native/test_backend" "$input" "$solution"
run /usr/bin/g++ -std=c++11 -O1 "$T/test_residual_zero.cpp" "$C/core.cpp" -o "$S/native/test_residual_zero"
run "$S/native/test_residual_zero"
for f in "$S/bin/ba_v2_fixture" "$S/bin/driver_check"; do
 run file "$f"
 readelf -h "$f" | grep 'Machine:.*AArch64'
 readelf -d "$f" > "$S/provenance/$(basename "$f").dynamic.txt"
done
run modinfo -F vermagic "$T/driver/ba_v2_platform.ko"
run sha256sum -c "$S/provenance/original_kernel.sha256"
echo V3_SOFTWARE_FIXTURE_AND_MODULE_BUILD_PASS_NO_TARGET_VALIDATION
# Rebuild the current ORB source in a separate directory; protocol names stay v2.
run env -u LD_LIBRARY_PATH BA_V2_AUDIT_ROOT="$S/orb_cross" \
 bash "$ORB/tools/ba_v2_linux/cross_compile/09_build_orb_v2.sh" "$SDK"
find "$S/orb_cross" -mindepth 1 -maxdepth 1 -type d > "$S/orb_run_path.txt"
test "$(wc -l < "$S/orb_run_path.txt")" = 1
O=$(cat "$S/orb_run_path.txt")
grep -qx exit_status=0 "$O/result.txt"
run $CXX -std=c++11 -O1 -g1 -I"$O/source/Thirdparty/g2o" -I"$SDKTARGETSYSROOT/usr/include/eigen3" \
 "$T/profile_transport.cpp" -L"$O/build/lib" -lg2o -pthread -o "$S/bin/profile_transport"
echo V3_CANDIDATE005_SOFTWARE_CROSS_BUILD_PASS_NO_TARGET_OR_NUMERICAL_ACCEPTANCE
