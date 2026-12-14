#!/usr/bin/env bash
set -Eeuo pipefail
export LC_ALL=C
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
RUN=$(mktemp -d "$ROOT/logs/file_verify_XXXXXX")
cd "$ROOT"
if sha256sum -c manifests/SHA256SUMS.txt > "$RUN/sha256.log" 2>&1; then
 echo "STAGE_FILE_HASHES_PASS LOG_DIR=$RUN"
else
 tail -n 30 "$RUN/sha256.log"
 echo "STAGE_FILE_HASHES_FAILED LOG_DIR=$RUN"
 exit 1
fi
