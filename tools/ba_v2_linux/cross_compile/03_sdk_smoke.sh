#!/usr/bin/env bash
# Usage: bash 03_sdk_smoke.sh /absolute/path/environment-setup-aarch64-...
source "$(dirname "${BASH_SOURCE[0]}")/common.bash"
start_log sdk_smoke
snapshot_projects
load_sdk "${1:?Pass actual SDK environment-setup path}"
cat > "$RUN/smoke.c" <<'EOF'
#include <stdio.h>
int main(void) { puts("ba arm64 sdk smoke"); return 0; }
EOF
run $CC ${CPPFLAGS:-} ${CFLAGS:-} "$RUN/smoke.c" ${LDFLAGS:-} -o "$RUN/arm64_smoke"
run file "$RUN/arm64_smoke"
readelf -h "$RUN/arm64_smoke" | tee "$RUN/smoke.elf_header.txt"
grep -q 'Machine:.*AArch64' "$RUN/smoke.elf_header.txt" || exit 2
run readelf -l "$RUN/arm64_smoke"
run readelf -d "$RUN/arm64_smoke"
run sha256sum "$RUN/arm64_smoke"
printf '\nSDK target dependency inventory (not host libraries):\n'
find "$SDKTARGETSYSROOT/usr" -maxdepth 8 -type f \( -iname '*opencv*config*.cmake' -o -iname '*pangolin*config*.cmake' -o -iname '*eigen*config*.cmake' -o -name '*.pc' -o -name 'libopencv_core.so*' -o -name 'libpangolin.so*' -o -name Macros.h \) -print > "$RUN/sdk_dependency_paths.txt"
cat "$RUN/sdk_dependency_paths.txt"
printf '\nSDK_CROSS_COMPILE_ONLY_PASS. No target runtime or PL validation performed.\n'
