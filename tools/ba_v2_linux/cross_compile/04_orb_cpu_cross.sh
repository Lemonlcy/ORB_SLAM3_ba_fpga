#!/usr/bin/env bash
# Run ONLY after reviewing target inventory and successful SDK smoke.
# Usage: bash 04_orb_cpu_cross.sh /actual/environment-setup-aarch64-...
source "$(dirname "${BASH_SOURCE[0]}")/common.bash"
start_log orb_cpu_cross
snapshot_projects
load_sdk "${1:?Pass SDK setup used for stage 03}"
toolchain=${BA_V2_TOOLCHAIN:-${CMAKE_TOOLCHAIN_FILE:-${OECORE_NATIVE_SYSROOT:-}/usr/share/cmake/OEToolchainConfig.cmake}}
[ -f "$toolchain" ] || { echo "Toolchain missing: $toolchain; set BA_V2_TOOLCHAIN to actual SDK file."; exit 2; }
run sha256sum "$toolchain"
run cmake --version
run df -h "$RUN"
mkdir "$RUN/preflight-src" "$RUN/preflight-build" "$RUN/build" "$RUN/source"
# Existing g2o configure_file writes config.h into its SOURCE directory.
# Mirror compilation inputs rather than allowing CMake to write the shared repo.
cd "$ORB"
roots=(CMakeLists.txt src include Thirdparty Examples Examples_old)
[ ! -d cmake_modules ] || roots+=(cmake_modules)
if find "${roots[@]}" -type l -print -quit | grep -q .; then
  echo 'Source contains symlinks; inspect before creating a safe staging copy.'; exit 2
fi
find "${roots[@]}" -type d \( -name .git -o -name build -o -name 'build_*' -o -name 'cmake-build-*' -o -name CMakeFiles \) -prune -o \
  -type f \( -name CMakeLists.txt -o -name '*.cmake' -o -name '*.in' -o -name '*.h' -o -name '*.hpp' -o -name '*.hh' -o -name '*.hxx' -o -name '*.c' -o -name '*.cc' -o -name '*.cpp' -o -name '*.cxx' -o -name '*.inc' -o -name '*.ipp' -o -name '*.inl' \) -print0 > "$RUN/source_filelist.nul"
