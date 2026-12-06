# Tutorial: build a live message tracer for QNX 8.0

QNX programs talk by passing messages. The kernel can log every send, receive
and reply. In this tutorial you read that log live, straight from the kernel,
and turn it into one line per call:

```
CLIENT               SERVER               TYPE       WAIT ms   SERVICE     TOTAL  RESULT
demo_client/1        demo_server          0x200        0.001    51.098    51.104  ok
demo_client/1        demo_server          0x200            -         -   101.026  Connection timed out
```

You write no kernel code and use no trace library. The finished program is
one C file of about 440 lines.

## What you will learn

- How to get the kernel trace as a live stream, with `tracelogger` on a pipe.
- The layout of that stream: the text header, the 16-byte records, the time.
- Which events one `MsgSend()` leaves behind, and what each one holds.
- How to match those events into calls and time them.
- How to add single kernel-call events to a running trace with `TraceEvent()`.

## What you need

| | |
| --- | --- |
| QNX SDP 8.0 | With `qcc`. The free QNX Everywhere licence is enough. |
| A QNX 8.0 target | With the instrumented kernel, `procnto-smp-instr`. An image made with `mkqnximage` has it. |
| Root on the target | Over `ssh`, in two terminals. |
| C | You should be able to read it. |

No target yet? [dev-setup.md](dev-setup.md) takes you from an empty Windows PC
to a QNX 8.0 target in QEMU.

Check the kernel on the target:

```
# ls /proc/boot | grep procnto
procnto-smp-instr
```

Everything below was run on a QEMU target with 2 CPUs (QNX 8.0.0, x86_64).
All output is real. Your numbers will differ.

## The four steps

Each step is one program you can build and run. Each adds one idea to the
step before it.

| Step | Program | New idea |
| --- | --- | --- |
| 1 | `tutorial/step1_stream.c` | Start `tracelogger`, read the header, count records |
| 2 | `tutorial/step2_events.c` | Decode records into events with a time |
| 3 | `tutorial/step3_calls.c` | Time order, who sent, one line per call |
| 4 | `tutorial/step4_types.c` | `TraceEvent()`: the message type and the real result |

## Get the code and build it

On the build machine:

```sh
git clone https://github.com/hashry-tech/msgscope
cd msgscope
source ~/qnx800/qnxsdp-env.sh
make tutorial        # the four step programs
make                 # demo_server and demo_client, used to make calls
```

`make tutorial` runs one `qcc` command per file. You can also run it by hand:

```sh
qcc -Vgcc_ntox86_64 -Wall -o step1_stream tutorial/step1_stream.c
```

Copy the programs to the target. `mkqnximage --getip`, run in the folder of
your image, prints its address:

```sh
scp build/x86_64/tutorial/* build/x86_64/demo_server build/x86_64/demo_client root@<target>:/tmp/
```

Then open two root logins on the target and go to `/tmp` in both. Terminal A
runs the tracer. Terminal B makes the calls.

## Before any C: look at the stream

`tracelogger` is the QNX tool that gets events out of the kernel. Told to
write to `-`, it writes them to its standard output. Record two seconds:

```
# tracelogger -w -D 1 -F1 -F2 -F7 -s 2 -f - > /tmp/raw.kev
# ls -l /tmp/raw.kev
... 80801 ... /tmp/raw.kev
```

| Flag | Meaning |
| --- | --- |
| `-w` | Wide events: each event carries all its data. |
| `-D 1` | Flush every second. Without it, data only comes when a kernel buffer is full. |
| `-F1 -F2 -F7` | Leave out kernel calls, interrupts and system events. This cuts the volume to about a third. |
| `-s 2` | Stop after 2 seconds. The programs below use `-c`: run until stopped. |
| `-f -` | Write to standard output. |

The file starts with a text header:

