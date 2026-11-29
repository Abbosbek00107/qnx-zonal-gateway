# Development environment

Tested on Windows 11 + WSL2 (Ubuntu 24.04). A native Ubuntu 22.04/24.04 host
works the same way — skip the WSL-specific steps.

## 1. Host packages

```bash
sudo apt update
sudo apt install -y qemu-system-x86 qemu-utils libvirt-daemon-system bridge-utils \
                    net-tools openssh-client build-essential python3
sudo usermod -aG kvm,libvirt $USER        # log out / `wsl --shutdown` afterwards
```

QEMU networking uses the libvirt `virbr0` bridge:

```bash
sudo systemctl enable --now libvirtd
sudo virsh net-start default 2>/dev/null; sudo virsh net-autostart default
sudo mkdir -p /etc/qemu && echo "allow virbr0" | sudo tee /etc/qemu/bridge.conf
sudo chmod u+s /usr/lib/qemu/qemu-bridge-helper
```

## 2. QNX SDP 8.0

1. Request a free *QNX Everywhere* licence:
   <https://qnx.software/en/developers/get-started/qnx-everywhere>
2. Install **QNX Software Center 2.0.4 (Linux host)** from myQNX.
3. In the Software Center add the licence and install
   **QNX Software Development Platform 8.0** into `~/qnx800`.
4. `echo 'source ~/qnx800/qnxsdp-env.sh' >> ~/.bashrc`

## 3. QNX target (QEMU)

```bash
ssh-keygen -q -t ed25519 -N '' -f ~/.ssh/id_ed25519   # root login on the image uses this key
scripts/vm.sh rebuild                                   # mkqnximage --type=qemu ... --ssh-ident
scripts/vm.sh status
```

The scripts discover the VM address from the libvirt DHCP lease, so no IP has to
be configured. Override with `QNX_IP=a.b.c.d` if needed.

## 4. VS Code

Open the repository **through WSL** (`code .` from a WSL shell, or
*WSL: Open Folder in WSL*) and install the recommended extensions.

| Action | How |
|---|---|
| Build | `Ctrl+Shift+B` |
| Run on target | *Terminal → Run Task → QNX: Run on target* |
| Debug on target | `F5` → **Debug on QNX** (gdb ↔ pdebug) |
| VM control | tasks **VM: Start / Stop / Status / Shell on target** |
