# Day-one tests

Four tests on the QEMU target (QNX 8.0.0, x86_64, 2 CPUs), run on 2026-12-03.
They check what the design took from the QNX docs before any tracker code is
written. The helper programs and scripts are in `spike/`.

| Test | Question | Result |
| --- | --- | --- |
| T1 | Does `tracelogger` stream live, about once a second? | **Yes.** Through a FIFO in `/tmp`, and through a plain pipe. |
| T2 | Can QNX's `traceparser` library read that stream live? | **No.** It needs a file it can seek in. msgscope gets its own decoder. |
| T3 | What do the events of one call hold, and in what order? | **Confirmed, with one correction.** A "ready" event does not always end a call. |
| T4 | Does the kernel say when it drops events? | **Yes**, in two ways. Both must be watched. |

What changes in the design because of these: see "What this changes" at the end.

## How to run them

In the `qnx` WSL distro, with the target running:

```sh
source ~/qnx800/qnxsdp-env.sh
qcc -Vgcc_ntox86_64 -o build/spike/fifo_meter spike/fifo_meter.c
qcc -Vgcc_ntox86_64 -o build/spike/tp_live spike/tp_live.c -Wl,-Bstatic -ltraceparser -Wl,-Bdynamic
scp -i ~/.ssh/qnx_vm_ed25519 build/spike/* build/x86_64/demo_* spike/*.sh root@$(cd ~/qnx-vm && mkqnximage --getip):/tmp/
ssh -i ~/.ssh/qnx_vm_ed25519 root@<ip> 'sh /tmp/t1.sh'
```

The recorded `.kev` files were copied back and decoded with the SDP's own
`traceprinter` on the build machine. `traceprinter` is not on the target.

## T1: tracelogger streams live

Script: `spike/t1.sh`. `fifo_meter` reads the stream and counts the bytes that
arrive in each second.

`mkfifo /tmp/t1.fifo` works. `mkfifo /dev/shmem/t1.fifo` fails with
"Function not implemented".

With the flags msgscope will use, on a quiet system:

```
tracelogger -c -w -D 1 -F1 -F2 -F7 -f /tmp/t1.fifo
open returned after 1006 ms
second 1: 35253 bytes in 27 reads
second 2: 14592 bytes in 1 reads
second 3: 33744 bytes in 2 reads
second 4: 34352 bytes in 2 reads
second 5: 38288 bytes in 2 reads
second 6: 34032 bytes in 2 reads
```

- Data arrives every second. A quiet system makes about 30 KB a second, which
  is about 1,700 events.
- Without `-D 1`, data only comes when a 32 KB block is full. One second in
  six had nothing. So `-D 1` stays.
- The reader's `open` waited a full second, until `tracelogger` opened the
  FIFO. A FIFO reader blocks until a writer shows up. This is the hang the
  model check found.

**A pipe works too, and is simpler** (`spike/t4.sh`, part T1d):

```
tracelogger -c -w -D 1 -F1 -F2 -F7 -f - | ./fifo_meter - 5
second 1: 35215 bytes in 33 reads
second 2: 14528 bytes in 1 reads
...
--- first bytes of the piped stream: TRACE_HEADER_BEGIN::
--- tracelogger stderr: 0 bytes
tracelogger exited after its reader exited
```

- The piped stream is clean: it starts with the header and nothing else is
  mixed in.
- When the reader exits, `tracelogger` exits by itself. So a hard kill of
  msgscope leaves no `tracelogger` behind.
- There is no file to make or remove, and no `open` that can block.

## T2: the traceparser library cannot read a live stream

Scripts: `spike/t2.sh`, `spike/t2b.sh`, `spike/t2c.sh`. Helper: `spike/tp_live.c`.

**`traceparser()` on a FIFO fails at once**, in every sort mode:

```
calling traceparser("/tmp/t2.fifo"), sort default
traceparser returned -1 after 1.01 s, errno 29 (Invalid seek), 0 events in all
```

`traceprinter`, copied to the target, says the same in its own words:

```
TRACEPARSER: function call traceparser() failed, internal error code(16)
```

