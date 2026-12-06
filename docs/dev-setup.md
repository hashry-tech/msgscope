# Dev setup: WSL2, QNX SDP 8.0, QEMU

How to build msgscope on Windows and run it on QNX 8.0 with no hardware.
The steps are written as they were done, on 2026-12-03. All of them worked.

| Part | State |
| --- | --- |
| 1. WSL2 distro `qnx` on drive D: | Done |
| 2. QEMU, gcc, make, Java in the distro | Done |
| 3. Free QNX licence | Done |
| 4. QNX Software Center and SDP 8.0 | Done |
| 5. Let QEMU use the network bridge | Done |
| 6. Build and boot a QNX image in QEMU | Done |
| 7. Check: hello world runs on the target | Done |

## Day to day

Open the distro and load the QNX tools:

```sh
wsl -d qnx
source ~/qnx800/qnxsdp-env.sh
```

Start, find and stop the QNX target. Run these in `~/qnx-vm`:

```sh
cd ~/qnx-vm
mkqnximage --run=-h     # start in the background
mkqnximage --getip      # prints the address, 192.168.122.72 so far
mkqnximage --stop       # stop
```

Log in as root, or copy a file over:

```sh
ssh -i ~/.ssh/qnx_vm_ed25519 root@$(mkqnximage --getip)
scp -i ~/.ssh/qnx_vm_ed25519 build/x86_64/msgscope root@$(mkqnximage --getip):/tmp/
```

There is a shortcut for that login in `~/.ssh/config` of the distro, under
the name `qnxvm`. It holds the address and the key, so this is enough:

```sh
ssh qnxvm
scp build/x86_64/msgscope qnxvm:/tmp/
```

If the target ever gets a new address, change `HostName` there.

Keep one terminal open on the distro while the target runs. WSL may stop a
distro that has no open terminal, and the target stops with it.

## Why this setup

QNX documents QEMU on Ubuntu, not on plain Windows. WSL2 gives us Ubuntu
inside Windows. Drive C: was almost full (4 GB free), so the distro lives on
drive D: and the Ubuntu that was already installed is not touched.

