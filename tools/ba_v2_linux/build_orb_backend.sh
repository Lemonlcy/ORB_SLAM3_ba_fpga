#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
build=${BA_V2_ORB_BUILD_DIR:-"$HOME/orb_ba_v2_build"}
mkdir -p "$build"
build=$(cd "$build" && pwd)
if [ "$build" = "$root/build" ] || [ "$build" = "$root" ]; then echo 'Use a new isolated build.' >&2; exit 2; fi
exec > >(tee "$build/build_$(date +%Y%m%d_%H%M%S).log") 2>&1
cmake --version
${CXX:-c++} --version
git -C "$root" rev-parse HEAD
git -C "$root" diff --binary > "$build/source_tracked.patch"
cd "$build"
cmake "$root" -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
 -DORB_SLAM3_BA_V2_FPGA=ON -DORB_SLAM3_SCHUR_FPGA=OFF \
 -DORB_SLAM3_CAPTURE_CPU_REFERENCE=OFF -DORB_SLAM3_ISOLATED_OUTPUTS=ON \
 -DORB_SLAM3_LOW_MEMORY_BUILD=ON "$@"
if grep -q 'DG2O_USE_SCHUR_FPGA' compile_commands.json; then echo 'Legacy macro prohibited.' >&2; exit 1; fi
make -j1 mono_tum
ldd bin/mono_tum
sha256sum bin/mono_tum lib/libORB_SLAM3.so lib/libg2o.so lib/libDBoW2.so
printf 'Build only complete. Runtime defaults OFF; no hardware deployment performed.\n'
