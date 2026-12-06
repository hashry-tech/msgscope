# Test: can msgscope show what kind of message a call is?

Run on 2026-12-03 on the QEMU target (QNX 8.0.0, x86_64, 2 CPUs). Nothing in
`src/` was changed. The helper is `spike/te_add.c`, the script `spike/t8.sh`.

**Answer: yes.** The kernel can log the entry and the exit of every send, and
nothing else of the kernel-call class. That gives the message type and the
real result of each call, for about 10% more trace data.

## What was asked

msgscope shows who called whom and for how long. It does not show what the
call was, and for a call the server ended with `MsgError()` it cannot say if
that was a failure. The trace has no full messages. But the kernel-call
events of a send hold a little:

| Event | Holds (wide mode) |
| --- | --- |
| Entry of `MsgSendv` / `MsgSendvnc` | the connection id, and the first 12 bytes of the message |
| Exit of `MsgSendv` / `MsgSendvnc` | what the call returned, and the first 12 bytes of the reply. On failure: -1 and the error number. |

The first 2 bytes of a QNX message are its type. The catch was cost:
`tracelogger` can only switch the whole kernel-call class on or off, and on
day one that made the trace three times as big.

## Result 1: the events line up one to one with the calls

In a trace with every kernel call on (`t3b.kev`): 674
`SND_MESSAGE` events, and 475 + 199 = 674 entry events of `MsgSendv` and
`MsgSendvnc`. The entry event comes right before the `SND_MESSAGE`, on the
same CPU.

## Result 2: the kernel will log only these events

`tracelogger` was started the way msgscope starts it, with `-F1` (no kernel
calls). Then `te_add` asked the kernel for four events more:

```c
TraceEvent(_NTO_TRACE_ADDEVENT, _NTO_TRACE_KERCALLENTER, __KER_MSG_SENDV);
TraceEvent(_NTO_TRACE_ADDEVENT, _NTO_TRACE_KERCALLEXIT,  __KER_MSG_SENDV);
TraceEvent(_NTO_TRACE_ADDEVENT, _NTO_TRACE_KERCALLENTER, __KER_MSG_SENDVNC);
TraceEvent(_NTO_TRACE_ADDEVENT, _NTO_TRACE_KERCALLEXIT,  __KER_MSG_SENDVNC);
```

All four calls returned 0. The trace then held these kernel-call events and
no others:

```
296 KER_CALL :MSG_SENDV/11      296 KER_EXIT :MSG_SENDV/11
119 KER_CALL :MSG_SENDVNC/12    119 KER_EXIT :MSG_SENDVNC/12
```

415 sends after the events were added, 415 entry events, 415 exit events.

The next `tracelogger` run, with nothing added, had no kernel-call events: a
new `tracelogger` resets the kernel's settings, so nothing is left behind.

## Result 3: the cost

The same load in each run: 20 calls of 50 ms, in a 6-second trace.

| Run | Bytes | Events | Kernel-call events |
| --- | --- | --- | --- |
| As msgscope runs today | 298,501 | 10,193 | 0 |
| Every kernel call on | 663,633 | 17,630 | 7,752 |
| Today, plus the send calls only | 369,205 | 12,037 | 830 |

The three runs did not see the same background activity (460, 469 and 569
sends), so the byte totals are not a clean comparison. Counted directly: an
entry event is 3 records and an exit event 2, at 16 bytes each. That is about
80 bytes per call, on top of about 650. So:

- **Send calls only: about 10% more data.**
- Every kernel call: about 120% more.

## Result 4: what the events say

**Types.** The low 16 bits of the first word, in the run with send calls only:

| Type | Count | Name in `<sys/iomsg.h>` |
| --- | --- | --- |
| `0x100` | 114 | `_IO_CONNECT`: open a path |
| `0x113` | 65 | `_IO_MSG` |
| `0x116` | 48 | `_IO_CLOSE` |
| `0x102` | 30 | `_IO_WRITE` |
| `0x200` | 20 | the demo's own message type |
| `0x000`, `0x040`, `0x041` | 78 | process manager messages, named in other headers |

