#!/usr/bin/env bash
# Explicit SDK action only; does not build/package boot images or install to SD.
# Usage: bash 02_sdk_prepare.sh install [existing sdk.sh]
#        bash 02_sdk_prepare.sh generate
source "$(dirname "${BASH_SOURCE[0]}")/common.bash"
start_log sdk_prepare
[ -d "$PETA/project-spec" ] || exit 2
snapshot_projects
command -v petalinux-build
command -v petalinux-package
run petalinux-util --version || true
cd "$PETA"
mode=${1:-}
case "$mode" in
  generate)
    [ ! -e images/linux/sdk.sh ] || { echo 'sdk.sh already exists. Use install to preserve it; do not overwrite.'; exit 2; }
    run petalinux-build --sdk
    installer="$PETA/images/linux/sdk.sh"
    ;;
  install) installer=$(readlink -f "${2:-$PETA/images/linux/sdk.sh}");;
  *) echo 'Choose generate or install. Existing installed SDK: skip this stage and use 03.'; exit 2;;
esac
[ -f "$installer" ] || { echo 'SDK installer missing'; exit 2; }
run sha256sum "$installer"
# RUN is unique and install destination must NOT exist. No -y/force/overwrite option.
dest="$RUN/sdk"
[ ! -e "$dest" ] || exit 2
run petalinux-package --sysroot -s "$installer" -d "$dest"
find "$dest" -maxdepth 1 -name 'environment-setup-*' -type f -print | tee "$RUN/setup_paths.txt"
printf 'SDK_ONLY_INSTALL_COMPLETE. Select the actual AArch64 setup path for stage 03.\n'
