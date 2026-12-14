# Setup for the fleet viewer

What the fleet server and its page need on top of [dev-setup.md](dev-setup.md),
written down as it was done on 2026-12-04.

| Part | Needs | Where it is here |
| --- | --- | --- |
| The server, `server/` | Go 1.26 or newer: the SQLite module asks for it | Go 1.27.4 in the `qnx` WSL distro, at `~/go-sdk/go` |
| The page, `web/` | Node 22.17 or newer: SvelteKit 3 asks for it | Node 22.17 on Windows |
| msgscope itself | Nothing new | As before. The QNX build links `libsocket`, which is part of QNX. |

Any machine with Go and Node can build both. The split above is only how this
PC is set up.

## 1. Go

Ubuntu 22.04's own Go package is version 1.18, which is too old. Take the
archive from go.dev and check it:

```sh
curl -fsSLO https://go.dev/dl/go1.27.4.linux-amd64.tar.gz
sha256sum go1.27.4.linux-amd64.tar.gz     # compare with the SHA-256 on https://go.dev/dl/
mkdir -p ~/go-sdk && tar -C ~/go-sdk -xzf go1.27.4.linux-amd64.tar.gz
export PATH=$HOME/go-sdk/go/bin:$PATH     # also put this line in ~/.profile
go version
```

It takes 283 MB. In the `qnx` distro that is on drive D:.

Check, and build:

```sh
make server-test     # go vet and go test in server/
make server          # writes build/server/msgscope-server
```

The server needs one module from outside, `modernc.org/sqlite` v1.64.0, a
SQLite written in plain Go, and nine more that it pulls in. On a machine with
internet `go` fetches them by itself on the first build.

Start it and look:

```sh
build/server/msgscope-server            # listens on :8080, makes msgscope.db in this folder
build/server/msgscope-server --help     # the flags
```

## 2. The page

```sh
cd web
npm install        # 73 MB in node_modules
npm run build      # writes web/build/index.html
npm run check      # 0 errors
npm test           # the page's own logic; needs Node 22.6 or newer
```

Build the page first, then the server. `make server` copies `web/build` to
`server/webdist/app` and packs it into the binary, so the one file
`build/server/msgscope-server` is the server and the page. A server built
with no page still runs: it takes batches, and `/` says the page is missing.

On this PC Node is on Windows and Go is in the WSL distro. So `npm run build`
runs in PowerShell and `make server` in the distro. Both see the same folder.

The page was made with `npx sv create web --template minimal --types ts`, then
`@sveltejs/adapter-auto` was swapped for `@sveltejs/adapter-static` with
`fallback: 'index.html'`. That is SvelteKit 3: its settings are in
`vite.config.ts`, and there is no `svelte.config.js`.

## 3. How the pieces reach each other on this PC

```
QNX target in QEMU ──► 192.168.122.1:8080 ──► msgscope-server in the qnx WSL distro
Windows browser    ──► localhost:8080     ──►        (the same program)
```

- The QEMU target sits on the bridge `virbr0` inside WSL. To it, the WSL
  distro is `192.168.122.1`. Tried with `spike/push_try.c`: one HTTP POST
  from the target took 2 ms.
- Windows passes `localhost:8080` on to a program that listens inside WSL.
  Tried with a small listener.
- So the server runs inside the WSL distro, not on Windows. From the target,
  Windows itself is behind a firewall.

The address for AI assistants, `/mcp`, is on the same port.
[ask-the-trace.md](ask-the-trace.md) has how to use it.

## 4. A fleet with no QNX target

A recorded trace can act as a device, so one machine can play a whole fleet:

```sh
make host                           # msgscope for this machine: build/host/msgscope
tools/fleet_sim.sh -n 500 -t 300    # 500 devices for 5 minutes, against http://127.0.0.1:8080
```

Each played device replays one of the `t9` traces in `tests/fixtures` every 10
seconds. A replay sends its whole trace as one batch and is a run of its own.
Every 10 seconds the script prints what the server's device list says and how
long it took. At the end it adds up what each msgscope said it pushed and
dropped. It ends with 1 when a batch was dropped or a device is missing.

`make host-test` builds its own msgscope, `build/host/msgscope-checked`, with
the address and undefined-behaviour checkers on. It is several times slower.
Play a fleet with the plain one.

On this PC the repo is on a Windows drive, which is slow to start programs
from inside WSL. For the 500-device run the played devices ran from a copy on
the Linux disk:

```sh
mkdir -p /tmp/sim && cp build/host/msgscope tests/fixtures/t9*.kev /tmp/sim/
MSGSCOPE=/tmp/sim/msgscope TRACES="$(echo /tmp/sim/t9*.kev)" tools/fleet_sim.sh -n 500 -t 300
```

## What went wrong on the way

**The WSL distro had no way out to the internet.** On 2026-12-04 names
resolved, but nothing connected: not go.dev, not the Ubuntu archive, not
1.1.1.1. Windows itself was fine. Packets left the distro and no answer came
back, and the distro's own firewall tables had nothing that drops them, so the
fault is on the Windows side of WSL's network. It was not fixed that day.

What was done instead: Windows downloaded the Go archive to drive D:, and the
distro checked its SHA-256 and unpacked it from `/mnt/d`. The page's packages
were installed with the Node on Windows, in `web/` on drive F:, which both
sides see.

**The Go modules came through Windows too.** `go` fetches modules from inside
the distro, which it could not. So Windows downloaded them from
`proxy.golang.org` into a folder on drive D:, laid out the way Go's module
proxy is, and `go` was pointed at that folder:

```sh
export GOPROXY=file:///mnt/d/work/qnx/goproxy GOSUMDB=off GOFLAGS=-mod=mod
```

That took five rounds: Go names what it misses, Windows fetches it. 75 files,
53 MB, for 25 module versions. `GOSUMDB=off` is needed because `go` cannot
reach the checksum database either; so that check was done by hand instead:
every one of the 50 lines of `server/go.sum` was compared with what
`sum.golang.org` says, from Windows. All 50 match.

After the first build the modules are in Go's own cache (`~/go/pkg/mod`), and
the folder on D: is only needed again for a module that is new.

Not done: a restart of WSL (`wsl --shutdown`), which may bring the distro's
network back. It would also stop Docker Desktop's part of WSL and the QEMU
target.

**Inside the distro, `127.0.0.1` did not reach a server that listens on
every address.** Seen on 2026-12-07. The server was started inside the distro
with no `--listen`, so on `:8080`. From the same distro,
`curl http://127.0.0.1:8080` was refused, while `http://localhost:8080` and
`http://[::1]:8080` answered. Started with `--listen 127.0.0.1:8080`, the
server answered on `127.0.0.1`. The cause was not looked for. `--push` takes
an address and not a name, so a replayed device on this PC needs the server
started that way, or its `--push` pointed at another address of the distro.
