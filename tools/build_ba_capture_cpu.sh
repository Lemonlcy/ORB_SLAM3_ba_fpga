#!/usr/bin/env bash
# Compatible with Ubuntu 16 Bash and CMake 3.5. Invoke with bash, not sh.
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
jobs=${JOBS:-1}
low_memory=${BA_CAPTURE_LOW_MEMORY:-ON}
case "$low_memory" in ON|OFF) ;; *) echo 'BA_CAPTURE_LOW_MEMORY must be ON or OFF.' >&2; exit 2 ;; esac
debug_symbols=${BA_CAPTURE_DEBUG_SYMBOLS:-OFF}
case "$debug_symbols" in ON|OFF) ;; *) echo 'BA_CAPTURE_DEBUG_SYMBOLS must be ON or OFF.' >&2; exit 2 ;; esac
example=${BA_CAPTURE_EXAMPLE:-mono_tum}
case "$example" in mono_tum|rgbd_tum|stereo_euroc|stereo_kitti|stereo_tum_vi) ;; *) echo 'Unsupported capture example.' >&2; exit 2 ;; esac
case "$jobs" in 1|2|3|4|5|6) ;; *) echo 'JOBS must be 1..6' >&2; exit 2 ;; esac
build=${BA_CAPTURE_BUILD_DIR:-"$root/build_ba_capture_cpu"}
mkdir -p "$build"
build=$(cd "$build" && pwd)
if [ "$build" = "$root/build" ] || [ "$build" = "$root" ]; then
  echo 'Choose a separate capture build directory.' >&2; exit 2
fi
log="$build/build_$(date +%Y%m%d_%H%M%S).log"
exec > >(tee "$log") 2>&1
printf 'Source: %s\nBuild: %s\nJobs: %s\nExample: %s\n' "$root" "$build" "$jobs" "$example"
printf 'Low memory: %s\nDebug symbols: %s\n' "$low_memory" "$debug_symbols"
free -h || true
ulimit -a
git -C "$root" rev-parse HEAD
git -C "$root" status --short
git -C "$root" diff --binary > "$build/source_tracked.patch"
cmake --version
"${CXX:-c++}" --version
uname -srmo
for file in src/LocalMapping.cc src/Optimizer.cc CMakeLists.txt \
    Thirdparty/g2o/CMakeLists.txt Thirdparty/g2o/g2o/core/ba_capture_context.{h,cpp} \
    Thirdparty/g2o/g2o/core/ba_fpga_capture.h \
    Thirdparty/g2o/g2o/core/block_solver.hpp \
    Thirdparty/g2o/g2o/core/optimization_algorithm_levenberg.cpp; do
  sha256sum "$root/$file"
done
cd "$build"
cmake "$root" -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
  -DORB_SLAM3_SCHUR_FPGA=OFF -DORB_SLAM3_CAPTURE_CPU_REFERENCE=ON \
  -DORB_SLAM3_LOW_MEMORY_BUILD="$low_memory" \
  -DORB_SLAM3_CAPTURE_DEBUG_SYMBOLS="$debug_symbols" "$@"
# A user CXXFLAGS/cache override must not silently enable the old hardware path.
if grep -q 'DG2O_USE_SCHUR_FPGA' compile_commands.json; then
  echo 'ERROR: legacy G2O_USE_SCHUR_FPGA found; inspect CXXFLAGS/cache.' >&2; exit 1
fi
"${CXX:-c++}" -std=c++11 -pthread "$root/tools/test_ba_capture_context.cc" \
  "$root/Thirdparty/g2o/g2o/core/ba_capture_context.cpp" -o test_ba_capture_context
./test_ba_capture_context
make -j"$jobs" "$example"
ldd "bin/$example" | tee runtime_libraries.txt
ldd lib/libORB_SLAM3.so | tee -a runtime_libraries.txt
if grep -q 'not found' runtime_libraries.txt; then
  echo 'ERROR: missing runtime dependency.' >&2; exit 1
fi
sha256sum "bin/$example" lib/libORB_SLAM3.so lib/libg2o.so lib/libDBoW2.so > artifact_hashes.txt
echo 'CPU capture build complete. Use tools/run_ba_capture.sh next.'
