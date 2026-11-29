#!/bin/bash
# Shared environment for all project scripts.  Source it, don't execute it:
#     source scripts/env.sh

# Repository root (works no matter where the script is called from)
ZGW_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
export ZGW_ROOT

# QNX SDP 8.0 toolchain
QNX_SDP="${QNX_SDP:-$HOME/qnx800}"
if [ -z "${QNX_HOST:-}" ]; then
    if [ -f "$QNX_SDP/qnxsdp-env.sh" ]; then
        # shellcheck disable=SC1091
        source "$QNX_SDP/qnxsdp-env.sh" >/dev/null
    else
        echo "error: QNX SDP not found at $QNX_SDP" >&2
        return 1 2>/dev/null || exit 1
    fi
fi

# QEMU image directory created by mkqnximage
export QNX_VM_DIR="${QNX_VM_DIR:-$HOME/qnx_vm}"

# Where binaries are installed on the target (/data is the writable partition)
export ZGW_TARGET_DIR="${ZGW_TARGET_DIR:-/data/zgw}"

export ARCH="${ARCH:-x86_64}"
export BUILD="${BUILD:-debug}"
export ZGW_BIN_DIR="$ZGW_ROOT/build/$ARCH-$BUILD/bin"

SSH_OPTS=(-o BatchMode=yes -o ConnectTimeout=5 -o StrictHostKeyChecking=accept-new
          -o UserKnownHostsFile="$HOME/.ssh/known_hosts_qnx" -o LogLevel=ERROR)

# Find the target IP.  Order: $QNX_IP override -> newest DHCP lease on virbr0.
zgw_target_ip() {
    if [ -n "${QNX_IP:-}" ]; then echo "$QNX_IP"; return 0; fi
    local status=/var/lib/libvirt/dnsmasq/virbr0.status
    [ -r "$status" ] || { echo "error: no DHCP lease file ($status)" >&2; return 1; }
    python3 - "$status" <<'EOF'
import json, sys
leases = json.load(open(sys.argv[1]))
if not leases:
    sys.exit("error: no DHCP leases - is the QNX VM running?")
print(max(leases, key=lambda l: l["expiry-time"])["ip-address"])
EOF
}

zgw_ssh() { ssh "${SSH_OPTS[@]}" "root@$(zgw_target_ip)" "$@"; }
zgw_scp() { scp "${SSH_OPTS[@]}" "$@"; }
