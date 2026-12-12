#!/bin/bash
# Copy built binaries to the QNX target.
#
#   scripts/deploy.sh            deploy everything in build/<arch>-<build>/bin
#   scripts/deploy.sh zgw-info   deploy a single binary
set -euo pipefail
source "$(dirname "$0")/env.sh"

[ -d "$ZGW_BIN_DIR" ] || { echo "nothing built yet - run make first" >&2; exit 1; }

if [ $# -gt 0 ]; then
    files=(); for b in "$@"; do files+=("$ZGW_BIN_DIR/$b"); done
else
    files=("$ZGW_BIN_DIR"/*)
fi

ip=$(zgw_target_ip)
stage="$ZGW_TARGET_DIR/.upload"
names=(); for f in "${files[@]}"; do names+=("$(basename "$f")"); done

# Upload to a staging dir, then rename into place.  QNX refuses to overwrite an
# executable that is still running (e.g. under the debugger), but a rename
# replaces the directory entry atomically while the old process keeps its copy.
zgw_ssh "mkdir -p $ZGW_TARGET_DIR/bin $stage"
zgw_scp "${files[@]}" "root@$ip:$stage/"
zgw_ssh "cd $stage && for f in ${names[*]}; do mv -f \$f $ZGW_TARGET_DIR/bin/\$f; done; mkdir -p $ZGW_TARGET_DIR/etc"
# Configuration (routing table, ...) goes to /data/zgw/etc.
zgw_scp "$ZGW_ROOT"/config/* "root@$ip:$ZGW_TARGET_DIR/etc/"
# The services drop root after start-up (src/common/privilege.c). The cluster
# (uid 624) keeps its odometer in var/, so that directory is its own.
zgw_ssh "mkdir -p $ZGW_TARGET_DIR/var && chown -R 624:624 $ZGW_TARGET_DIR/var"
echo "deployed ${#files[@]} file(s) to $ip:$ZGW_TARGET_DIR/bin"
