# Sourced helpers. Bash 4 compatible; never source this file as an SDK setup.
set -Eeuo pipefail
# readelf field names are parsed below; keep them stable on Chinese Ubuntu.
# This affects only the script process and its children, not the caller shell.
export LC_ALL=C
export GIT_OPTIONAL_LOCKS=0
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ORB=$(cd "$HERE/../../.." && pwd)
PETA=${BA_V2_PETA:-/home/zjf/peta_prj/linuxPsBase/petalinux}
start_log() {
  local base=${BA_V2_AUDIT_ROOT:-"$HOME/ba_v2_cross_runs"}
  case "$base" in /mnt/hgfs/*) echo 'Logs/builds must be on VM local Linux storage.' >&2; exit 2;; esac
  mkdir -p "$base"
  RUN=$(mktemp -d "$base/$(date +%Y%m%d_%H%M%S)_${1}_XXXXXX")
  exec > >(tee "$RUN/console.log") 2>&1
  trap 'rc=$?; printf "exit_status=%s\n" "$rc" > "$RUN/result.txt"; printf "\nEXIT=%s LOG_DIR=%s\n" "$rc" "$RUN"' EXIT
  printf 'STAGE=%s UTC=%s LOG_DIR=%s\nORB=%s\nPETA=%s\n' "$1" "$(date -u +%FT%TZ)" "$RUN" "$ORB" "$PETA"
}
run() { printf '\nCOMMAND:'; printf ' %q' "$@"; printf '\n'; "$@"; }
snapshot() {
  local root=$1 label=$2 f rel
  mkdir "$RUN/$label"
  if git -C "$root" rev-parse --show-toplevel > "$RUN/$label/git_root.txt" 2>&1; then
    git -C "$root" rev-parse HEAD > "$RUN/$label/head.txt"
    git -C "$root" status --short > "$RUN/$label/status.txt"
    git -C "$root" diff --binary > "$RUN/$label/unstaged.patch"
    git -C "$root" diff --cached --binary > "$RUN/$label/staged.patch"
    git -C "$root" ls-files --others --exclude-standard > "$RUN/$label/untracked.txt"
  else
    printf 'Not a git worktree: %s; file snapshots are authoritative.\n' "$root" > "$RUN/$label/NO_GIT.txt"
  fi
  shift 2
  for rel in "$@"; do
    f="$root/$rel"
    if [ -f "$f" ]; then
      mkdir -p "$RUN/$label/files/$(dirname "$rel")"
      cp -p "$f" "$RUN/$label/files/$rel"
      sha256sum "$f" >> "$RUN/$label/sha256.txt"
    fi
  done
}
snapshot_projects() {
  snapshot "$ORB" orb CMakeLists.txt Thirdparty/g2o/CMakeLists.txt \
    Thirdparty/DBoW2/CMakeLists.txt Thirdparty/g2o/g2o/core/block_solver.hpp \
    Thirdparty/g2o/g2o/core/ba_capture_context.h Thirdparty/g2o/g2o/core/ba_capture_context.cpp \
    Thirdparty/g2o/g2o/core/ba_fpga_capture.h \
    Thirdparty/g2o/g2o/core/optimization_algorithm_levenberg.cpp src/Optimizer.cc src/LocalMapping.cc
  snapshot "$PETA" petalinux project-spec/meta-user/recipes-bsp/device-tree/files/system-user.dtsi \
    components/plnx_workspace/device-tree/device-tree/pl.dtsi \
    project-spec/configs/config project-spec/configs/rootfs_config \
    build/conf/local.conf build/conf/bblayers.conf images/linux/system.dtb images/linux/config
  for rel in images/linux/Image images/linux/image.ub images/linux/rootfs.manifest images/linux/system.bit; do
    [ ! -f "$PETA/$rel" ] || sha256sum "$PETA/$rel" >> "$RUN/petalinux/build_identity_sha256.txt"
  done
  while IFS= read -r -d '' f; do
    rel=${f#"$ORB/"}; mkdir -p "$RUN/orb/files/$(dirname "$rel")"
    cp -p "$f" "$RUN/orb/files/$rel"; sha256sum "$f" >> "$RUN/orb/sha256.txt"
  done < <(find "$HERE/.." -type f -print0)
  if [ -d "$PETA/build/tmp/work" ]; then
    while IFS= read -r -d '' f; do
      rel=${f#"$PETA/"}; mkdir -p "$RUN/petalinux/files/$(dirname "$rel")"
      cp -p "$f" "$RUN/petalinux/files/$rel"; sha256sum "$f" >> "$RUN/petalinux/sha256.txt"
    done < <(find "$PETA/build/tmp/work" -maxdepth 12 -path '*linux-xlnx*' -name .config -type f -print0)
  fi
}
load_sdk() {
  local setup=$1
  [ -f "$setup" ] || { echo "SDK setup not found: $setup"; exit 2; }
  run sha256sum "$setup"
  # Yocto setup scripts may reference unset environment variables.
  set +u
  source "$setup"
  set -u
  : "${CC:?SDK did not set CC}" "${CXX:?SDK did not set CXX}" "${SDKTARGETSYSROOT:?SDK sysroot missing}"
  [ -d "$SDKTARGETSYSROOT" ] || exit 2
  printf 'CC=%s\nCXX=%s\nSDKTARGETSYSROOT=%s\nOECORE_NATIVE_SYSROOT=%s\n' \
    "$CC" "$CXX" "$SDKTARGETSYSROOT" "${OECORE_NATIVE_SYSROOT:-}"
  # Intentional splitting of Yocto compiler flags, no eval. SDK paths must not contain spaces.
  $CC --version; $CXX --version
  case "$($CC -dumpmachine)" in aarch64*) ;; *) echo 'Expected AArch64 SDK, stopping.'; exit 2;; esac
}