```
# head -c 600 /tmp/raw.kev | strings | head -1
TRACE_HEADER_BEGIN::TRACE_DATE::Sun Dec  6 20:13:00 2026TRACE_VER_MAJOR::2TRACE_VER_MINOR::01TRACE_LITTLE_ENDIAN::TRUETRACE_ENCODING::16 byte eventsTRACE_BOOT_DATE::Sun Dec  6 20:00:34 2026TRACE_CYCLES_PER_SEC::3600141354TRACE_CPU_NUM::2TRACE_SYSNAME::QNXTRACE_NODENAME::nonameTRACE_SYS_RELEASE::8.0.0TRACE_SYS_VERSION::2026/10/30-09:10:05EDTTRACE_MACHINE::x86pcTRACE_KERNEL_VERSION::2.8.0TRACE_SYSPAGE_LEN::2384TRACE_FILE_NAME::-TRACE_TRACELOGGER_ARGS::tracelogger -w -D 1 -F1 -F2 -F7 -s 2 -f -TRACE_HEADER_END::
```

It is `TRACE_<KEY>::<value>` pairs with nothing between them. Three keys
matter here:

| Key | Use |
| --- | --- |
| `TRACE_CYCLES_PER_SEC` | The clock rate. Event times are in CPU cycles. |
| `TRACE_CPU_NUM` | How many CPUs log events. |
| `TRACE_SYSPAGE_LEN` | The size of a binary block that follows the header. Skip it. |

After that block come the events, as records of 16 bytes: four 32-bit words,
little-endian. This header is 513 bytes long and the block is 2,384, so the
records start at byte 2,897:

```
# od -A d -t x4 -j 2897 -N 96 /tmp/raw.kev
0002897    01000401    9b2cf5bf    00000271    9b2cf5bf
0002913    01000402    9b2cf5bf    00000001    000003f2
0002929    41001001    9b2cf5bf    00231015    00000001
0002945    c1001001    9b2cf5bf    0000000a    00000002
0002961    410010c0    9b2d2db7    00000000    00000001
0002977    810010c0    9b2d2db7    6f72702f    6f622f63
```

Your header may have another length. This prints it, plus one:

```
# head -c 600 /tmp/raw.kev | strings | head -1 | wc -c
514
```

### One record

| Word | Holds |
| --- | --- |
| 1 | The header word. See the next table. |
| 2 | The time: the low 32 bits, in CPU cycles. |
| 3, 4 | Two words of data. |

The header word:

| Bits | Meaning | Macro in `<sys/trace.h>` |
| --- | --- | --- |
| 30-31 | 0 a whole event, 1 the first part of one, 2 a middle part, 3 the last part | `_TRACE_GET_STRUCT()` |
| 24-29 | The CPU that logged it | `_NTO_TRACE_GETCPU()` |
| 10-14 | The class | `_NTO_TRACE_GETEVENT_C()` |
| 0-9 | The event number inside the class | `_NTO_TRACE_GETEVENT()` |

Now the six records above can be read by hand:

| Record | Reading |
| --- | --- |
| `01000401 ... 00000271 9b2cf5bf` | CPU 1, class 1 (control), event 1: `TIME`. The data is the full time: high half `0x271`, low half `0x9b2cf5bf`. |
| `01000402 ... 00000001 000003f2` | Control event 2: `BUFFER`. Buffer number 1 of this CPU, with 1,010 events. |
| `41001001 ... 00231015 00000001` | The first part of an event. Class 4 (processes and threads), event 1: a thread is now running. Process 2297877, thread 1. |
| `c1001001 ... 0000000a 00000002` | The last part of the same event: priority 10, policy 2. |
| `410010c0 ... 00000000 00000001` | The first part of a process name event: parent 0, process 1. |
| `810010c0 ... 6f72702f 6f622f63` | A middle part. The bytes are text: `/pro` and `c/bo`, the start of `/proc/boot/procnto-smp-instr`. |

Check the time. `0x271` times 2^32, plus `0x9b2cf5bf`, is 2,686,957,974,975
cycles. Divided by 3,600,141,354 cycles a second, that is 746 seconds. The
target booted at 20:00:34. Add 746 seconds: 20:13:00, the `TRACE_DATE` in the
header.

Three things to take from this:

- **The time in a record is only its low half.** At this clock rate it wraps
  every 1.2 seconds. A `TIME` event opens every buffer and gives the high half.
- **An event with more than two data words comes in parts.** You put them
  together per CPU.
- **A name is just bytes in the data words.**

## Step 1: start tracelogger from C

A program that wants the trace live starts `tracelogger` as a child, with the
child's output on a pipe. From `tutorial/step1_stream.c`:

