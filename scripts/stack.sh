#!/bin/bash
# Start / stop the ZGW service stack on the QNX target.
#
#   scripts/stack.sh start [gateway options]   e.g.  scripts/stack.sh start -N
#   scripts/stack.sh stop
#   scripts/stack.sh status                    processes, threads and priorities
#   scripts/stack.sh logs                      tail of every service log
#
# Services log to /tmp/zgw/<name>.log on the target.
set -euo pipefail
source "$(dirname "$0")/env.sh"

BIN=$ZGW_TARGET_DIR/bin
SERVICES="zgw-watchdog zgw-telemetry zgw-comfort zgw-ids zgw-gateway devc-vcan"

start() {
    # The watchdog (if built) launches and supervises the services itself;
    # otherwise start them one by one.
    zgw_ssh "mkdir -p /tmp/zgw; rm -f /tmp/zgw/*.log; slay -f zgw-watchdog 2>/dev/null; sleep 0.3
        slay -f $SERVICES 2>/dev/null; sleep 0.3
        if [ -x $BIN/zgw-watchdog ]; then
            # NOTE: never 'cmd1 && nohup cmd2 &' - that backgrounds a subshell which
            # keeps the ssh session's stdout open, and ssh never returns.
            cd $BIN
            nohup ./zgw-watchdog -c $ZGW_TARGET_DIR/etc/services.conf -- $* \
                >/tmp/zgw/zgw-watchdog.log 2>&1 </dev/null &
        else
            cd $BIN
            nohup ./devc-vcan -p 62 >/tmp/zgw/devc-vcan.log 2>&1 </dev/null &
            sleep 0.3
            nohup ./zgw-gateway $* >/tmp/zgw/zgw-gateway.log 2>&1 </dev/null &
            if [ -x ./zgw-ids ]; then
                nohup ./zgw-ids >/tmp/zgw/zgw-ids.log 2>&1 </dev/null &
            fi
        fi
        sleep 1"
    status
}

stop() {
    # Watchdog first, otherwise it would restart what we stop.
    zgw_ssh "slay -f zgw-watchdog 2>/dev/null; sleep 0.3; slay -f $SERVICES 2>/dev/null; true"
    echo "stack stopped"
}

status() {
    zgw_ssh "for s in $SERVICES; do pidin -p \$s -f aenhp 2>/dev/null | tail -n +2; done" || true
}

logs() {
    zgw_ssh 'for f in /tmp/zgw/*.log; do echo "== $f"; tail -n 15 $f; done'
}

case "${1:-}" in
    start) shift; start "$@" ;;
    stop) stop ;;
    status) status ;;
    logs) logs ;;
    *) echo "usage: $0 start [gateway opts]|stop|status|logs" >&2; exit 1 ;;
esac
