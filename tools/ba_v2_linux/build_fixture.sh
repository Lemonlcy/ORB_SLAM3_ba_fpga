#!/bin/sh
# Build on target Linux or with a Linux cross compiler/sysroot supplied via CXX.
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
build=${BA_V2_BUILD_DIR:-"$HOME/ba_v2_fixture_build"}
mkdir -p "$build"
# Yocto SDK CXX may include arch/--sysroot arguments. Intentional word splitting,
# without eval; SDK paths/flag arguments must not contain whitespace.
${CXX:-c++} --version > "$build/compiler.txt"
${CXX:-c++} ${CPPFLAGS:-} ${CXXFLAGS:-} -std=c++11 -O1 -g1 -Wall -Wextra -pthread \
 "$root/tools/ba_v2_linux/fixture.cpp" \
 "$root/Thirdparty/g2o/g2o/core/ba_v2/core.cpp" \
 "$root/Thirdparty/g2o/g2o/core/ba_v2/linux_transport.cpp" \
 ${LDFLAGS:-} -o "$build/ba_v2_fixture" > "$build/build.log" 2>&1
printf 'Fixture build complete: %s\n' "$build/ba_v2_fixture"