```c
static void start_tracelogger(void)
{
    int p[2];
    if (pipe(p) == -1) { perror("pipe"); exit(1); }
    logger = fork();
    if (logger == -1) { perror("fork"); exit(1); }
    if (logger == 0) {
        dup2(p[1], STDOUT_FILENO);          /* tracelogger's output is the pipe */
        close(p[0]);
        close(p[1]);
        execlp("tracelogger", "tracelogger", "-c", "-w", "-D", "1", "-F1", "-F2", "-F7", "-f", "-", (char *)NULL);
        perror("tracelogger");
        _exit(127);
    }
    close(p[1]);                            /* only tracelogger writes: when it stops, our read ends */
    fd = p[0];
}
```

A pipe has three good points over a file or a FIFO:

- There is nothing to create and nothing to clean up.
- If your program dies, `tracelogger` gets an error on its next write and
  stops by itself. Nothing is left running.
- When `tracelogger` stops, your `read()` returns 0. You need no other signal.

The rest of step 1 reads the header one byte at a time until it ends in
`TRACE_HEADER_END::`, skips `TRACE_SYSPAGE_LEN` bytes, and counts records by
class. Run it in terminal A:

```
# ./step1_stream
header: 511 bytes of text
  TRACE_CPU_NUM         2
  TRACE_CYCLES_PER_SEC  3600141354
  TRACE_SYSPAGE_LEN     2384
burst 1:  3136 records (50176 bytes): control 12, threads 2892, messages 232, other 0
burst 2:  2310 records (36960 bytes): control 14, threads 2062, messages 234, other 0
burst 3:  2170 records (34720 bytes): control 11, threads 1938, messages 221, other 0
```

What to notice:

- **One burst a second.** That is `-D 1`. The stream is live, about one second
  behind.
- **An idle system is not quiet.** This one logs about 2,300 records a second,
  which is 37 KB.
- **Most records are thread state changes.** You need a few of them: they say
  which thread runs on which CPU.

If you see `tracelogger: tracelog_acquire: Resource busy`, another
`tracelogger` is running. A system can have only one.

## Step 2: records into events

Step 2 turns records into whole events with a full time. Two pieces of state
are kept per CPU, because each CPU logs into its own buffers.

**Parts into events.** From `tutorial/step2_events.c`:

```c
static void record(const unsigned char *r)
{
    uint32_t      h = word(r), s = _TRACE_GET_STRUCT(h);
    int           c = (int)_NTO_TRACE_GETCPU(h);
    struct event *e = &cpu[c].part;

    if (s == _TRACE_STRUCT_S || s == _TRACE_STRUCT_CB) {         /* whole, or the first part */
        e->cls = _NTO_TRACE_GETEVENT_C(h);
        e->ev = _NTO_TRACE_GETEVENT(h);
        e->ts = word(r + 4);
        e->cpu = c;
        e->n = 0;
        cpu[c].joining = 1;
    } else if (!cpu[c].joining) {
        return;                                                  /* a part with no start */
    }
    if (e->n + 2 <= MAX_WORDS) {
        e->w[e->n++] = word(r + 8);
        e->w[e->n++] = word(r + 12);
    }
    if (s == _TRACE_STRUCT_S || s == _TRACE_STRUCT_CE) {         /* whole, or the last part */
        cpu[c].joining = 0;
        whole(c, e);
    }
}
```

**The full time.** The `TIME` event sets the high half. After that, the high
half goes up by one each time the low half wraps:

```c
    if (e->cls == _TRACE_CONTROL_C && e->ev == _TRACE_CONTROL_TIME) {
        cpu[c].msb = e->w[0];               /* opens every buffer: the high and the low half of the time */
        cpu[c].lsb = e->w[1];
        cpu[c].timed = 1;
        return;
    }
    if (!cpu[c].timed) return;
    if (e->ts < cpu[c].lsb && cpu[c].lsb - e->ts > 0x80000000u) cpu[c].msb++;    /* the low half wrapped */
    cpu[c].lsb = e->ts;
    e->t = (uint64_t)cpu[c].msb << 32 | e->ts;
```

### The events of a message

Message events are class 7, `_TRACE_COMM_C`. One call leaves three of them:

