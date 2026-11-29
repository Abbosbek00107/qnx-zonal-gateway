#!/bin/bash
# Start the QNX remote debug agent (pdebug) on the target and write a small gdb
# script (build/target.gdb) that connects to it.  The VS Code "Debug on QNX"
# configuration runs this as its preLaunchTask and then `source`s that file, so
# the debugger always finds the VM even when its DHCP address changes.
set -euo pipefail
source "$(dirname "$0")/env.sh"

PORT="${PDEBUG_PORT:-8000}"
ip=$(zgw_target_ip)

zgw_ssh "slay -f pdebug >/dev/null 2>&1; pdebug $PORT >/dev/null 2>&1 &"
sleep 0.5

mkdir -p "$ZGW_ROOT/build"
echo "target qnx $ip:$PORT" > "$ZGW_ROOT/build/target.gdb"
echo "pdebug listening on $ip:$PORT"
