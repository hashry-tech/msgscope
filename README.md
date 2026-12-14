# msgscope

Watch QNX message passing live.

QNX programs talk by passing messages: a client sends and waits, a server
receives and replies. `msgscope` runs on a QNX 8.0 machine and shows every one
of those calls as it finishes: who called whom, what kind of message it was,
how long it waited, how long the server took, what came back, and who is
blocked right now. It also shows which call was made inside which, so you can
see where a slow call spent its time, and it raises an alarm when calls block
each other for good.

[![The msgscope demo video](docs/youtube-thumbnail.png)](https://youtu.be/-DifqMJRTeA)

Watch the [demo video](https://youtu.be/-DifqMJRTeA). It is under 3 minutes long.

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

In the table, `demo_client` has been waiting on `demo_server` for one second.

```
# ./msgscope --chains --name demo_relay
TIME          CALL                                      TYPE              TOTAL       OWN  RESULT
01:46:53.278  demo_client/1 > demo_relay/1              0x200            63.2ms    11.2ms  ok          18%
                demo_relay/1 > demo_server/1            0x200            52.1ms    52.1ms  ok          82% <
```

`--chains` shows the calls a server made while it worked on a call. The
client waited 63.2 ms on `demo_relay`. The relay used 11.2 ms of that itself.
For the other 52.1 ms it waited on `demo_server`: 82%, marked `<`. No program
was changed for this, and nothing is added to the messages.

```
DEADLOCK  3 calls can never end by themselves (blocked for 1.3s)
          demo_client/1 > demo_relay/1  received
          demo_relay/1 > demo_server/1  received
          demo_server/1 > demo_relay    not received: every thread of demo_relay is stuck
          Only a timeout, a signal or the end of a program can end this.
```

And when calls block each other for good, msgscope names them.

All of it is real output from a QNX 8.0 target.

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

This gives `build/x86_64/msgscope` and `build/aarch64le/msgscope`, and three demo
programs next to each: `demo_server`, `demo_relay` and `demo_client`. msgscope links QNX's C
library and its socket library, `libsocket`, and nothing else.

## Run it on the target

Copy the programs over. `mkqnximage --getip`, run in the folder of your QEMU
image, prints the target's address:

```sh
scp build/x86_64/msgscope build/x86_64/demo_server build/x86_64/demo_relay build/x86_64/demo_client root@<target>:/tmp/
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
| `--chains` | One tree per call: the calls made inside it, and where the time went. See [Call chains](#call-chains). Not together with `--table`, `--json` or `--quiet`. |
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

A deadlock is reported in every view, with no flag. See
[Deadlocks](#deadlocks).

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

## Call chains

A server often has to ask another server before it can answer. Then the time
its client waits is spent somewhere down that chain. `--chains` shows where.

The demo has a third program for this, `demo_relay`. It takes the client's
message, works for a while, calls `demo_server`, and answers when that call
is back. On the target:

```sh
cd /tmp
./demo_server --work-ms 50 &
./demo_relay --work-ms 10 &
./msgscope --chains --name demo_relay
```

From a second login:

```sh
/tmp/demo_client --to relay --count 3
```

```
TIME          CALL                                      TYPE              TOTAL       OWN  RESULT
01:46:53.278  demo_client/1 > demo_relay/1              0x200            63.2ms    11.2ms  ok          18%
                demo_relay/1 > demo_server/1            0x200            52.1ms    52.1ms  ok          82% <
01:46:53.843  demo_client/1 > demo_relay/1              0x200            62.6ms    11.2ms  ok          18%
                demo_relay/1 > demo_server/1            0x200            51.5ms    51.5ms  ok          82% <
01:46:54.413  demo_client/1 > demo_relay/1              0x200            63.6ms    11.0ms  ok          17%
                demo_relay/1 > demo_server/1            0x200            52.6ms    52.6ms  ok          83% <
```

The client printed 63.2, 62.6 and 63.6 ms for the same three calls.

| Column | Meaning |
| --- | --- |
| `CALL` | Client and server. A call made inside another one stands under it, two places further in. |
| `TOTAL` | From the send until the end, as in the lines view. |
| `OWN` | `TOTAL` less the `TOTAL` of the calls directly under it: the time the server's thread did not spend waiting on calls it made itself. It may have worked, slept, or waited for something else. |
| After `RESULT` | `OWN` as a share of the top call's `TOTAL`. `<` marks the largest: that is where the time went. |

A tree is printed when its top call ends. A call with nothing under it is one
line with no share, so the chains view shows every call the lines view shows.

### How a call is linked

A server thread holds a message from the moment it receives it until it
replies. When that thread sends a message of its own in between, msgscope
links the new call to the one the thread holds. The link comes from trace
events msgscope reads anyway: who sent, which thread received, which thread
replied.

The link is sure when the thread holds exactly one message, and its server
has only ever been seen to work one message per thread: receive, call out,
reply, all from the same thread.

### `?`: a link msgscope is not sure of

```
13:46:56.669  sh/1 > procnto-smp-instr/16               -                 128us     112us  reply       88% <
              ? procnto-smp-instr/16 > devb-eide/15     -                   6us       6us  reply        5%
              ? procnto-smp-instr/16 > devb-eide/15     -                   4us       4us  reply        3%
```

A `?` in front of a call says: this call may not belong to the one above it.
msgscope marks a link when:

- the thread holds two or more messages. The new call is put under the one
  it received last.
- the server has been seen to pass a message from one thread to another.
  The trace does not show that directly. msgscope sees it when a reply comes
  from another thread than the one that received, when one thread holds two
  messages, or when a thread answers a call msgscope never saw start.

A server seen doing that stays marked until it ends, and all its links get
the `?`. In the recorded traces of an idle QNX system that is the process
manager, `procnto-smp-instr`, and in one trace `pipe`.

### A call printed alone

A call inside another is kept until its top call ends. Three things can end
the wait early. The call is then printed by itself, with a word after
`RESULT`:

| Word | Why |
| --- | --- |
| `late` | Its top call had already ended, for example by a timeout, while this call still ran. |
| `orphan` | The kernel dropped events and msgscope forgot the top call. |
| `early` | The top call was still open after 5 seconds, or 4,096 calls were waiting. |

No call is printed twice. A chain deeper than 16 calls starts again as a top
call.

### With the other flags

- **`--pid`, `--name`, `--min-us`**: a tree is printed whole when one of its
  calls passes the filters.
- **`--json`**: every call line has five more keys. `id` is the call's
  number, counted from 1 since msgscope started. `parent` is the call it was
  made inside, or `null`. `root` is its top call. `guess` is the `?`.
  `handed` is true when another thread answered the call than the one that
  received it; the calls under such a call are guesses.
- **`--read`**: the chains view works on a recorded trace too, also one
  recorded with `-F1`. Links need the receive and reply events only.

## Deadlocks

Calls block each other for good when each waits on a server whose threads
all wait too. Nothing in the system says so: every program just hangs.
msgscope finds such a group and names its calls.

The demo makes one on demand. With `--call-back`, `demo_server` sends a
message to `demo_relay` before each reply. The relay has one thread, and that
thread is waiting for the server.

```sh
slay demo_server demo_relay
./demo_server --call-back &
./demo_relay &
./msgscope --chains --name demo_ --min-us 1000
```

From a second login, one call. It hangs:

```sh
/tmp/demo_client --to relay --count 1
```

About two seconds later the first terminal shows:

```
DEADLOCK  3 calls can never end by themselves (blocked for 1.3s)
          demo_client/1 > demo_relay/1  received
          demo_relay/1 > demo_server/1  received
          demo_server/1 > demo_relay    not received: every thread of demo_relay is stuck
          Only a timeout, a signal or the end of a program can end this.
```

The first two calls were received, and each waits for a reply. The third was
never received, and never will be. End it from a third login:

```sh
slay demo_server
```

```
01:47:03.985  demo_client/1 > demo_relay/1              0x200          4011.3ms      43us  ESRCH        0%
                demo_relay/1 > demo_server/1            0x200          4011.2ms      30us  ESRCH        0%
                  demo_server/1 > demo_relay            0x200          4011.2ms  4011.2ms  EL3HLT     100% <
DEADLOCK over after 4.3s
```

The client prints "no reply after 4011.3 ms". The three calls end with
errors, as one tree three deep. `EL3HLT` is what
the kernel logs for the send of a thread that a signal ended. No program ever
saw that value: the thread was gone.

### When the alarm fires

Only when msgscope is sure:

- A blocked call counts as stuck only when **every** thread of the server it
  waits on is stuck too. One free thread could still take the message, so
  one free thread means no alarm.
- The group must stay the same for **one second**. A deadlock that a timeout
  ends after 300 ms gives no alarm.
- A server that is only slow gives no alarm: its thread is not blocked in a
  call.
- A server whose threads msgscope has never seen is never counted as stuck.

msgscope looks four times a second. With the second it waits and the second
it runs behind, the alarm comes about two seconds after the deadlock forms.

### In every view

- **Lines and `--chains`**: the block above, and `DEADLOCK over after N s`
  when it ends. `--pid`, `--name` and `--min-us` do not hide it.
- **`--table`**: a line under the header names the calls as one path and
  says for how long.
- **`--json`**: two objects that are not calls. Both have the key `event`,
  which a call never has. A script that reads every line as a call must skip
  them.

  ```
  {"event":"deadlock","t":"01:41:21.969","blocked_us":1293532,"n":3,"calls":[{"id":403,"client":{...},"server":{...},"received":true,"open_us":1293538}, ...]}
  {"event":"deadlock_over","t":"01:41:24.843","lasted_us":4167029}
  ```

- **`--quiet`**: nothing on the terminal. With `--push` the fleet server
  still learns of it.
- The last line msgscope prints counts them: `..., 1 deadlock`.

## The demo programs

```
demo_server [--busy-ms N] [--work-ms N] [--no-reply] [--call-back]
demo_relay  [--work-ms N]
demo_client [--to server|relay] [--every-ms N] [--count N] [--timeout-ms N]
```

`demo_relay` stands between the two: `demo_client --to relay` calls the
relay, and the relay calls `demo_server` before it answers. The relay and the
server can be started in either order.

| To see | Run |
| --- | --- |
| Service time | `demo_server --work-ms 50` |
| Wait time | `demo_server --busy-ms 300` and two clients at once |
| A call that times out before the server takes it: `ETIMEDOUT`, with `-` under WAIT and SERVICE | `demo_server --busy-ms 300` and `demo_client --count 3 --every-ms 100 --timeout-ms 100`. The second call is the one. |
| A timeout the server has to answer: `ETIMEDOUT`, with a SERVICE time | `demo_server --no-reply` and `demo_client --timeout-ms 100` |
| A call blocked for seconds | `demo_server --work-ms 3000` and `msgscope --table` |
| A chain: which server used the time | `demo_server --work-ms 50`, `demo_relay --work-ms 10`, `demo_client --to relay`, and `msgscope --chains` |
| A deadlock | `demo_server --call-back`, `demo_relay`, and `demo_client --to relay --count 1`. End it with `slay demo_server`. |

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

Two more traces hold the chain and the deadlock of the demo. These two lines
print them with no target:

```sh
build/host/msgscope --read tests/fixtures/t15a.kev --chains --name demo_relay
build/host/msgscope --read tests/fixtures/t15b.kev --chains --name demo_ --min-us 1000
```

## How it works

```
tracelogger -> pipe -> source -> decoder -> tracker -> filter -> view
                                             |
                                             +-> chains: one tree per top call
                                             +-> deadlock check, four times a second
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
- The tracker also gives every call a number, and looks up which message
  the sending thread holds at that moment. That call is the new call's
  parent. It keeps a list of the threads of every process, from the thread
  states in the trace.
- **chain** (`src/chain.c`) keeps finished calls until their top call ends
  and hands out whole trees.
- **deadlock** (`src/deadlock.c`) asks the tracker which open calls are
  stuck, by the trace's own clock, and remembers each group for a second
  before it raises the alarm. A replayed file gives its alarm at the same
  place every time.
- **view** prints lines, the table, trees or JSON, once per batch of events.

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
calls in full, and a live tail of every call as it ends. A slow call comes
with the calls made inside it, and a device with a deadlock is marked red.
An AI assistant can read the same data and answer questions about it.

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
- The calls that have been blocked for 10 ms or more at that moment, at most
  100. Each says which call it waits inside, and whether it is part of a
  deadlock. Those of a deadlock come first.
- In full, only the calls that took 10 ms or more or got no reply, each with
  the calls made inside it: the whole tree, or its 64 slowest calls. At most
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
| A red `deadlock` mark | The device reported a deadlock in its last batch. It is first in the list. Its page has a red box that names the calls, in the order who waits on whom. |
| `↳` under a slow call | A call the server made while it held that message: the chain, as `--chains` prints it. `?` marks a link msgscope is not sure of. |
| Share | The time a call's server spent itself, not waiting on calls it made, as a share of the top call's time. The largest of a tree is bold: that is where the time went. |
| "2 devices use this name" | Two msgscope runs send under one name at the same time. Give each device its own `--device`. |

The live tail stays flat: it shows a call the moment it ends, before its top
call is over. A device with an older msgscope sends no chains, and its calls
show as single calls.

### Ask an AI assistant

The server has one more address, `http://<server>:8080/mcp`. It speaks MCP,
the Model Context Protocol. An AI assistant that is given the address can
answer questions like "which device is in trouble?" or "where did this slow
call spend its time?" from the live data.

It has six tools, and all six only read:

| Tool | What it answers |
| --- | --- |
| `list_devices` | Every device, the worst first. |
| `device_overview` | One device and its slowest kinds of call. |
| `slow_calls` | The newest slow calls of a device, each with the slowest part of its chain. |
| `call_chain` | One call and every call made inside it. |
| `blocked_now` | Blocked calls and deadlocks. |
| `fleet_pairs` | All devices added up. |

The address is on by default. `--no-mcp` turns it off. It has no login, like
the page.

[docs/ask-the-trace.md](docs/ask-the-trace.md) shows how to connect an
assistant, and how to call every tool with `curl` and three recorded traces,
with no assistant and no QNX target.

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
| `--no-mcp` | Turn off `/mcp`, the address for AI assistants. |

An old `msgscope.db` gets its new columns by itself at the first start of
the new server.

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
reach port 8080 can read the page, can ask `/mcp`, and can push made-up data.
`/mcp` only reads, and it refuses requests that a web page on another site
makes from a browser. Run the server on a network you trust. `--listen 127.0.0.1:8080` keeps the server to its own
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

- **A link in a chain can be wrong before msgscope knows a server.** A
  server may pass a message from one thread to another. The trace does not
  show that. Until msgscope has seen such a server answer from another
  thread, a call can be shown inside another, with no `?`, and not belong
  there. After that, every link through that server has the `?`.
- **A thread that passes a message on and takes it back is not seen.** Its
  links have no `?` and can be wrong. `OWN` is the time a thread did not
  spend in calls of its own; it is not proof of work.
- **A thread that takes over a passed message is not linked.** A call it
  makes for that message shows as a top call: a missing link, not a wrong
  one.
- **A deadlock that began before msgscope started is not seen.** msgscope
  has no start for those calls.
- **The alarm does not know about timeouts.** It says "can never end by
  themselves", and a timeout a client set may still end it later. Then
  `DEADLOCK over` follows.
- **Only message passing counts.** A deadlock through a mutex or a
  semaphore is not looked for. Nor is priority inversion.
- **Under extreme load the lines view falls behind.** With two clients
  calling with no pause, about 215,000 calls a second on the QEMU target,
  `msgscope --quiet` followed the calls: in four runs of 15 seconds, three
  lost no event and one had 2 gaps. The lines view cannot print that many
  lines, and msgscope then did not stop within 10 seconds of Ctrl+C.

- **The fleet viewer trusts its network.** No HTTPS, no login, no device
  tokens yet. See [It trusts its network](#it-trusts-its-network).
- **The fleet viewer was tried with 500 played devices, not 500 real ones.**
  A played device replays a recorded trace, so it sends the same calls each
  time. Live, it was tried with one QEMU target.
- **More than five open tabs of the page stall.** Each open page holds one
  live connection, and over plain HTTP a browser allows six to one server.
- **A device is known by its name.** Two devices that send under one name
  show as one row, with a warning.
- **The server keeps a chain only when it was slow.** A tree is sent when
  one of its calls took 10 ms or more or got no reply. During a live tail
  only a tree's slow calls are kept, so a stored tree may lack its fast
  calls.
- **`/mcp` was tried with one AI assistant.** It listed and called all six
  tools, in the newer form of the protocol. The older form, which starts
  with a handshake, is covered by tests and by `curl` only. An assistant
  that can only start local programs cannot use an address at all.

If a `tracelogger` is ever left running, stop it with `slay tracelogger`.

## Tests

```sh
make host-test
```

309 tests, and none of them needs QNX: they build with the host's `gcc` and
run in a minute or two, with the address and undefined-behaviour checkers on.

| Suite | Tests | What it covers |
| --- | --- | --- |
| `test_tracker` | 96 | Matching calls, linking a call to the one it was made inside, and finding the calls that are stuck. The event sequences are copied from traces of a real target. |
| `test_decoder` | 32 | Reading the trace format, and the decoder and tracker together on recorded traces. |
| `test_chain` | 10 | Trees of calls: kept until the top call ends, and what happens when it never does. |
| `test_deadlock` | 10 | The alarm: after one second, once, and over. |
| `test_views` | 35 | The four views, the table's rows, the filters, the deadlock block. |
| `test_source` | 11 | Starting and stopping `tracelogger`, with a stand-in script. |
| `test_args` | 10 | The flags. |
| `test_names` | 4 | The names of message types and errors. |
| `test_batch` | 29 | The summaries and batches a device sends to a fleet server, with trees and deadlock marks. |
| `test_push` | 15 | The sender: a slow server, a lost answer, a full queue, a server that comes back, a replay that must not hang, a tail that starts and ends. |
| `test_cli` | 57 | The real program, replaying the recorded traces, also into a stand-in fleet server. And `tools/fleet_sim.sh`. |

One test in `test_cli`, `fleet_sim_server_goes_away`, depends on timing and
can fail on a busy machine. Run it again.

The fleet viewer has its own:

```sh
make server-test      # 118 Go tests: the wire format, storing, trees, the API, the live stream, the tail, /mcp
cd web && npm test    # 23 tests of the page's own logic
```

The Go tests read batches that the real msgscope made from the recorded
traces, so both sides are tested on the same bytes.

The recorded traces are in [tests/fixtures](tests/fixtures/README.md). Every
finished call msgscope finds in them was compared with the output of QNX's
`traceprinter` for the same trace, using separate code. In the five traces
without the send events, 3,823 of 3,824 calls are the same to the microsecond,
and the last one was confirmed by its events in the trace. In the six traces
with them, all 5,267 calls are the same; of the 4,350 that have a type and a
result on both sides, every result is the same, and so is every type but 7,
which the events of the thread itself confirm.

Two of those six hold the chain and the deadlock of the demo. msgscope shows
the times the demo client printed itself: 63.2, 66.1, 64.0, 65.5 and 66.1 ms
for the five calls through the relay, and 5009.1 ms for the call in the
deadlock.

The design was also checked as a state machine with TLA+, in four models:
one for capture and the terminal viewer, one for call types and results, one
for the fleet viewer, and one for call chains and the deadlock alarm.
The first model found three bugs before any code was written, and confirmed a
fourth that a test on the target had turned up. The second found none; a
recorded trace found one instead. The third, for the fleet viewer, found
three more before its code: two devices under one name had a batch counted
twice, a full queue made a batch vanish without a count, and a lost answer
left the page waiting for a tail that never started. The fourth found two
before its code: a call was shown inside another though the server had passed
that message to another thread, and the alarm fired while a free thread of a
server could still take the message. The models, their rules and how to run
them are in [docs/models](docs/models/README.md).

## What is in the repo

| Folder | Content |
| --- | --- |
| `src/` | msgscope: about 5,900 lines of C, and a table of names made from the QNX headers. |
| `tools/` | `gen_names.py`, which makes that table, and `fleet_sim.sh`, which plays many devices. |
| `demo/` | The three demo programs. |
| `server/` | The fleet server: about 3,000 lines of Go. Its one outside module is a SQLite written in plain Go. `/mcp` is written by hand, with no module for it. |
| `web/` | The fleet page: about 1,500 lines of SvelteKit. Built to plain files that the server packs in. |
| `tests/` | The tests, the recorded traces, and stand-ins for `tracelogger` and the fleet server. |
| `docs/` | The setup guides, the tutorial, the wire format, the guide for `/mcp`, the measurements, and the TLA+ models. |
| `tutorial/` | The four small programs of the tutorial: a live tracer built in four steps. |
| `spike/` | The helper programs and scripts used to measure and to check on the target. |

## Licence

Apache License 2.0. See [LICENSE](LICENSE).

Built for the QNX Global Hackathon 2026, in the Developer Tooling & Host Tools
category.