| Event | Logged when | Data word 1 | Data word 2 |
| --- | --- | --- | --- |
| `_NTO_TRACE_COMM_SMSG` (`SND_MESSAGE`) | The client sends | The receive id | The **server's** process id |
| `_NTO_TRACE_COMM_RMSG` (`REC_MESSAGE`) | The server receives | The receive id | The **server's** process id |
| `_NTO_TRACE_COMM_REPLY` (`REPLY_MESSAGE`) | The server calls `MsgReply()` | The client's thread id | The **client's** process id |
| `_NTO_TRACE_COMM_ERROR` (`MSG_ERROR`) | The server calls `MsgError()` | The client's thread id | The **client's** process id |

Process names come as class 4 events, `_TRACE_PR_TH_CREATE_P_NAME`: the
parent's id, the process id, then the path the program was started with.
`tracelogger` logs one for every running process when it starts, so the names
are there from the first second.

Run it. In terminal B, start the demo server. It works 50 ms on each message:

```
# ./demo_server --work-ms 50 &
```

In terminal A, start step 2. `demo` means: only events that name a program
with `demo` in its name.

```
# ./step2_events demo
```

In terminal B, make two calls:

```
# ./demo_client --count 2
call 1: reply 1 after 52.4 ms
call 2: reply 2 after 53.4 ms
```

Terminal A, cut to the first call. The first column is seconds since boot:

```
  ...
  513.065626  cpu 0  REPLY_MESSAGE  to demo_client, thread 1
  513.065630  cpu 0  SND_MESSAGE    to demo_server, rcvid 0x1
  513.065632  cpu 0  REC_MESSAGE    by demo_server, rcvid 0x1
  513.118072  cpu 0  REPLY_MESSAGE  to demo_client, thread 1
  513.118106  cpu 0  MSG_ERROR      to demo_client, thread 1
  513.118197  cpu 0  REPLY_MESSAGE  to demo_client, thread 1
  513.064353  cpu 1  MSG_ERROR      to demo_client, thread 1
  513.064382  cpu 1  REPLY_MESSAGE  to demo_client, thread 1
  ...
```

Stop it with Ctrl+C. What to notice:

- **The call is there.** From the send at 513.065630 to the reply at
  513.118072 is 52.4 ms. The client printed the same number.
- **A send does not say who sent.** `SND_MESSAGE` names the server only. The
  sender is the thread that was running on that CPU. Step 3 keeps track of it.
- **A reply does not say who replied.** It names the client thread. The other
  replies in the list are from the process manager: the client asked it for
  memory and files while it started.
- **The stream is not in time order.** After CPU 0's lines come CPU 1's, and
  their times are earlier. The stream holds whole buffers, CPU by CPU.
- **`MSG_ERROR` is not always an error.** Many servers end normal calls with
  `MsgError()`, which sends only a status code.

## Step 3: events into calls

Step 3 needs three new things.

**1. Time order.** Events go into a list. An event is handed on once every
CPU has logged something later, because then nothing earlier can still come.
From `tutorial/step3_calls.c`:

```c
static void flush(void)
{
    uint64_t safe = UINT64_MAX;
    for (int c = 0; c < cpus; c++) {
        if (newest - cpu[c].last > 3 * cycles_per_sec) continue;
        if (cpu[c].last < safe) safe = cpu[c].last;
    }
    qsort(pend, npend, sizeof(*pend), by_time);
    size_t i = 0;
    while (i < npend && pend[i].t <= safe) handle(&pend[i++]);
    memmove(pend, pend + i, (npend - i) * sizeof(*pend));
    npend -= i;
}
```

The `continue` line is for a CPU that logs nothing for 3 seconds. Without it,
one silent CPU would hold back every event of the others.

`flush()` runs when the pipe has nothing more waiting, which is once or twice
per burst:

```c
    while ((r = take(16)) != NULL) {
        record(r);
        if (have - pos < 16) {                                   /* nothing more is waiting: hand on what is safe */
            flush();
            fflush(stdout);
        }
```

**2. Who is running.** A class 4 event with the number `STATE_RUNNING` says a
thread now runs on that CPU. Its data is the process id and the thread id:

```c
        if (e->ev == STATE_RUNNING) {                            /* pid, tid: this thread runs on this CPU now */
            cpu[c].pid = (int)e->w[0];
            cpu[c].tid = (int)e->w[1];
        }
```

**3. Matching.** One open call is kept per client thread:

| Event | What the tracker does |
| --- | --- |
| `SND_MESSAGE` | Opens a call for the thread running on that CPU. Stores the server's process id, the receive id and the time. |
| `REC_MESSAGE` | Finds the open call with the same server process id **and** receive id. Stores the time. |
| `REPLY_MESSAGE`, `MSG_ERROR` | Finds the open call of the client thread it names. Prints the line and closes the call. |

The receive id alone is not enough to match on. It is a small number, and
many clients have the same one. Together with the server's process id it is
unique.

That gives three times per call:

| Column | From | To |
| --- | --- | --- |
| `WAIT` | `SND_MESSAGE` | `REC_MESSAGE`. Long when the server is busy with something else. |
| `SERVICE` | `REC_MESSAGE` | The reply. How long the server held the message. |
| `TOTAL` | `SND_MESSAGE` | The reply. How long the client was stuck. |

Run it in terminal A, this time with only the demo server's calls:

```
# ./step3_calls demo_server
```

Terminal B:

```
# ./demo_client --count 3
call 1: reply 1 after 54.9 ms
call 2: reply 2 after 54.8 ms
call 3: reply 3 after 55.3 ms
```

Terminal A, about a second later:

```
CLIENT               SERVER                 WAIT ms   SERVICE     TOTAL  ENDED BY
demo_client/1        demo_server              0.001    54.899    54.901  MsgReply
demo_client/1        demo_server              0.003    54.809    54.812  MsgReply
demo_client/1        demo_server              0.002    55.273    55.275  MsgReply
```

The totals match what the client measured itself. Run `./step3_calls` with no
name to see every call on the system.

### What step 3 cannot see

Make a call that times out. In terminal B, restart the server so it is busy
for 300 ms before each receive. Then send three calls 100 ms apart, each with
a 100 ms timeout:

```
# slay demo_server
# ./demo_server --busy-ms 300 &
# ./demo_client --count 3 --every-ms 100 --timeout-ms 100
call 1: reply 1 after 0.0 ms
call 2: no reply after 100.9 ms (Connection timed out)
call 3: reply 3 after 0.0 ms
```

Step 3 shows two lines, not three:

```
CLIENT               SERVER                 WAIT ms   SERVICE     TOTAL  ENDED BY
demo_client/1        demo_server              0.002     0.003     0.005  MsgReply
demo_client/1        demo_server              0.003     0.001     0.004  MsgReply
```

Call 2 got no reply, so no reply event was logged, and the tracker never saw
it end. The message events alone do not say when a call is over, or what the
client got back. They also do not say what kind of message it was. Step 4
gets all three from the kernel.

## Step 4: ask the kernel for more with TraceEvent()

The kernel can log the entry and the exit of every kernel call. For a send
those two events hold what is missing:

| Event | Holds |
| --- | --- |
| Entry of the send call | The first 12 bytes of the message. A QNX message starts with its 16-bit type. |
| Exit of the send call | What `MsgSend()` returned, or the error number. It is logged when the call is really over. |

The catch: `tracelogger` can only switch the whole kernel-call class on or
off. On, the trace more than doubles. That is why the flags have `-F1`.

`TraceEvent()` can do what the flags cannot. It adds single events to a trace
that is already running. From `tutorial/step4_types.c`:

```c
static void ask_for_send_calls(void)
{
    static const unsigned kercall[] = { __KER_MSG_SENDV, __KER_MSG_SENDVNC };
    static const unsigned side[]    = { _NTO_TRACE_KERCALLENTER, _NTO_TRACE_KERCALLEXIT };
    for (int i = 0; i < 2; i++)
        for (int j = 0; j < 2; j++)
            if (TraceEvent(_NTO_TRACE_ADDEVENT, side[j], kercall[i]) == -1 ||
                TraceEvent(_NTO_TRACE_SETEVENTWIDE, side[j], kercall[i]) == -1) {
                perror("TraceEvent");
                die("the kernel did not take the events");
            }
}
```