Code 16 is `_TRACEPARSER_NOT_SEEKABLE` in `sys/traceparser.h`.

**`traceparser_one_event()` does not help.** The header declares it, but the
docs do not describe it. Reading the stream ourselves and handing it one
event at a time:

- On a fresh parser state it crashes with "Floating point exception".
- After the library has parsed the header from a small regular file, it
  reports `ORPHAN CE` for the second half of every two-part event, and then
  crashes with "Memory fault".

**On a regular file the library works** and shows what a callback gets:

```
_NTO_TRACE_THRUNNING       cpu=0 clk=9506114658036 len=4 | 2490391 1 10 2
_NTO_TRACE_PROCCREATE_NAME cpu=0 clk=9506114680824 len=10 | 0 1 "/proc/boot/procnto-smp-instr"
_NTO_TRACE_PROCTHREAD_NAME cpu=0 clk=9506114682120 len=6 | 1 1 "idle_cpu_0"
```

Result: QNX's library cannot be used here. msgscope gets its own decoder.

### The stream layout, for our own decoder

Measured on a recorded file (`t3a.kev`, 240,432 bytes):

| Part | Size | Content |
| --- | --- | --- |
| Text header | 528 bytes here; it varies | `TRACE_HEADER_BEGIN::`, then `TRACE_<KEY>::<value>` pairs with nothing between them, ending in `TRACE_HEADER_END::` |
| System page | `TRACE_SYSPAGE_LEN::` bytes (2,384) | Binary. Skipped. |
| Events | 16 bytes each | Four 32-bit words, little-endian: header, time, data, data |

The header word of an event:

| Bits | Meaning |
| --- | --- |
| 30-31 | 0 = whole event, 1 = first part, 2 = middle part, 3 = last part |
| 24-29 | CPU number |
| 10-14 | Class: 1 control, 2 kernel call, 3 interrupt, 4 process and thread, 5 system, 6 user, 7 communication |
| 0-9 | Event number inside the class |

- The second word is the low 32 bits of the time, in CPU cycles.
  `TRACE_CYCLES_PER_SEC::` gives the rate: 3,553,914,434 here. So the low
  32 bits wrap every 1.2 seconds.
- A control `TIME` event (class 1, event 1) carries the high 32 bits. One
  opens every buffer.
- An event with more than two data words comes in parts. A thread event in
  wide mode has four: pid and tid in the first part, priority and policy in
  the last.

## T3: what the events of one call hold

Script: `spike/t3.sh`. Six short traces of the demo programs.

### A normal call

`demo_server --busy-ms 20 --work-ms 50`, one call from `demo_client`.
Client pid 2502680, server pid 2441238:

```
5590ac8 CPU:01 THREAD THRUNNING     pid:2502680 tid:1          client runs
5594308 CPU:01 COMM   SND_MESSAGE   rcvid:0x00000001 pid:2441238
5595d0c CPU:01 THREAD THREPLY       pid:2502680 tid:1          client is reply-blocked
5596000 CPU:01 THREAD THRUNNING     pid:2441238 tid:1          server runs
55972fc CPU:01 COMM   REC_MESSAGE   rcvid:0x00000001 pid:2441238
559d8f0 CPU:01 THREAD THNANOSLEEP   pid:2441238 tid:1          server works for 50 ms
...
036f892 CPU:01 THREAD THRUNNING     pid:2441238 tid:1
0381796 CPU:01 COMM   REPLY_MESSAGE tid:1 pid:2502680
0381dc6 CPU:01 THREAD THREADY       pid:2502680 tid:1          client is ready
```

From `SND_MESSAGE` to `REPLY_MESSAGE` is 182,375,566 cycles, which is
51.3 ms. The client itself printed "reply 1 after 51.3 ms".

