#!/bin/bash
# Mixed-criticality benchmark: gateway latency with and without CPU overload,
# prioritised vs naive gateway.  Results go to build/bench/.
#
#   scripts/bench.sh [seconds_per_phase]      (default 10)
#
# For each gateway mode:
#   1. start the stack, feed the simulated vehicle
#   2. phase "idle": measure for N seconds
#   3. phase "load": zgw-load saturates every CPU at FIFO 20 (a runaway
#      infotainment app) for N seconds, measure again
set -euo pipefail
source "$(dirname "$0")/env.sh"

T=${1:-10}
OUT=$ZGW_ROOT/build/bench
CTL=$ZGW_TARGET_DIR/bin/zgw-ctl
mkdir -p "$OUT"

"$ZGW_ROOT/scripts/deploy.sh" >/dev/null

run_mode() {
    local mode=$1 args=$2
    echo "=== gateway mode: $mode"
    "$ZGW_ROOT/scripts/stack.sh" start $args >/dev/null
    python3 "$ZGW_ROOT/host/replay/zgw_replay.py" sim --duration $((2 * T + 15)) >/dev/null 2>&1 &
    local sim=$!
    sleep 3

    zgw_ssh "$CTL reset"
    sleep "$T"
    zgw_ssh "$CTL stats" | tee "$OUT/$mode-idle.txt"

    zgw_ssh "$CTL reset; nohup $ZGW_TARGET_DIR/bin/zgw-load -p 20 -d $T >/dev/null 2>&1 </dev/null &"
    sleep $((T + 2))   # the target's sshd (prio 10) is starved while the load runs
    zgw_ssh "$CTL stats; $CTL services" | tee "$OUT/$mode-load.txt"

    kill $sim 2>/dev/null || true
    wait $sim 2>/dev/null || true
}

run_mode prioritised ""
run_mode naive "-N"
"$ZGW_ROOT/scripts/stack.sh" start >/dev/null   # leave the normal stack running
echo "results in $OUT"