- **Two kernel calls.** Every `MsgSend()` in the C library ends in
  `MsgSendv` or `MsgSendvnc`. In a trace with all kernel calls on, there were
  674 `SND_MESSAGE` events and 475 + 199 entries of those two.
- **`_NTO_TRACE_SETEVENTWIDE`** makes the entry hold 12 bytes of the message.
  Without it, it holds 4.
- **When to call it:** after the header has arrived. `tracelogger` sets the
  kernel's filters when it starts, so an earlier call would be undone.
- **The cost:** four events of the class, not all of them. That is about 10%
  more data, not 120%.
- **Nothing is left behind.** The next `tracelogger` sets the filters again.

In `main()` it is one line, right after the header:

```c
    start_tracelogger();
    read_header();
    ask_for_send_calls();            /* tracelogger is up: the first moment the kernel can be asked */
```

### Reading the new events

Kernel-call events are class 2, `_TRACE_KER_CALL_C`. The event number is the
kernel call number, with flags:

| In the event number | Meaning |
| --- | --- |
| `& _NTO_TRACE_KERCALLMASK` | The kernel call: `__KER_MSG_SENDV` (11) or `__KER_MSG_SENDVNC` (12) |
| `& _TRACE_MAX_KER_CALL_NUM` (128) | Set on an exit, clear on an entry |
| `& _NTO_TRACE_KERCALL64` | Set on the 64-bit form of an event |

| Event | Data words |
| --- | --- |
| Entry | 8 words. Word 5 is the first word of the message: the type in its low 16 bits. |
| Exit, the call worked | The 64-bit form. The value returned, then the start of the reply. |
| Exit, the call failed | 2 words: -1, then the error number. |

Like `SND_MESSAGE`, these events do not name a thread. They belong to the
thread running on that CPU.

The tracker changes in three places:

```c
        if (!(e->ev & _TRACE_MAX_KER_CALL_NUM)) {
            /* Entry, by the thread running here: the connection id, the part counts, then
             * the first 12 bytes of the message. Word 5 starts the message: its type. */
            if (e->n < 6 || (k = call_of(cpu[c].pid, cpu[c].tid, 1)) == NULL) return;
            k->server = 0;
            k->t_send = k->t_recv = k->t_reply = 0;
            k->type = e->w[5] & 0xffffu;
        } else {
            /* Exit: the call is over. The 64-bit form says it worked. The short form
             * holds -1 and the error number. */
            if ((k = call_of(cpu[c].pid, cpu[c].tid, 0)) == NULL) return;
            if (k->t_send != 0) print_call(k, e->t, (e->ev & _NTO_TRACE_KERCALL64) ? 0 : (int)e->w[1]);
            k->pid = 0;
        }
```

- The **entry** opens the call and stores the type.
- `SND_MESSAGE` no longer opens a call. It fills in the server.
- The **exit** prints the line and closes the call. A reply only stores its
  time, for the `SERVICE` column.

The type is shown by its name from `<sys/iomsg.h>` where the program knows
one: `_IO_READ` as `read`, `_IO_WRITE` as `write`, and so on. Any other type
is shown as a number.

### Run it

With the busy server from before still running, terminal A:

```
# ./step4_types demo_server
```

Terminal B:

```
# ./demo_client --count 3 --every-ms 100 --timeout-ms 100
call 1: reply 1 after 0.0 ms
call 2: no reply after 101.0 ms (Connection timed out)
call 3: reply 3 after 0.0 ms
```

Terminal A:

```
CLIENT               SERVER               TYPE       WAIT ms   SERVICE     TOTAL  RESULT
demo_client/1        demo_server          0x200        0.003     0.002     0.011  ok
demo_client/1        demo_server          0x200            -         -   101.026  Connection timed out
demo_client/1        demo_server          0x200        0.003     0.001     0.007  ok
```

All three calls are there. The second has no wait and no service time: the
server never received it. Its total is the client's 101.0 ms. `0x200` is the
demo's own message type.

Now look at more than the demo server. Restart it with 50 ms of work, and
trace everything with `demo` in a name:

```
# slay demo_server
# ./demo_server --work-ms 50 &
```

```
# ./step4_types demo
```