xargs -0 sha256sum < "$RUN/source_filelist.nul" > "$RUN/source_sha256.txt"
tar --null -T "$RUN/source_filelist.nul" -cf "$RUN/source_snapshot.tar"
tar -xf "$RUN/source_snapshot.tar" -C "$RUN/source"
sha256sum -c "$RUN/source_sha256.txt" > "$RUN/source_copy_check.txt"
(cd "$RUN/source"; sha256sum -c "$RUN/source_sha256.txt") > "$RUN/staging_copy_check.txt"
cat > "$RUN/preflight-src/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.5)
project(ba_sdk_preflight CXX)
if(NOT CMAKE_CROSSCOMPILING OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
  message(FATAL_ERROR "Expected SDK AArch64 cross toolchain")
endif()
find_package(OpenCV 3.2 REQUIRED)
find_package(Eigen3 3.1 REQUIRED)
find_package(Pangolin REQUIRED)
find_package(Boost REQUIRED COMPONENTS serialization)
message(STATUS "TARGET OpenCV_DIR=${OpenCV_DIR} includes=${OpenCV_INCLUDE_DIRS} libs=${OpenCV_LIBS}")
message(STATUS "TARGET Eigen3_DIR=${Eigen3_DIR} include=${EIGEN3_INCLUDE_DIR}")
message(STATUS "TARGET Pangolin_DIR=${Pangolin_DIR} include=${Pangolin_INCLUDE_DIRS} libs=${Pangolin_LIBRARIES}")
message(STATUS "TARGET Boost includes=${Boost_INCLUDE_DIRS} libs=${Boost_LIBRARIES}")
foreach(value ${OpenCV_DIR} ${OpenCV_INCLUDE_DIRS} ${Eigen3_DIR} ${EIGEN3_INCLUDE_DIR} ${Pangolin_DIR} ${Pangolin_INCLUDE_DIRS} ${Pangolin_LIBRARIES} ${Boost_INCLUDE_DIRS} ${Boost_LIBRARIES})
  if(IS_ABSOLUTE "${value}")
    get_filename_component(path "${value}" REALPATH)
    file(RELATIVE_PATH relative "${CMAKE_SYSROOT}" "${path}")
    if(relative MATCHES "^\\.\\." OR IS_ABSOLUTE "${relative}")
      message(FATAL_ERROR "Dependency escaped target sysroot: ${value}")
    endif()
  endif()
endforeach()
include_directories(${OpenCV_INCLUDE_DIRS} ${EIGEN3_INCLUDE_DIR} ${Pangolin_INCLUDE_DIRS})
add_executable(dependency_smoke main.cpp)
set_property(TARGET dependency_smoke PROPERTY CXX_STANDARD 11)
target_link_libraries(dependency_smoke ${OpenCV_LIBS} ${Pangolin_LIBRARIES} ${Boost_LIBRARIES})
EOF
cat > "$RUN/preflight-src/main.cpp" <<'EOF'
#include <opencv2/core/core.hpp>
#include <Eigen/Core>
#include <pangolin/pangolin.h>
int main() { cv::Mat m(2,2,CV_32F); Eigen::Vector3f v=Eigen::Vector3f::Zero(); return m.rows==2 && v.norm()==0 ? 0 : 1; }
EOF
args=(-DCMAKE_TOOLCHAIN_FILE="$toolchain" -DCMAKE_SYSROOT="$SDKTARGETSYSROOT"
  -DCMAKE_FIND_ROOT_PATH="$SDKTARGETSYSROOT" -DCMAKE_FIND_ROOT_PATH_MODE_PROGRAM=NEVER
  -DCMAKE_FIND_ROOT_PATH_MODE_LIBRARY=ONLY -DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=ONLY
  -DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY -DCMAKE_EXPORT_NO_PACKAGE_REGISTRY=ON
  -DCMAKE_FIND_PACKAGE_NO_PACKAGE_REGISTRY=ON -DCMAKE_FIND_PACKAGE_NO_SYSTEM_PACKAGE_REGISTRY=ON)
cd "$RUN/preflight-build"
run cmake "$RUN/preflight-src" "${args[@]}"
run cmake --build . -- -j1
run file dependency_smoke
readelf -h dependency_smoke | tee "$RUN/preflight.elf_header.txt"
grep -q 'Machine:.*AArch64' "$RUN/preflight.elf_header.txt" || exit 2
run readelf -d dependency_smoke
cd "$RUN/build"
run cmake "$RUN/source" "${args[@]}" -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
  -DORB_SLAM3_BA_V2_FPGA=OFF -DORB_SLAM3_SCHUR_FPGA=OFF \
  -DORB_SLAM3_CAPTURE_CPU_REFERENCE=OFF -DORB_SLAM3_ISOLATED_OUTPUTS=ON \
  -DORB_SLAM3_LOW_MEMORY_BUILD=ON -DCMAKE_DISABLE_FIND_PACKAGE_realsense2=TRUE
if grep -E -- '-march=native|G2O_BA_V2_FPGA|G2O_USE_SCHUR_FPGA|/usr/(lib|include)/x86_64' compile_commands.json; then
  echo 'Forbidden host optimization/dependency/FPGA macro in CPU build'; exit 2
fi
run cmake --build . --target mono_tum -- -j1
for f in bin/mono_tum lib/libORB_SLAM3.so lib/libg2o.so lib/libDBoW2.so; do
  run file "$f"
  readelf -h "$f" | tee "$RUN/$(basename "$f").elf_header.txt"
  grep -q 'Machine:.*AArch64' "$RUN/$(basename "$f").elf_header.txt" || exit 2
  readelf -d "$f" > "$RUN/$(basename "$f").dynamic.txt"
  run sha256sum "$f"
done
printf 'CPU_ONLY_CROSS_BUILD_COMPLETE; no host ldd, target execution, deployment, or PL access.\n'
