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

if pgrep -f "replay/zgw_replay.py" >/dev/null; then
    # a second simulator would fight over the E2E counters and skew the numbers
    echo "A vehicle simulator is already running (dashboard?). Stop it first:" >&2
    echo "  dashboard: Stop, or pkill -f zgw_replay.py" >&2
    exit 1
fi
sim=""
cleanup() {   # Ctrl-C or error: no simulator left behind, normal stack back
    [ -n "$sim" ] && kill "$sim" 2>/dev/null
    "$ZGW_ROOT/scripts/stack.sh" start >/dev/null 2>&1 || true
}
trap cleanup EXIT

"$ZGW_ROOT/scripts/deploy.sh" >/dev/null

run_mode() {
    local mode=$1 args=$2
    echo "=== gateway mode: $mode"
    "$ZGW_ROOT/scripts/stack.sh" start $args >/dev/null
    python3 "$ZGW_ROOT/host/replay/zgw_replay.py" sim --duration $((2 * T + 15)) >/dev/null 2>&1 &
    sim=$!
    sleep 3

    zgw_ssh "$CTL reset"
    sleep "$T"
    zgw_ssh "$CTL stats" | tee "$OUT/$mode-idle.txt"

    zgw_ssh "$CTL reset; nohup $ZGW_TARGET_DIR/bin/zgw-load -p 20 -d $T >/dev/null 2>&1 </dev/null &"
    sleep $((T + 2))   # the target's sshd (prio 10) is starved while the load runs
    zgw_ssh "$CTL stats; $CTL services" | tee "$OUT/$mode-load.txt"

    kill $sim 2>/dev/null || true
    wait $sim 2>/dev/null || true
    sim=""
}

run_mode prioritised ""
run_mode naive "-N"
# the EXIT trap leaves the normal stack running
echo "results in $OUT"
