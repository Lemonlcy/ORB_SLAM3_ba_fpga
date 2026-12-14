#!/usr/bin/env bash
# Isolated SDK build. Runtime still defaults to CPU; no target deployment here.
source "$(dirname "${BASH_SOURCE[0]}")/common.bash"
start_log orb_v2_build
load_sdk "${1:?Pass AArch64 SDK setup}"
mkdir "$RUN/source" "$RUN/build" "$RUN/provenance"
git -c core.filemode=false -c core.autocrlf=true -C "$ORB" status --short > "$RUN/provenance/status.txt"
git -c core.filemode=false -c core.autocrlf=true -C "$ORB" diff --binary -- CMakeLists.txt src include Thirdparty/g2o/CMakeLists.txt Thirdparty/g2o/g2o/core > "$RUN/provenance/target_existing.patch"
cd "$ORB"
roots=(CMakeLists.txt src include Thirdparty Examples Examples_old)
[ ! -d cmake_modules ] || roots+=(cmake_modules)
if find "${roots[@]}" -type l -print -quit | grep -q .; then echo 'Inspect source symlinks before staging'; exit 2; fi
find "${roots[@]}" -type d \( -name .git -o -name build -o -name 'build_*' -o -name CMakeFiles \) -prune -o \
 -type f \( -name CMakeLists.txt -o -name '*.cmake' -o -name '*.in' -o -name '*.h' -o -name '*.hpp' -o -name '*.hh' -o -name '*.c' -o -name '*.cc' -o -name '*.cpp' -o -name '*.cxx' -o -name '*.inc' -o -name '*.ipp' -o -name '*.inl' \) -print0 > "$RUN/provenance/source_files.nul"
xargs -0 sha256sum < "$RUN/provenance/source_files.nul" > "$RUN/provenance/source_sha256.txt"
tar --null -T "$RUN/provenance/source_files.nul" -cf "$RUN/provenance/source.tar"
tar -xf "$RUN/provenance/source.tar" -C "$RUN/source"
toolchain=${BA_V2_TOOLCHAIN:-${OECORE_NATIVE_SYSROOT}/usr/share/cmake/OEToolchainConfig.cmake}
cd "$RUN/build"
cmake "$RUN/source" -DCMAKE_TOOLCHAIN_FILE="$toolchain" -DCMAKE_SYSROOT="$SDKTARGETSYSROOT" \
 -DCMAKE_FIND_ROOT_PATH="$SDKTARGETSYSROOT" -DCMAKE_FIND_ROOT_PATH_MODE_PROGRAM=NEVER \
 -DCMAKE_FIND_ROOT_PATH_MODE_LIBRARY=ONLY -DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=ONLY \
 -DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY -DCMAKE_FIND_PACKAGE_NO_PACKAGE_REGISTRY=ON \
 -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
 -DORB_SLAM3_BA_V2_FPGA=ON -DORB_SLAM3_SCHUR_FPGA=OFF -DORB_SLAM3_CAPTURE_CPU_REFERENCE=OFF \
 -DORB_SLAM3_ISOLATED_OUTPUTS=ON -DORB_SLAM3_LOW_MEMORY_BUILD=ON \
 -DORB_SLAM3_OPTIMIZER_OPT_LEVEL=1 -DCMAKE_DISABLE_FIND_PACKAGE_realsense2=TRUE
if grep -E -- '-march=native|G2O_USE_SCHUR_FPGA|/usr/(lib|include)/x86_64' compile_commands.json; then
 echo 'Unexpected host/legacy flag'; exit 2
fi
grep -q G2O_BA_V2_FPGA compile_commands.json
make -j1 mono_tum
for f in bin/mono_tum lib/libORB_SLAM3.so lib/libg2o.so lib/libDBoW2.so; do
 file "$f"
 readelf -h "$f" | grep 'Machine:.*AArch64'
 readelf -d "$f" > "$RUN/provenance/$(basename "$f").dynamic.txt"
 sha256sum "$f"
done
echo 'V2_CROSS_BUILD_ONLY_PASS; runtime OFF, no target or numerical acceptance'