In the older trace: `_IO_READ` (`0x101`) 68 times, `_IO_DEVCTL` (`0x106`) 56.

**Results.** The demo's calls in the run with timeouts:

```
demo send: type 0x200, took   0.0 ms, exit: status:0
demo send: type 0x200, took 100.3 ms, exit: ret_val:-1, errno:260
demo send: type 0x200, took 100.6 ms, exit: ret_val:-1, errno:260
```

260 is `ETIMEDOUT`. The client printed "no reply after 100.3 ms" and "100.6
ms": the same numbers, because entry and exit are the real start and end of
the call. Other error numbers seen in that trace: 2 (`ENOENT`) 204 times, 89
(`ENOSYS`) 19, 13, 9, 3 (`ESRCH`), 4 (`EINTR`).

For a call that worked, the exit holds the status the server replied with.
For a read or a write that is the number of bytes: 64, 336 and 4096 showed up.

## What this would give msgscope

| Today | With these events |
| --- | --- |
| `demo_client -> pipe  20us  reply` | `demo_client -> pipe  write  20us  ok` |
| `status`: cannot say if it failed | `ok`, or the error by name: `ETIMEDOUT`, `ENOENT` |
| `unblocked`: worked out from what the thread does next | The exit event is the end of the call. No working out. |

The last row matters most for correctness. The bug of the timeout that does
not end a call exists because the trace gave no sure sign that a call was
over. The exit event is that sign.

## What it would take

- **The source** calls `TraceEvent()` after `tracelogger` has started. That
  is QNX-only code; the laptop build leaves it out.
- **The decoder** reads the kernel-call class. Its layout in the raw stream
  is not measured yet.
- **The tracker** takes the type at the entry and the result at the exit,
  from the thread running on that CPU.
- **The views** get a type column and real result names.
- **A table of names** for message types. `_IO_*` is in `<sys/iomsg.h>`. The
  process manager's types are in other headers. A type nobody knows shows as
  a number.
- **Tests** on new recorded traces, as for everything else.

Not known yet: whether the exit event is always logged while the client
thread is the one running on that CPU, across a move to another CPU.

## What was built (2026-12-04)

All of the above is in msgscope now.

**The open question is answered: yes.** In seven recorded traces, about 7,200
calls, every exit event belongs to the thread last logged as running on that
CPU. No exception.

**The raw layout** of the three event shapes, as the decoder reads them. The
event number is the kernel call number (11 `MsgSendv`, 12 `MsgSendvnc`), plus
`0x80` on an exit, plus `0x200` on the 64-bit form.

| Event | Words | Holds |
| --- | --- | --- |
| Entry, `0x20b` and `0x20c` | 8 | connection id; `sparts` (2 words); `rparts` (2 words); the first 12 bytes of the message. Word 5 is the message's first word: type in the low 16 bits, subtype in the high 16. |
| Exit that worked, `0x28b` and `0x28c` | 6 | the value returned (2 words); the first 12 bytes of the reply; a pad |
| Exit that failed, `0x08b` and `0x08c` | 2 | `0xffffffff`; the error number |

**When to ask.** msgscope calls `TraceEvent()` the moment the stream header
arrives from `tracelogger`. That is early enough: in a live run every line
has a type, from the first one.

**What the events turned up.** Two things nobody had asked about:

- When a shell starts a child, the kernel wakes the shell's thread in the
  middle of its `MsgSend`. The thread waits on a mutex, and the reply comes
  later. msgscope's older rule read that as a call that ended with no reply.
  The exit event shows the real end, so a call that has one is now ended by
  nothing else.
- A thread can wait on a mutex between the entry of `MsgSend` and its
  `SND_MESSAGE`, and another thread can enter a send on the same CPU in
  between. So the entry is kept per thread, not per CPU.

**The cost, live.** Not measured again. The 10% above stands.