Source: [Using QNX SDP 8.0 with WSL2 on Windows](https://qnx.software/en/blog/2026/using-qnx-sdp-with-wsl2-on-windows).

## 1. WSL2 distro on drive D:

Run in PowerShell:

```powershell
wsl --install Ubuntu-22.04 --name qnx --location "D:\work\qnx\wsl" --no-launch
```

Result: a distro named `qnx`. Its disk is `D:\work\qnx\wsl\ext4.vhdx`,
7.4 GB with everything below installed. The default distro is still `Ubuntu`.

## 2. Tools in the distro

Run as root (`wsl -d qnx -u root`). The user is called `qnxdev` here; pick
your own name if you like:

```sh
useradd -m -s /bin/bash qnxdev
apt-get update
apt-get install -y qemu-system-x86 qemu-utils bridge-utils net-tools \
  libvirt-clients libvirt-daemon-system default-jre libswt-gtk-4-java \
  build-essential make git openssh-client sshpass unzip
usermod -aG sudo,kvm,libvirt qnxdev
printf '[boot]\nsystemd=true\n\n[user]\ndefault=qnxdev\n' > /etc/wsl.conf
```

Then in PowerShell, so the settings apply:

```powershell
wsl --terminate qnx
```

What was checked afterwards:

| Check | Result |
| --- | --- |
| Default user | `qnxdev` |
| `/dev/kvm` can be read and written by the user | yes |
| systemd | running |
| QEMU | 6.2.0 |
| gcc (for `make host-test`) | 11.4.0 |
| Java (for QNX Software Center) | OpenJDK 11 |

To make `sudo` work, set a password for the user yourself:

```powershell
wsl -d qnx -u root passwd qnxdev
```

Known warning: every `wsl` start prints `Failed to configure network
(networkingMode Nat), falling back to networkingMode Consomme`. It did no
harm: apt, the bridge and SSH to the target all work.

## 3. Free QNX licence

A new myQNX account has no licence. The License Manager says "No Data to
Display" until you ask for one.

1. Sign in to myQNX.
2. Open [Get QNX Everywhere](https://www.qnx.com/products/everywhere/) and
   ask for the free non-commercial licence. Read and accept its terms.
3. Go back to the myQNX License Manager. The licence shows as
   "QNX Software Development Platform 8.0 ... Non-Commercial", with the
   status **Deployed**.

QNX has a short video of these steps on its
[licence options page](https://qnx.software/en/developers/get-started/qnx-everywhere/licensing).

## 4. QNX Software Center and SDP 8.0

1. Sign in on the QNX site and download **QNX Software Center for Linux
   Hosts** from the
   [Software Center page](https://www.qnx.com/download/group.html?programid=29178).
2. Install it from PowerShell. It shows a licence agreement to accept:

```powershell
wsl -d qnx -- bash -lc 'cp /mnt/c/Users/YOUR_NAME/Downloads/qnx-setup-*-linux.run ~ && chmod +x ~/qnx-setup-*-linux.run && ~/qnx-setup-*-linux.run'
```

Put your Windows user name in place of `YOUR_NAME`.

3. Open the Software Center, sign in, and add an installation of
   **QNX Software Development Platform 8.0** in `/home/qnxdev/qnx800`:

```powershell
wsl -d qnx -- bash -lc '~/qnx/qnxsoftwarecenter/qnxsoftwarecenter'
```

4. Check the compiler:

```sh
source ~/qnx800/qnxsdp-env.sh
qcc
```

   It printed `cc: no files to process`, which means the SDP works.

Sizes: `~/qnx800` is 3.6 GB, `~/.qnx` 0.8 GB, `~/qnx` 0.2 GB.

## 5. Let QEMU use the network bridge

`mkqnximage` starts QEMU on the libvirt bridge `virbr0`. A normal user may
not do that until two things are set. Run as root (`wsl -d qnx -u root`):

```sh
mkdir -p /etc/qemu
echo 'allow virbr0' >> /etc/qemu/bridge.conf
chmod u+s /usr/lib/qemu/qemu-bridge-helper
```

## 6. Build and boot a QNX image in QEMU

A key pair for the test target only. Root login on the target needs one:

```sh
ssh-keygen -q -t ed25519 -N '' -C 'local QNX QEMU test VM' -f ~/.ssh/qnx_vm_ed25519
```

Build and start the image, with two CPUs:

```sh
source ~/qnx800/qnxsdp-env.sh
mkdir -p ~/qnx-vm && cd ~/qnx-vm
mkqnximage --type=qemu --arch=x86_64 --cpu=2 --ssh-ident=$HOME/.ssh/qnx_vm_ed25519.pub --run=-h
mkqnximage --getip
```

The build took a few seconds and the system booted in a few more. The
options are saved in `~/qnx-vm/local/options`, so later a plain
`mkqnximage --run=-h` is enough. The serial console output is in
`~/qnx-vm/output/qemu.out`.

One trap: do not pipe the output of `mkqnximage --run=-h` into another
program. QEMU keeps the pipe open, so the command never returns.

## 7. Check: hello world on the target

```sh
printf '#include <stdio.h>\nint main(void){ puts("hello from QNX"); return 0; }\n' > /tmp/hello.c
qcc -Vgcc_ntox86_64 -o /tmp/hello /tmp/hello.c
scp -i ~/.ssh/qnx_vm_ed25519 /tmp/hello root@192.168.122.72:/tmp/
ssh -i ~/.ssh/qnx_vm_ed25519 root@192.168.122.72 'uname -a; /tmp/hello'
```

Output:

```
QNX noname 8.0.0 2026/10/30-09:10:05EDT x86pc x86_64
hello from QNX
```

## What is on the target

Facts from the first boot that the rest of the work needs:

| Thing | Found |
| --- | --- |
| Kernel | `procnto-smp-instr`, the instrumented one |
| CPUs | 2 |
| Memory | 1 GB |
| `tracelogger` | `/system/bin/tracelogger` |
| `traceprinter` | Not on the target. Copy it from `$QNX_TARGET/x86_64/usr/bin/traceprinter`. |
| `libtraceparser.so` | Not on the target. msgscope links `libtraceparser.a` in, so it needs nothing copied. |
| `mkfifo`, `slay`, `pidin` | Present |
| `pipe` manager | Running |
| `/tmp` | A real disk folder (`/data/var/tmp`), 58 MB free |
| Free disk | `/data` 58 MB, `/system` 19 MB |

The SDP has what msgscope builds against: `sys/trace.h`,
`sys/traceparser.h` and `libtraceparser` for x86_64 and aarch64le.

## If QEMU under WSL2 stops working

Use VirtualBox on Windows instead. Install the QNX SDP
for Windows, then `mkqnximage --type=vbox --run`. QNX supports that pair.
