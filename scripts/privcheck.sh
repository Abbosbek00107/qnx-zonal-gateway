#!/bin/bash
# Show the least-privilege set-up on the running target (for reviewers and
# the demo video). Read-only except for one denied and one allowed test frame
# on the comfort bus.
#
#   scripts/privcheck.sh
set -euo pipefail
source "$(dirname "$0")/env.sh"

zgw_ssh 'B=/data/zgw/bin
echo "== who runs what (uid 0 = root)"
pidin -F "%a %U %N" | grep -E "devc-vcan|zgw-"
echo
echo "== what each service kept after start-up"
grep -h "dropped root" /tmp/zgw/*.log | sort -u | sed "s/; verified.*//"
echo
echo "== the bus policy devc-vcan enforces (/data/zgw/etc/vcan.acl)"
grep -v "^#" /data/zgw/etc/vcan.acl | grep .
echo
echo "== act as a compromised hmi-bridge (uid 626) and send a brake frame (ESC_Brake 0x100) on the chassis bus"
on -u 626:626 $B/zgw-cansend 0 100#FFFF000000000000 2>&1 || true
echo "== same identity, its own comfort bus (HU_MediaRequest play)"
on -u 626:626 $B/zgw-cansend 1 370#0100 2>&1 && echo "sent (allowed by policy)"
echo
echo "== devc-vcan audit log"
grep DENIED /tmp/zgw/devc-vcan.log | tail -3'