| Question | Answer |
| --- | --- |
| Who sent a `SND_MESSAGE`? | The thread running on that CPU. The event does not name it. |
| What is `pid` in `SND_MESSAGE`? | The **server's** pid. |
| What is `pid` in `REC_MESSAGE`? | Also the **server's** pid. The first design guessed the client's. |
| How is a receive matched to its send? | By server pid and `rcvid` together. `rcvid` alone is a small number (1, 7, 9) and is not unique. |
| Which server thread received? | The thread running on the CPU of the `REC_MESSAGE`. |
| What do `REPLY_MESSAGE` and `MSG_ERROR` hold? | `tid` and `pid` of the **client** thread. |
| Is the reply logged before the client's ready event? | **Yes**, every time. |
| What if the server was not waiting? | The client goes to `THSEND` first, not `THREPLY`. |

### A call that ends with no reply

`demo_server --busy-ms 300`, client timeout 100 ms. The timeout fires while
the client is send-blocked:

```
79e6c6a8 COMM   SND_MESSAGE  rcvid:0x00000001 pid:2744342
79e6e844 THREAD THSEND       pid:2805784 tid:1
8f8350cc THREAD THREADY      pid:2805784 tid:1       100 ms later. No reply, no error.
8f860074 THREAD THRUNNING    pid:2805784 tid:1
```

The same happens when the server is killed while the client waits: the client
gets a ready event and no communication event. Its `MsgSend` fails with
"No such process".

### A timeout that does not end the call (the correction)

`demo_server --no-reply`, client timeout 100 ms. The timeout fires while the
client is reply-blocked:

```
eede53c8 COMM   SND_MESSAGE   rcvid:0x00000001 pid:2895894
eede616c THREAD THREPLY       pid:2957336 tid:1
eede6808 COMM   REC_MESSAGE   rcvid:0x00000001 pid:2895894
04546e22 THREAD THREADY       pid:2957336 tid:1      the timeout: the client is ready...
0458115a THREAD THRUNNING     pid:2957336 tid:1
04582ebe COMM   SND_PULSE_UN  scoid:0x00010001 pid:2895894   ...it pulses the server...
045870b2 THREAD THREPLY       pid:2957336 tid:1      ...and is reply-blocked AGAIN
04589c26 COMM   REC_PULSE     scoid:0x00010001 pid:2895894
0459a192 COMM   MSG_ERROR     tid:1 pid:2957336      the server ends the call
0459a55e THREAD THREADY       pid:2957336 tid:1
```

A `name_attach()` channel has the unblock flag. On such a channel a timeout
or a signal does not free a reply-blocked client. The client wakes, the
kernel pulses the server, and the client blocks again until the server
answers. With `--work-ms 3000` and `kill -9` on the client, the client stayed
blocked for two more seconds, until the server replied.

So "the client is ready and no reply was seen" is **not** enough to call a
call over. What the client thread does next decides:

| After the ready event, the client thread... | Meaning |
| --- | --- |
| is `THREPLY` or `THSEND` again, with no new `SND_MESSAGE` | The same call is still open. |
| sends a new `SND_MESSAGE` | The old call ended with no reply, at the ready event. |
| enters any other state, or dies | The same: it ended with no reply. |

A new send always logs its `SND_MESSAGE` before the thread's state event, so
the two cases cannot be mixed up.

### MSG_ERROR is not always an error

Five seconds of an idle system had 48 `MSG_ERROR` events. Resource managers
end many normal calls with `MsgError()`, which carries only a status code.
The event holds no code. So msgscope shows this result as `status`, not as
`error`.

### Names and volume

- A process name comes as `PROCCREATE_NAME` with ppid, pid and the path as it
  was started, like `./demo_server`. `tracelogger` sends one for every
  running process when it starts.
- Thread names come as `PROCTHREAD_NAME` with pid, tid and the name.
- Five seconds of an idle system with the planned flags: about 8,400 events.
  The top ones: `THRUNNING` 2,346, `THREADY` 1,730, `THRECEIVE` 776,
  `THREPLY` 603, `SND_MESSAGE` 602, `REC_MESSAGE` 602, `REPLY_MESSAGE` 554.

## T4: the kernel says when it drops events

Script: `spike/t4.sh`. Every event class on, one kernel buffer per CPU, a
reader that sleeps 400 ms after each read, and two clients calling as fast as
they can.

