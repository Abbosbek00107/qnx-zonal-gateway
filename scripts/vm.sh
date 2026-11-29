#!/bin/bash
# Manage the QNX 8.0 QEMU virtual machine.
#
#   scripts/vm.sh start     boot the VM in the background (headless)
#   scripts/vm.sh console   boot the VM in this terminal (Ctrl-A X to quit)
#   scripts/vm.sh stop      shut the VM down
#   scripts/vm.sh status    is it running? what is its IP?
#   scripts/vm.sh ssh       open a shell on the target
#   scripts/vm.sh rebuild   recreate the image from scratch (keeps ssh key)
set -euo pipefail
source "$(dirname "$0")/env.sh"

is_running() { pgrep -f "qemu-system-x86_64.*disk-qemu" >/dev/null; }

# Boot headless and fully detached (setsid): otherwise QEMU dies with SIGHUP as
# soon as the terminal or VS Code task that started it is closed.
boot_detached() {
    (cd "$QNX_VM_DIR" && setsid mkqnximage "$@" --run=-h >"$QNX_VM_DIR/vm.log" 2>&1 </dev/null)
}

stop_qemu() {
    zgw_ssh shutdown >/dev/null 2>&1 || true
    pkill -f "qemu-system-x86_64.*disk-qemu" 2>/dev/null || true
    for _ in $(seq 1 10); do is_running || return 0; sleep 1; done
    pkill -9 -f "qemu-system-x86_64.*disk-qemu" 2>/dev/null || true
    sleep 1
}

wait_for_ssh() {
    echo -n "waiting for QNX to boot"
    for _ in $(seq 1 60); do
        if zgw_ssh true 2>/dev/null; then echo " ready ($(zgw_target_ip))"; return 0; fi
        echo -n "."; sleep 1
    done
    echo " timeout"; return 1
}

case "${1:-status}" in
start)
    if is_running; then echo "VM already running ($(zgw_target_ip))"; exit 0; fi
    boot_detached
    wait_for_ssh
    ;;
console)
    cd "$QNX_VM_DIR" && exec mkqnximage --run
    ;;
stop)
    if ! is_running; then echo "VM not running"; exit 0; fi
    stop_qemu
    if is_running; then echo "failed to stop VM" >&2; exit 1; fi
    echo "VM stopped"
    ;;
status)
    if is_running; then
        ip=$(zgw_target_ip)
        echo "VM running, IP $ip"
        zgw_ssh 'uname -a' 2>/dev/null || echo "(ssh not reachable yet)"
    else
        echo "VM not running"
    fi
    ;;
ssh)
    shift; zgw_ssh "$@"
    ;;
rebuild)
    "$0" stop
    mkdir -p "$QNX_VM_DIR"
    boot_detached --type=qemu --arch=x86_64 --clean \
        --ssh-ident="$HOME/.ssh/id_ed25519.pub"
    wait_for_ssh
    ;;
*)
    sed -n '2,10p' "$0"; exit 1
    ;;
esac
