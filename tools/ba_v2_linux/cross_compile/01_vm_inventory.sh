#!/usr/bin/env bash
# Read-only project inspection. Only new audit files are written outside projects.
source "$(dirname "${BASH_SOURCE[0]}")/common.bash"
start_log vm_inventory
[ -d "$PETA/project-spec" ] || { echo 'PetaLinux project not found'; exit 2; }
snapshot_projects
run uname -a
run cat /etc/os-release
run df -h "$HOME" "$ORB" "$PETA"
run free -h
run git -C "$ORB" rev-parse HEAD
run sha256sum "$ORB/CMakeLists.txt" "$ORB/Thirdparty/g2o/g2o/core/block_solver.hpp"
run findmnt -T "$ORB" || true
if command -v petalinux-util >/dev/null; then run petalinux-util --version || true; else echo 'PetaLinux settings.sh not sourced.'; fi
printf 'PETALINUX=%s\n' "${PETALINUX:-unset}"
run bash -c 'cd "$1"; find images/linux -maxdepth 1 -type f -printf "%f %s bytes\n" | sort' _ "$PETA"
for f in project-spec/meta-user/recipes-bsp/device-tree/files/system-user.dtsi components/plnx_workspace/device-tree/device-tree/pl.dtsi; do
  [ ! -f "$PETA/$f" ] || run cat "$PETA/$f"
done
if command -v dtc >/dev/null && [ -f "$PETA/images/linux/system.dtb" ]; then
  run dtc -I dtb -O dts -o "$RUN/system.decoded.dts" "$PETA/images/linux/system.dtb"
else echo 'DT decode pending: dtc or system.dtb unavailable.'; fi
printf '\nExisting SDK setups/installers (bounded project and /opt search):\n'
find "$PETA/images/linux" /opt -maxdepth 5 -type f \( -name 'environment-setup-*' -o -name sdk.sh \) -print 2>/dev/null || true
printf '\nKernel configs available under build (names only, no edits):\n'
find "$PETA/build/tmp/work" -maxdepth 10 -name .config -path '*linux*' -print 2>/dev/null | head -n 60 || true
printf '\nPetaLinux binding/custom-driver source references:\n'
grep -RInE 'uio|ba-v2|ba_v2|mailbox|CONFIG_UIO' "$PETA/project-spec/meta-user" --exclude-dir=.git || true
printf '\nExisting host tools/dependencies (not target evidence):\n'
command -v cmake gcc g++ pkg-config readelf file dtc || true
printf '\nREAD_ONLY_INVENTORY_DONE: inspect DT and board survey before driver changes.\n'
