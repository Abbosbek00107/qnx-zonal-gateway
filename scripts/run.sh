#!/bin/bash
# Build, deploy and run one program on the QNX target, streaming its output.
#
#   scripts/run.sh zgw-info -n 1000 -p 50
set -euo pipefail
source "$(dirname "$0")/env.sh"

app="${1:?usage: run.sh <app> [args...]}"; shift
make -C "$ZGW_ROOT" --no-print-directory ARCH="$ARCH" BUILD="$BUILD"
"$ZGW_ROOT/scripts/deploy.sh" "$app" >/dev/null
echo "----- $app on QNX ($(zgw_target_ip)) -----"
zgw_ssh -t "$ZGW_TARGET_DIR/bin/$app" "$@"
