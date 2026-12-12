#!/bin/bash
# Pre-flight check before recording the demo video: is everything running,
# and is it in a clean state? Prints OK / FIX lines and what to do.
#
#   scripts/demo-check.sh          check only
#   scripts/demo-check.sh --reset  check, then reset statistics and the cabin
set -uo pipefail
source "$(dirname "$0")/env.sh" >/dev/null 2>&1
fails=0
ok()  { printf '  \e[32mOK\e[0m   %s\n' "$*"; }
fix() { printf '  \e[31mFIX\e[0m  %s\n' "$*"; fails=$((fails + 1)); }

echo "== QNX target"
if ! zgw_ssh true 2>/dev/null; then
    fix "target not reachable over ssh -> scripts/vm.sh start (WSL terminal 1)"
    echo; echo "$fails problem(s)"; exit 1
fi
ok "ssh root@$(zgw_target_ip)"
procs=$(zgw_ssh 'pidin -F "%U %N" | grep -E "devc-vcan|zgw-"')
for s in zgw-watchdog devc-vcan zgw-gateway zgw-ids zgw-comfort zgw-cluster zgw-telemetry zgw-hmi-bridge; do
    line=$(echo "$procs" | awk -v s="$s" '$2 == s {print; exit}')
    if [ -z "$line" ]; then
        fix "$s not running -> scripts/stack.sh start"
    else
        uid=$(echo "$line" | awk '{print $1}')
        if [ "$s" != zgw-watchdog ] && [ "$uid" = 0 ]; then
            fix "$s still runs as root (uid 0)"
        else
            ok "$s (uid $uid)"
        fi
    fi
done
mode=$(zgw_ssh '/data/zgw/bin/zgw-ctl stats' 2>/dev/null | grep -io "naive\|prioriti[sz]ed" | head -1)
[ "${mode,,}" = naive ] && fix "gateway is in NAIVE mode -> dashboard: Prioritised" || ok "gateway mode: ${mode:-prioritised}"

echo "== host (WSL)"
listening=$(ss -ltn 2>/dev/null)
port() { echo "$listening" | grep -q ":$1 "; }
port 8080  && ok "dashboard   http://localhost:8080" || fix "dashboard down -> python3 host/dashboard/server.py"
port 8090  && ok "cluster     http://localhost:8090" || fix "cluster down -> python3 host/cluster/server.py"
port 29540 && ok "HMI forward :29540 (Android)"   || fix "Android forward down -> python3 host/hmi/bridge_forward.py"
n=$(pgrep -fc "replay/zgw_replay.py" || true)
case "$n" in
    1) ok "one vehicle simulator" ;;
    0) fix "no vehicle simulator -> dashboard: Start simulator" ;;
    *) fix "$n simulators fight over E2E counters -> pkill -f zgw_replay.py, then dashboard: Start simulator" ;;
esac
free_mb=$(awk '/MemAvailable/ {print int($2/1024)}' /proc/meminfo)
[ "$free_mb" -ge 1500 ] && ok "WSL free memory ${free_mb} MB" || fix "WSL free memory only ${free_mb} MB -> close heavy apps"
if command -v adb.exe >/dev/null 2>&1 || command -v adb >/dev/null 2>&1; then
    adb=$(command -v adb.exe || command -v adb)
    "$adb" devices 2>/dev/null | grep -q "^emulator-5554" && ok "Android emulator-5554" \
        || echo "  --   Android emulator not running (fallback: dashboard 'Android HMI' buttons)"
fi

if [ "${1:-}" = --reset ] && port 8080; then
    echo "== reset"
    curl -s -X POST localhost:8080/api/reset >/dev/null && ok "statistics, quarantines and cabin reset"
fi
echo
[ "$fails" = 0 ] && echo "Ready to record." || echo "$fails problem(s) to fix before recording."
exit $((fails > 0))
