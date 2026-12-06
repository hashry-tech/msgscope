# msgscope

Watch QNX message passing live.

QNX programs talk by passing messages: a client sends and waits, a server
receives and replies. `msgscope` runs on a QNX 8.0 machine and shows every one
of those calls as it finishes: who called whom, what kind of message it was,
how long it waited, how long the server took, what came back, and who is
blocked right now.

[![The msgscope demo video](docs/youtube-thumbnail.png)](https://youtu.be/AZCT8b-sr_Y)

Watch the [demo video](https://youtu.be/AZCT8b-sr_Y). It is 2 minutes long.

```
# ./msgscope --name demo_client
TIME          CLIENT               SERVER               TYPE               WAIT   SERVICE     TOTAL  RESULT
13:56:34.222  demo_client/1        demo_server/1        0x200               1us    50.2ms    50.3ms  ok
13:56:34.222  demo_client/1        pipe/3               devctl              2us      11us      12us  ENOSYS
13:56:34.222  demo_client/1        pipe/3               write               1us      24us      25us  ok
13:56:34.374  demo_client/1        demo_server/1        0x200               2us    50.9ms    50.9ms  ok
13:56:34.374  demo_client/1        pipe/3               write               2us      71us      73us  ok
```

The client calls the demo server, which works for 50 ms, and then writes a
line to its terminal. `0x200` is the demo's own message type. `write` and
`devctl` are QNX's names for the messages behind `write()` and `devctl()`.

```
13:56:53.072  demo_client/1        demo_server          0x200                 -         -   100.9ms  ETIMEDOUT
```

And this call got no answer: the client gave up after 100 ms.

```
# ./msgscope --table
msgscope  QNX 8.0.0 x86pc  pairs 19  calls 381  lost 0  partial 1  02:10:26
CLIENT               SERVER                  CALLS       AVG       MAX  UNBLOCKED  BLOCKED NOW
demo_client          demo_server                 0         -         -          0  1 (1001.8ms)
sh                   procnto-smp-instr          37      59us     916us          0  -
io-sock              io-usb-otg                 57      43us     405us          0  -
```

All of it is real output from a QNX 8.0 target. In the table, `demo_client`
has been waiting on `demo_server` for one second.

Without this tool you record a trace with `tracelogger`, copy the file off the
target, open it in the IDE or run `traceprinter`, and match each send to its
reply by hand.

## What you need

| | |
| --- | --- |
| QNX version | QNX SDP 8.0. The free QNX Everywhere licence is enough. |
| Target | QNX 8.0 on x86_64. Tested on a QEMU virtual machine made with `mkqnximage`, 2 CPUs. |
| Toolchain | `qcc` from the SDP, on a Linux host. Tested on Ubuntu 22.04 under WSL2. |

The build also makes an aarch64 binary. It has never been run: there was no
ARM target to try it on.

[docs/dev-setup.md](docs/dev-setup.md) has every step to get from a Windows PC
with nothing installed to a QNX target running in QEMU.

The fleet viewer, one web page for many devices, is a second program. To
build it you also need Go 1.26 or newer and Node 22.17 or newer. See
[Many devices](#many-devices).

## Build

```sh
source ~/qnx800/qnxsdp-env.sh
make
```

This gives `build/x86_64/msgscope` and `build/aarch64le/msgscope`, and two demo
programs next to each: `demo_server` and `demo_client`. msgscope links QNX's C
library and its socket library, `libsocket`, and nothing else.

## Run it on the target

Copy the programs over. `mkqnximage --getip`, run in the folder of your QEMU
image, prints the target's address:

```sh
scp build/x86_64/msgscope build/x86_64/demo_server build/x86_64/demo_client root@<target>:/tmp/
```

If you followed the setup guide, add `-i ~/.ssh/qnx_vm_ed25519` to `scp` and
`ssh`: root can only log in to that target with the key.

Log in to the target as root, start the demo server, and start msgscope:

```sh
cd /tmp
./demo_server --work-ms 50 &
./msgscope --name demo_client
```

From a second login, make some calls:

```sh
/tmp/demo_client --count 3
```

The first terminal shows one line per call, about a second after it happens:
the client's three calls to the demo server, and around them the calls the
client makes to start up and to print. Stop msgscope with Ctrl+C.

msgscope must run as root, because it starts `tracelogger`. Only one
`tracelogger` can run on a system at a time.

## Flags

| Flag | What it does |
| --- | --- |
| (none) | One line per finished call. |
| `--table` | A live table: one row per pair of programs, redrawn every second. Needs a terminal. |
| `--json` | One JSON object per finished call, one per line. |
| `--pid N` | Only calls to or from process N. |
| `--name TEXT` | Only calls where a program's name contains TEXT. |
| `--min-us N` | Only calls that took at least N microseconds. |
| `--read FILE` | Replay a recorded `.kev` trace file instead of tracing live. Needs no root. |
| `--no-types` | Do not ask the kernel for the entry and exit of `MsgSend`. No TYPE, and RESULT says less. About 10% less trace data. |
| `--help` | The usage text. |
| `--push URL` | Also send a summary of all calls to a fleet server, like `http://192.168.1.10:8080`, every 10 seconds. Plain HTTP only. Use an address, not a name. |
| `--device NAME` | The name this device reports to the server. Without it: the hostname. |
| `--push-every S` | Seconds per summary. Without it: 10. |
| `--push-slow-ms N` | Calls that took N milliseconds or more are also sent in full. Without it: 10. |
| `--quiet` | Print no calls on the terminal. |

`--push` is the device's half of the fleet viewer: many devices, one web page.
See [Many devices](#many-devices).

Start with `--table` or `--name`. With no filter the lines view prints every
call on the system, and an idle QNX system makes about 120 a second.

## Reading the output

| Column | Meaning |
| --- | --- |
| `TIME` | When the call ended. |
| `CLIENT`, `SERVER` | Program name and thread id. A program whose name is not known shows as `pid N`. When the two are wider than the column, the name is cut and the thread id is kept: thread 16 of `procnto-smp-instr` shows as `procnto-smp-inst/16`. |
| `TYPE` | What kind of message the call was. See below. |
| `WAIT` | From the send until the server received the message. Long when the server is busy with something else. |
| `SERVICE` | From the receive until the reply: how long the server held the message. Often called service time. The server may be working, asleep, or waiting on another server. |
| `TOTAL` | From the send until the end: how long the client was stuck. `WAIT` plus `SERVICE`. |
| `RESULT` | What the client got back. See below. |

### TYPE

A QNX message starts with a 16-bit type. msgscope shows it by the name the QNX
headers give it, in lower case and without the `_IO_` in front:

| TYPE | The message | Sent by, for example |
| --- | --- | --- |
| `read`, `write`, `close`, `stat`, `lseek`, `devctl`, `dup` | `_IO_READ`, `_IO_WRITE`, and so on | `read()`, `write()`, `close()`, ... |
| `open`, `unlink`, `rename`, `readlink`, `link` | `_IO_CONNECT` with that subtype | `open()`, `unlink()`, ... |
| `combine` | `_IO_CONNECT` with the subtype `_IO_CONNECT_COMBINE`: a path lookup with one more message in the same call | `stat()` on a path |
| `msg` | `_IO_MSG`: a resource manager's own messages | drivers talking to each other |
| `mem_map`, `mem_ctrl` | `_MEM_MAP`, `_MEM_CTRL`, to the process manager | `mmap()`, `munmap()`, `mprotect()` |
| `proc_spawn`, `proc_wait` | `_PROC_SPAWN`, `_PROC_WAIT` | starting a program, waiting for it |
| `sys_conf` | `_SYS_CONF` | `sysconf()`, `confstr()` |
| `0x200` | A type with no QNX name: a program's own. The demo uses 0x200. | `MsgSend()` with your own messages |
| `-` | The trace does not say. | A call that began before msgscope did, an old trace file, `--no-types` |

84 types have names. A long name is cut to 13 characters. With `--json`, `type`
is the full header name, such as `_IO_CONNECT_OPEN`, and `type_id` the number.

The type is the first 16 bits of the message and nothing more. That it is a
type at all is a QNX convention: every resource manager follows it, and a
program with its own messages may not.

### RESULT

| RESULT | Meaning |
| --- | --- |
| `ok` | `MsgSend()` returned without an error. |
| an error name, such as `ENOENT`, `ETIMEDOUT`, `ENOSYS` | `MsgSend()` failed with that error. This is what the client got. For a call that timed out or whose server died, WAIT or SERVICE is `-`. |

Many failures are normal. A shell looking for a program along its `PATH` gets
`ENOENT` for every folder that does not have it.

When the trace does not hold the exit of `MsgSend`, RESULT falls back to how
the call ended on the server's side. That is the case for an old trace file,
with `--no-types`, and for a thread that died before its call returned:

| RESULT | Meaning |
| --- | --- |
| `reply` | The server called `MsgReply()`. |
| `status` | The server called `MsgError()`, which carries only a status code. Resource managers end many normal calls this way, so this is not always a failure. |
| `unblocked` | No reply came: the client timed out before the server received the message, or the server died. |

With `--json` both are there: `result` is always one of these three words, and
`ok`, `status`, `errno` and `error` say what `MsgSend()` returned, or are null.

In the table, `BLOCKED NOW` is the number of calls open right now and the age
of the oldest. `UNBLOCKED` counts finished calls that got no reply.

The top line of the table and the last line msgscope prints carry two more
counts:

- **partial**: calls msgscope could not follow from start to end, and so did
  not show. A call that was already open when msgscope started is one.
- **lost**: events the kernel dropped because the system logged them faster
  than they could be read. When that happens msgscope forgets every open
  call, because it can no longer be sure of any of them.

msgscope's rule is that a missing line is better than a wrong one.

### One thing that may surprise you

A timeout does not always end a call. On a channel made with `name_attach()`,
a client that times out while the server is working on its message is not
freed. The kernel tells the server, and the client stays blocked until the
server answers. msgscope shows such a call with its real end, not at the
timeout. You can see it with the demo:

```sh
./demo_server --work-ms 300 &
./demo_client --count 1 --timeout-ms 100
```

The client asked for 100 ms and waits 300. The line says `ok`: the reply came,
late.

## The demo programs

```
demo_server [--busy-ms N] [--work-ms N] [--no-reply]
demo_client [--every-ms N] [--count N] [--timeout-ms N]
```

| To see | Run |
| --- | --- |
| Service time | `demo_server --work-ms 50` |
| Wait time | `demo_server --busy-ms 300` and two clients at once |
| A call that times out before the server takes it: `ETIMEDOUT`, with `-` under WAIT and SERVICE | `demo_server --busy-ms 300` and `demo_client --count 3 --every-ms 100 --timeout-ms 100`. The second call is the one. |
| A timeout the server has to answer: `ETIMEDOUT`, with a SERVICE time | `demo_server --no-reply` and `demo_client --timeout-ms 100` |
| A call blocked for seconds | `demo_server --work-ms 3000` and `msgscope --table` |

## Replay a recorded trace

msgscope can read a `.kev` file that `tracelogger` wrote:

```sh
tracelogger -c -w -F1 -F2 -F7 -s 5 -f /tmp/mine.kev
./msgscope --read /tmp/mine.kev --table
```

A file recorded with `-F1` has no kernel calls in it, so TYPE shows `-` and
RESULT the three fallback words. Leave `-F1` out and the file holds every
kernel call: it is more than twice as big, and msgscope reads the send calls
out of it and shows types and results.

Replay also works on the build machine, with no QNX target at all. The
`t9` traces in the repo were recorded with the send calls in them:

```sh
make host
build/host/msgscope --read tests/fixtures/t9a.kev --name demo_client
```

## How it works

```
tracelogger -> pipe -> source -> decoder -> tracker -> filter -> view
```

- **source** starts `tracelogger -c -w -D 1 -F1 -F2 -F7 -f -` and reads its
  output through a pipe. When msgscope stops, or is killed, `tracelogger`
  stops too.
- Once the stream has started, msgscope calls **`TraceEvent()`** to add four
  events that `tracelogger`'s flags cannot pick: the entry and the exit of
  `MsgSendv` and `MsgSendvnc`. `-F1` keeps every other kernel call out, so
  this costs about 10% more data, not 120%.
- **decoder** reads the kernel trace format itself. The stream holds whole
  buffers per CPU, so it merges the CPUs by time.
- **tracker** follows each call per client thread: the entry of `MsgSend`,
  which holds the message type; `SND_MESSAGE`; `REC_MESSAGE`; `REPLY_MESSAGE`
  or `MSG_ERROR`; and the exit of `MsgSend`, which holds what it returned.
  The exit is the end of the call. Without the entry and exit events it
  matches the three in the middle, and has to work out the end of a call with
  no reply from what the thread does next.
- **view** prints lines, the table or JSON, once per batch of events.

### The QNX parts it uses

- The **instrumented kernel**, `procnto-smp-instr`, which logs every send,
  receive, reply and thread state change.
- **`tracelogger`**, to get those events out of the kernel as a live stream.
- **`TraceEvent()`**, to add single kernel-call events to a running trace:
  `_NTO_TRACE_ADDEVENT` with `_NTO_TRACE_KERCALLENTER` and
  `_NTO_TRACE_KERCALLEXIT`. This is in `src/ktrace.c`, the only file with
  QNX-only code.
- The **kernel trace event format** of `<sys/trace.h>`: the classes, the
  events and their data. The decoder's constants are copied from that header,
  from `<sys/states.h>` and from `<sys/kercalls.h>`.
- The **message types** of `<sys/iomsg.h>`, `<sys/sysmsg.h>`,
  `<sys/procmsg.h>`, `<sys/memmsg.h>` and `<sys/pathmsg.h>`, and the error
  numbers of `<errno.h>`. `make names` reads them from the SDP into
  `src/msgnames_gen.h`: names and numbers only.
- **Message passing itself**, in the demo programs: `name_attach()`,
  `name_open()`, `MsgSend()`, `MsgReceive()`, `MsgReply()`, `MsgError()`,
  `TimerTimeout()` and the unblock pulse.

QNX's own `traceparser` library is not used. It needs a file it can seek in,
and cannot read a live stream.

[docs/day-one-tests.md](docs/day-one-tests.md) has the measurements behind all
of this: the stream layout, what each event holds, and the traces that show
it. [docs/message-types-test.md](docs/message-types-test.md) has the test
behind the types and results.

Want to build this yourself? [docs/tutorial-live-trace.md](docs/tutorial-live-trace.md)
is a tutorial that builds a small live tracer in four steps, each one a
program you run on the target.

## Many devices

One terminal per device does not go far. With `--push`, a device also sends a
summary of its calls to one server, and one web page shows every device: is it
online, how busy is it, what is its slowest call, how much fails, and what is
blocked right now. A click on a device shows its pairs of programs, its slow
calls in full, and a live tail of every call as it ends.

```
QNX device: msgscope --push ──┐
QNX device: msgscope --push ──┼──► msgscope-server ──► http://<server>:8080 in a browser
a recorded trace, replayed  ──┘    one program, one SQLite file
```

### From nothing to the page

The server builds on any machine with Go 1.26 or newer and Node 22.17 or newer.
It needs no QNX. Node is only needed to build: the page is packed into the
server, which is then one file to copy and run.

```sh
make web server                 # the page, then the server with the page in it
build/server/msgscope-server    # listens on port 8080, keeps its data in ./msgscope.db
```

On each QNX target, as root. The address is the server machine's, as the
target sees it:

```sh
./msgscope --push http://192.168.1.10:8080 --device car-1 --quiet
```

Then open `http://localhost:8080` on the server machine. The device is there
within 10 seconds.

With no QNX target at hand, a recorded trace can act as a device:

```sh
make host
tools/fleet_sim.sh -n 2 -t 120
```

That plays two devices, `sim-001` and `sim-002`, for two minutes. Each
replays one of the traces in `tests/fixtures` every 10 seconds, with
`msgscope --read FILE --push URL --device NAME`.

[docs/fleet-setup.md](docs/fleet-setup.md) has the toolchain steps, and how a
QEMU target reaches a server on the same PC: at `192.168.122.1`.

### What a device sends, and what it does not

Every 10 seconds, one HTTP POST of a few kilobytes:

- One row per client, server, message type and result: how many calls, their
  time added up, and the longest.
- The calls that have been blocked for 10 ms or more at that moment, at most 100.
- In full, only the calls that took 10 ms or more or got no reply. At most
  200 per batch; the rest are counted.
- The device's name, its QNX release and machine, and three counts: lost
  events, partial calls, dropped batches.

Not sent: fast calls one by one, and anything of a message but its type.
msgscope never has more than that.

A click on "Live tail" on a device's page changes that for 60 seconds: the
device sends every call, in batches one second apart, and they scroll by on
the page. The server keeps only the slow ones and those with no reply. The
tail starts with the device's next batch and ends by itself, also when the
server is gone by then.

If the server is slow or gone, msgscope keeps reading the trace at full
speed. Batches wait in a queue of 30. When it is full the oldest is dropped
and counted, and the page shows the count. A replayed file waits for room
instead, for as long as the server takes batches: up to 10 seconds without
one, and until Ctrl+C.

[docs/wire-format.md](docs/wire-format.md) has every line and key.

### Reading the page

| On the page | Meaning |
| --- | --- |
| online, late, offline | The device's last batch came less than 30 seconds ago, less than 5 minutes ago, or longer ago. |
| Calls/s, Failed | Over the last minute. Failed is the share of calls that ended with an error or with no reply. `ENOENT` is not counted: path searches answer it all the time. |
| Worst call | The longest call of the last 15 minutes, and whose it was. Red from one second. |
| Blocked now | Calls that had been blocked for 10 ms or more at the end of the device's last batch, and the age of the oldest. |
| "2 devices use this name" | Two msgscope runs send under one name at the same time. Give each device its own `--device`. |

### Flags

The device's flags are in the table further up: `--push`, `--device`,
`--push-every`, `--push-slow-ms`, `--quiet`. The server's:

| Flag | What it does |
| --- | --- |
| `--listen ADDR` | Where to listen. Without it: `:8080`, on every address of the machine. |
| `--data FILE` | The data file. Without it: `msgscope.db` in the folder the server is started in. |
| `--keep-summaries AGE` | Summary rows older than this are deleted. Without it: `30d`. |
| `--keep-calls AGE` | Single calls older than this are deleted. Without it: `7d`. |
| `--late-after AGE` | A device that has not sent for this long shows as late. Without it: `30s`. |
| `--offline-after AGE` | And as offline after this long. Without it: `5m`. |

`tools/fleet_sim.sh` takes `-n` devices, `-t` seconds, `-e` seconds between a
device's batches, `-s` the server's URL and `-p` the first part of the device
names.

### How many devices

Tried with `tools/fleet_sim.sh` on one PC: 500 played devices for 5 minutes.
Each sent a batch of about 95 summary rows every 10 seconds. The idle QEMU
target sends about 15.

| What | Measured |
| --- | --- |
| Batches | 14,934 sent, 14,934 stored, none dropped |
| The device list, `/api/devices` | 45 ms at most |
| The fleet table, `/api/fleet/pairs` | 55 to 75 ms |
| The server's answer to one more small batch, under that load | Half within 1 ms, 95% within 4 ms, the longest 0.65 s |
| The server | A third of one CPU core, 30 MB of memory |
| The data file | 142 MB: about 100 bytes per summary row |

Worked out from that row size: a device that sends 15 rows every 10 seconds
fills about 13 MB a day. `--keep-summaries` on the server and `--push-every`
on the device are the two ways to make that less.

That PC has a slow disk: a sync to it takes 70 ms. SQLite writes to a log
first. The server moves the log into the data file every 2 seconds, between
the batches and not inside one. The log file itself grows to 256 MB and is
then written over from its start; that is the 0.65 s. A device whose answer
is late waits and loses nothing.

### It trusts its network

This first phase has no HTTPS, no login and no device tokens. Anyone who can
reach port 8080 can read the page and can push made-up data. Run it on a
network you trust. `--listen 127.0.0.1:8080` keeps the server to its own
machine; then only replayed devices on that machine reach it. `--push` takes
plain `http://` only and refuses `https://`. TLS, a
token per device and a login are the next phase.

## What it cannot do

- **It shows the type of a message, not the rest of it.** The trace holds the
  first 12 bytes of each message. msgscope shows the first two, as the type.
- **Without the entry and exit of `MsgSend` it knows less.** That is the case
  with `--no-types`, and for a trace file recorded with `-F1`. There is no
  TYPE then, RESULT cannot tell a failure from a normal status reply, and one
  case comes out wrong: when a shell starts a child, the kernel wakes the
  shell's thread in the middle of its call, and msgscope takes that for a
  call that ended with no reply (`unblocked`). With the exit event it sees
  the real end.
- **Pulses and signals are not shown.** Only calls that wait for a reply.
- **It runs about one second behind.** `tracelogger` flushes once a second.
- **It is tested on one system only**: QNX 8.0.0 on x86_64 in QEMU. It checks
  the trace version in the stream and refuses one it does not know. The
  layout of the entry and exit events was measured there too. An event in any
  other shape is skipped, and the call then shows no type and no error name.
- **A reader that reads one byte at a time makes it run away.** Whatever
  reads msgscope's output makes message calls to do so, and those calls show
  up too. msgscope writes once per batch, so `grep`, `cat` and an SSH
  terminal are fine. A shell `while read` loop is not: use a filter, so that
  little is printed.

- **The fleet viewer trusts its network.** No HTTPS, no login, no device
  tokens yet. See [It trusts its network](#it-trusts-its-network).
- **The fleet viewer was tried with 500 played devices, not 500 real ones.**
  A played device replays a recorded trace, so it sends the same calls each
  time. Live, it was tried with one QEMU target.
- **More than five open tabs of the page stall.** Each open page holds one
  live connection, and over plain HTTP a browser allows six to one server.
- **A device is known by its name.** Two devices that send under one name
  show as one row, with a warning.

If a `tracelogger` is ever left running, stop it with `slay tracelogger`.

## Tests

```sh
make host-test
```

204 tests, and none of them needs QNX: they build with the host's `gcc` and
run in under a minute, with the address and undefined-behaviour checkers on.

| Suite | Tests | What it covers |
| --- | --- | --- |
| `test_tracker` | 58 | Matching calls. The event sequences are copied from traces of a real target. |
| `test_decoder` | 27 | Reading the trace format, and the decoder and tracker together on recorded traces. |
| `test_views` | 24 | The three views, the table's rows, the filters. |
| `test_source` | 11 | Starting and stopping `tracelogger`, with a stand-in script. |
| `test_args` | 8 | The flags. |
| `test_names` | 4 | The names of message types and errors. |
| `test_batch` | 19 | The summaries and batches a device sends to a fleet server. |
| `test_push` | 15 | The sender: a slow server, a lost answer, a full queue, a server that comes back, a replay that must not hang, a tail that starts and ends. |
| `test_cli` | 38 | The real program, replaying the recorded traces, also into a stand-in fleet server. And `tools/fleet_sim.sh`. |

The fleet viewer has its own:

```sh
make server-test      # 61 Go tests: the wire format, storing, the API, the live stream, the tail
cd web && npm test    # 16 tests of the page's own logic
```

The Go tests read batches that the real msgscope made from the recorded
traces, so both sides are tested on the same bytes.

The recorded traces are in [tests/fixtures](tests/fixtures/README.md). Every
finished call msgscope finds in them was compared with the output of QNX's
`traceprinter` for the same trace, using separate code. In the five traces
without the send events, 3,823 of 3,824 calls are the same to the microsecond,
and the last one was confirmed by its events in the trace. In the four traces
with them, all 3,637 calls are the same; of the 3,019 that have a type and a
result on both sides, every result is the same, and so is every type but 6,
which the events of the thread itself confirm.

The design was also checked as a state machine with TLA+, in three models:
one for capture and the terminal viewer, one for call types and results, and
one for the fleet viewer.
The first model found three bugs before any code was written, and confirmed a
fourth that a test on the target had turned up. The second found none; a
recorded trace found one instead. The third, for the fleet viewer, found
three more before its code: two devices under one name had a batch counted
twice, a full queue made a batch vanish without a count, and a lost answer
left the page waiting for a tail that never started. The models, their rules
and how to run them are in [docs/models](docs/models/README.md).

## What is in the repo

| Folder | Content |
| --- | --- |
| `src/` | msgscope: about 4,200 lines of C, and a table of names made from the QNX headers. |
| `tools/` | `gen_names.py`, which makes that table, and `fleet_sim.sh`, which plays many devices. |
| `demo/` | The two demo programs. |
| `server/` | The fleet server: about 2,000 lines of Go. Its one outside module is a SQLite written in plain Go. |
| `web/` | The fleet page: about 1,300 lines of SvelteKit. Built to plain files that the server packs in. |
| `tests/` | The tests, the recorded traces, and stand-ins for `tracelogger` and the fleet server. |
| `docs/` | The setup guides, the tutorial, the wire format, the measurements, and the TLA+ models. |
| `tutorial/` | The four small programs of the tutorial: a live tracer built in four steps. |
| `spike/` | The helper programs and scripts used to measure and to check on the target. |

## Licence

Apache License 2.0. See [LICENSE](LICENSE).

Built for the QNX Global Hackathon 2026, in the Developer Tooling & Host Tools
category.