The decoded trace has 28 `DROPPED` events, each on the CPU that lost events:

```
t:0x9c3bfbfa0b9 CPU:01 CONTROL :TIME     msb:0x000009c3 lsb(offset):0xbfbfa0b9
t:0x9c3bfbfa0b9 CPU:01 CONTROL :BUFFER   sequence = 2, num_events = 1011
t:0x9c3bfbfa0b9 CPU:01 CONTROL :DROPPED  dropped_events = 2484
```

**That is not the whole story.** The buffer numbers also jump, with no
`DROPPED` event that covers the jump:

```
CPU:00 BUFFER sequence = 5
CPU:00 BUFFER sequence = 2227      2,221 buffers are missing: about 2 million events
```

So the decoder reports a gap in two cases: a `DROPPED` event, and a `BUFFER`
event whose sequence number is not the last one on that CPU plus one.

## Found later, while writing the decoder

Three more facts came out when the decoder and tracker first ran on the
recorded traces. Each was checked against `traceprinter`'s output.

**The stream is not in time order.** It holds whole buffers, and each buffer
belongs to one CPU: CPU 0's buffers 1 and 2, then CPU 1's buffers 1 and 2,
and so on. Inside a CPU the events are in order. `traceprinter` sorts them.
Merging the CPUs by time, with the CPU number breaking a tie, gives exactly
`traceprinter`'s order: 0 of 8,456 events differ in `t3a.kev`, and 0 of 5,959
in a trace taken live through a pipe. With `-D 1` every CPU flushes about
once a second, so a live merge runs about one second behind.

**`THDESTROY` is not the end of a thread.** The thread keeps running after
it and still sends messages. `THDEAD` is the end. This shows on every exec
and every exit:

```
THRUNNING     pid:2490392 tid:1
THDESTROY     pid:2490392 tid:1
THREPLY       pid:2490392 tid:1     it sent a message after "destroy"
REPLY_MESSAGE tid:1 pid:2490392
```

**An exec logs a reply with no send.** When `sh` becomes `demo_client`, the
old thread is marked dead, the new program is loaded under the same pid and
tid, and the process manager then logs a `REPLY_MESSAGE` to that thread.
There is no `SND_MESSAGE` before it, so it is not a call:

```
THDESTROY       pid:2502680 tid:1
THDEAD          pid:2502680 tid:1
PROCCREATE_NAME pid:2502680 name:./demo_client
REPLY_MESSAGE   tid:1 pid:2502680
THREADY         pid:2502680 tid:1
```

A thread id is also reused: a USB driver thread dies and a new thread gets
the same id twice a second. A new thread is logged as ready before it is
logged as created.

With these three handled, the tracker follows every call in the five traces
that have no dropped events: 599 of 599 in `t3a.kev` (602 replies, minus 3
exec replies), and no call is counted as partial in any of them.

## What this changes

| Finding | Change in the design |
| --- | --- |
| A pipe works and `tracelogger` exits with its reader (T1) | msgscope reads a pipe from `tracelogger -f -`. No FIFO, nothing to clean up, and the start cannot hang. |
| `traceparser` cannot read a stream (T2) | msgscope has its own decoder, in plain C. It also runs on the laptop, so recorded traces become laptop tests. `libtraceparser` is no longer linked. |
| `REC_MESSAGE` holds the server's pid (T3) | A receive is matched by server pid and `rcvid`. |
| A ready event does not always end a call (T3) | The tracker marks the call as "leaving" and lets the next event of that thread decide. Without this, a late reply would be shown as "unblocked" with the wrong time. |
| `MSG_ERROR` is a normal way to answer (T3) | The result is called `status`, not `error`. |
| Buffer numbers jump without a `DROPPED` event (T4) | The decoder watches both. |
| The stream is not in time order (found later) | The decoder merges the CPUs by time before it hands events out. |
| `THDESTROY` is not the end; an exec logs a reply with no send (found later) | The decoder skips `THDESTROY`. The tracker keeps a dead thread's open call hidden in case its reply still comes, and does not count an exec reply as a call. |