```
# ./demo_client --count 2
call 1: reply 1 after 53.2 ms
call 2: reply 2 after 52.9 ms
```

The end of the output:

```
demo_client/1        procnto-smp-instr    connect      0.000     0.003     0.004  ok
demo_client/1        procnto-smp-instr    connect      0.000     0.002     0.003  ok
demo_client/1        demo_server          0x200        0.001    53.230    53.234  ok
demo_client/1        pipe                 devctl       0.002     0.014     0.062  Function not implemented
demo_client/1        pipe                 write        0.001     0.008     0.010  ok
demo_client/1        demo_server          0x200        0.003    52.931    52.938  ok
demo_client/1        pipe                 write        0.003     0.019     0.030  ok
demo_client/1        pipe                 close        0.004     0.015     0.065  ok
```

One small program makes about 45 calls to start, run and exit. Each `printf`
of the client is a `write` message to the server behind its terminal. Here
that is `pipe`, because the login came over `ssh` without a terminal. The
failed `devctl` is normal: the C library asks the output what it is, once.

Stop the demo server when you are done:

```
# slay demo_server
```

## Traps

Each of these cost time while msgscope and this tutorial were written.

| Trap | What to do |
| --- | --- |
| **A tracer traces itself.** Each `write()` it makes is a message too. The first version of step 4 printed line by line. With no filter, every line made a call, and every call made a line. It never stopped. | Collect a batch and write it once: a big `setvbuf()` buffer and one `fflush()` per batch. |
| **The stream is not in time order.** It holds whole buffers per CPU. | Merge the CPUs by time before matching. |
| **The time in a record wraps.** It is the low 32 bits only: 1.2 seconds here. | Take the high half from the `TIME` event and count the wraps, per CPU. |
| **The class numbers of `-F` are not the class numbers in the stream.** `-F6` switches off the communication class, which is class 7 in a record. `-F7` is the system class, which is class 5. | Read `use tracelogger` for the flags and `<sys/trace.h>` for the records. |
| **Without `-D 1` the stream is not live.** Data comes only when a buffer is full. On a quiet system that is one second in six with nothing. | Keep `-D 1`. |
| **Only one `tracelogger` per system.** A second one fails with "Resource busy". | Stop the other one. Check with `pidin \| grep tracelogger`. |
| **QNX's `traceparser` library cannot read a stream.** It needs a file it can seek in. On a pipe it fails with "Invalid seek". | Decode the stream yourself, as here. |
| **A reply is not the only way a call ends.** A timeout or a dead server ends it with no reply event. | Use the exit event of step 4 as the end of the call. |
| **`MSG_ERROR` is a normal answer.** Five seconds of an idle system had 48 of them. | Take the result from the exit event, not from the kind of reply. |

## What this code leaves out

The tutorial programs are short on purpose. A tool for real use needs more:

- **Dropped events.** When events come faster than they are read, the kernel
  drops some. It says so with a control event, `_TRACE_CONTROL_DROPPED`, and
  the buffer numbers of a CPU jump. After a drop, every open call is in
  doubt. The tutorial code does not look.
- **Threads that die in a call.** Their slot in the table of 1,024 calls is
  never freed.
- **Calls that began before the tracer.** Step 4 skips them: it has no entry
  event for them.
- **More type names.** Step 4 knows eight. QNX's headers name more than 80.
- **Other CPUs.** This code was only run on x86_64.

[msgscope](../README.md), in the same repo, is the full tool built on these
four ideas. It handles all of the above, adds a live table, filters and JSON
output, and can send a summary from many devices to one web page.

## Where to read more

| File | What is in it |
| --- | --- |
| [day-one-tests.md](day-one-tests.md) | The measurements behind steps 1 to 3: the stream layout, what each event holds, drops. |
| [message-types-test.md](message-types-test.md) | The test behind step 4: the `TraceEvent()` calls, their cost, the event layouts. |
| `src/decoder.c` | The decoder of msgscope. It includes no QNX header, so it also runs on a laptop. |
| `src/tracker.c` | The full matching rules, with every case of a call that ends without a reply. |
| `<sys/trace.h>`, `<sys/kercalls.h>`, `<sys/states.h>` in the SDP | The names used in the code above. |
