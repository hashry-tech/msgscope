# Recorded traces

Kernel traces recorded on a real QNX 8.0.0 target (QEMU, x86_64, 2 CPUs) on
2026-12-03, while the demo programs ran. The tests replay them, so the decoder
and the tracker are tested on real data with no QNX machine at hand.

| File | What was running | What the demo client printed |
| --- | --- | --- |
| `t3a.kev` | `demo_server --busy-ms 20 --work-ms 50`, 2 calls | reply after 51.3 ms and 51.7 ms |
| `t3c.kev` | `demo_server --busy-ms 300`, 3 calls with `--timeout-ms 100` | reply, "no reply after 102.1 ms", reply |
| `t3d.kev` | `demo_server --no-reply`, 2 calls with `--timeout-ms 100` | "no reply" after 101.4 ms and 102.1 ms |
| `t3e.kev` | `demo_server --work-ms 3000`, 1 call; the client was killed after 1 s | nothing: it was killed |
| `t3f.kev` | `demo_server --work-ms 3000`, 1 call; the server was killed after 1 s | "no reply after 1001.8 ms (No such process)" |
| `t4.kev` | a slow reader and two clients calling flat out, so the kernel dropped events | not relevant |

They were recorded with `spike/t3.sh` and `spike/t4.sh`. The first five used
the flags msgscope uses: `tracelogger -c -w -F1 -F2 -F7`.

## Traces with the send events

Recorded on 2026-12-04 with `spike/t9.sh`, on the same target. `tracelogger`
ran with the same flags, and one second in, `spike/te_add` asked the kernel
to also log the entry and the exit of `MsgSendv` and `MsgSendvnc`. That is
what msgscope itself does in a live run. These traces hold each call's
message type and what `MsgSend` returned.

| File | What was running | What the demo client printed |
| --- | --- | --- |
| `t9a.kev` | `demo_server --work-ms 50`, 5 calls | reply after 50.5, 51.3, 51.2, 51.0 and 51.1 ms |
| `t9b.kev` | `demo_server --busy-ms 300`, 3 calls with `--timeout-ms 100` | reply, "no reply after 101.1 ms (Connection timed out)", reply |
| `t9c.kev` | `demo_server --work-ms 300`, 2 calls with `--timeout-ms 100`; then `demo_server --no-reply`, 1 call with `--timeout-ms 100` | reply after 300.6 and 301.0 ms: the timeout did not end the call. Then "no reply after 101.2 ms (Connection timed out)" |
| `t9d.kev` | no demo program: two shell pipelines, `ls /proc/boot \| grep -c nto` and `ls /tmp \| wc -l` | not relevant |

`t9d` was recorded with `spike/t9d.sh`. It is there for one case: a shell that
starts a child. While the child is made, the kernel wakes the shell's thread
inside its `MsgSend` and it waits on a mutex; the reply comes later. Without
the exit event that looks like a call that ended with no reply. The trace has
8 such `_PROC_SPAWN` calls, and msgscope must show each as a call that worked.

What `traceprinter` counts in them:

| Trace | Entries of a send | Exits | Exits with an error |
| --- | --- | --- | --- |
| `t9a` | 320 | 320 | 43 |
| `t9b` | 290 | 290 | 44, one of them errno 260 (`ETIMEDOUT`) |
| `t9c` | 1,150 | 1,150 | 105, one of them errno 260 |
| `t9d` | 1,309 | 1,309 | 214. 8 of them are sends that never sent a message (errno 9, a bad connection id) |

msgscope gives the same numbers of failed calls: 43, 44, 105, and 206 plus the
8 that are not calls. In all four, every entry, send, reply and exit lines up
per thread when the exit is given to the thread running on its CPU: 3,022
calls, no exception.

The demo's calls in the new traces, against what the client printed:

| Trace | msgscope shows | The client printed |
| --- | --- | --- |
| `t9a` | `ok` after 50.5, 51.2, 51.1, 50.9 and 51.0 ms | reply after 50.5, 51.3, 51.2, 51.0 and 51.1 ms |
| `t9b` | `ok`, `ETIMEDOUT` after 100.9 ms, `ok` | reply, no reply after 101.1 ms (Connection timed out), reply |
| `t9c` | `ok` after 300.5 and 301.0 ms, then `ETIMEDOUT` after 101.2 ms | reply after 300.6 and 301.0 ms, then no reply after 101.2 ms (Connection timed out) |

## Traces with a chain and a deadlock

Recorded on 2026-12-07 with `spike/t15.sh`, on the same target and in the same
way as the traces above. Here a third program, `demo_relay`, stands between
the client and the server: it calls `demo_server` before it answers.

| File | What was running | What the demo client printed |
| --- | --- | --- |
| `t15a.kev` | `demo_server --work-ms 50`, `demo_relay --work-ms 10`, 5 calls of `demo_client --to relay` | reply after 63.2, 66.1, 64.0, 65.5 and 66.1 ms |
| `t15b.kev` | `demo_server --call-back`, `demo_relay`, 1 call of `demo_client --to relay`. `demo_server` was slain 5 s after the call. | "no reply after 5009.1 ms (No such process)" |

In `t15b` the server sends a message back to the relay before it answers. The
relay's one thread waits for that very answer, so nobody takes the message:
three calls that cannot end by themselves. `pidin` showed one thread each for
`demo_server` and `demo_relay` while they hung.

What `traceprinter` counts in them:

| Trace | Entries of a send | Exits | Exits with an error |
| --- | --- | --- | --- |
| `t15a` | 325 | 325 | 43 |
| `t15b` | 1,016 | 1,016 | 126: two with errno 3 (`ESRCH`) and one with errno 39 |

What msgscope shows, against what the client printed:

| Trace | msgscope shows | The client printed |
| --- | --- | --- |
| `t15a` | Five trees. The top calls took 63.2, 66.1, 64.0, 65.5 and 66.1 ms. Inside each, `demo_relay > demo_server` took 51.9 to 55.1 ms. OWN of the top calls is 10.8 to 11.5 ms: the relay's `--work-ms 10`. | reply after 63.2, 66.1, 64.0, 65.5 and 66.1 ms |
| `t15b` | A `DEADLOCK` block with three calls, 1.2 s after the last of them was sent. `DEADLOCK over` after 5.3 s. The client's call ends with `ESRCH` after 5009.1 ms. | no reply after 5009.1 ms (No such process) |

The call `demo_server > demo_relay` in `t15b` ends with errno 39, which msgscope
prints by its QNX name, `EL3HLT`. That is what the kernel logs for the send of
a thread that a signal ended, and `traceprinter` prints the same number. No
program ever saw that value: the thread was gone.

`spike/crosscheck.py`, which reads `traceprinter`'s text with separate code
(see below), agrees on both:

| Trace | Finished calls | Same in both | With a type and a result in both | Same result | Same type |
| --- | --- | --- | --- | --- | --- |
| `t15a` | 471 | 471 | 324 | 324 | 324 |
| `t15b` | 1,159 | 1,159 | 1,007 | 1,007 | 1,006, and 1 confirmed by the thread's own events |

One call in `t15b` has a type and no result: a `_PROC_SPAWN` of the shell,
whose thread did not come back from that send inside the trace.

## The .expected files

`<trace>.expected` is what this command must print, byte for byte:

```sh
msgscope --read tests/fixtures/<trace>.kev --name demo_
```

That is every call where a demo program is the client or the server. The test
`test_replay_fixtures` in `tests/test_cli.sh` compares them on every
`make host-test`.

`t15a.chains.expected` and `t15b.chains.expected` are the same with `--chains`:
the tests `chains_replay` and `deadlock_replay_chains` compare them. Their
times are those of the lines view, and a top call's OWN is its total less the
call inside it: 63.2 ms less 51.9 ms is 11.3 ms in the first tree of `t15a`.

The files were made by msgscope itself, so on their own they only show that
its output has not changed. They were checked in two ways before they were
kept:

**Against what the client printed.** The calls between the two demo programs:

| Trace | msgscope shows | The client printed |
| --- | --- | --- |
| `t3a` | `reply` after 51.3 ms and 51.6 ms | 51.3 ms and 51.7 ms |
| `t3c` | `unblocked` after 102.0 ms | no reply after 102.1 ms |
| `t3d` | `status` after 101.4 ms and 102.1 ms | no reply after 101.4 ms and 102.1 ms |
| `t3e` | `reply` after 3004.3 ms | the server works for 3000 ms |
| `t3f` | `unblocked` after 1001.8 ms | no reply after 1001.8 ms |

The client's own numbers include the time to get into and out of the kernel,
so they run up to 0.1 ms longer.

**Against QNX's traceprinter, with separate code.** `spike/crosscheck.py`
reads `traceprinter`'s text for the same trace, pairs sends with replies in
its own, simpler way, and compares every finished call with msgscope's:
client, server, end time, total time and wait time, to the microsecond.

| Trace | Finished calls | Same in both |
| --- | --- | --- |
| `t3a` | 599 | 599 |
| `t3c` | 618 | 618 |
| `t3d` | 648 | 648 |
| `t3e` | 974 | 973, and 1 confirmed by its events |
| `t3f` | 985 | 985 |

The one call in `t3e` that the script's pairing missed is a thread that was
preempted in the middle of its send and finished it on the other CPU. Its
send, receive and reply are in the trace at exactly the times msgscope gives.
The tracker has a test for it: `test_preempted_mid_send_and_moved_cpu`.

For the traces with the send events, the same script also compares what kind
of message each call was and what `MsgSend` returned. It takes the type from
the word `traceprinter` prints for the entry event, so this checks msgscope's
reading of that event too.

| Trace | Calls with a type and a result in both | Same result | Same type |
| --- | --- | --- | --- |
| `t9a` | 319 | 319 | 319 |
| `t9b` | 288 | 288 | 288 |
| `t9c` | 1,138 | 1,138 | 1,138 |
| `t9d` | 1,274 | 1,274 | 1,268, and 6 confirmed by the thread's own events |

In no trace does msgscope show a call with a type and no result.

The 6 in `t9d` are threads that entered `MsgSend`, waited on a mutex before
their message was sent, and found another thread's send entered on their CPU
when they ran again. The script pairs a send with the entry just before it on
the same CPU, which is then the other thread's. msgscope keeps the entry per
thread. The script confirms each of the 6 from the events of the thread
itself. The tracker has a test for it:
`test_entry_then_mutex_then_send_keeps_its_own_type`.

To run the cross-check again you need the QNX SDP for `traceprinter`:

```sh
traceprinter -f tests/fixtures/t3a.kev > /tmp/t3a.txt
make host
python3 spike/crosscheck.py tests/fixtures/t3a.kev /tmp/t3a.txt build/host/msgscope
```

## Traces made by hand

Two traces were not recorded. `tests/fake/hand_trace.py` writes them, event by
event, in the shapes the recorded traces have: one CPU, a clock of one tick
per microsecond, and only the events msgscope reads.

| File | What it holds |
| --- | --- |
| `hand-chain.kev` | `demo_client` calls `demo_relay`, which works 10 ms, calls `demo_server` (50 ms), works 1 ms more and answers. Five times, half a second apart. |
| `hand-deadlock.kev` | The same call, but `demo_server` calls `demo_relay` back before it answers. Each has one thread, so nothing can move. Five seconds later `demo_server` is killed, and the two open calls end with `ESRCH`. A fourth program runs ten times a second all along, so that the trace clock goes on. |

They are there so that a chain and a deadlock are the same on every run, with
no QNX machine at hand. They do not show that msgscope reads a real system
right: the recorded traces do that.

What msgscope must print for them, byte for byte:

| File | Command |
| --- | --- |
| `hand-chain.chains.expected` | `msgscope --read tests/fixtures/hand-chain.kev --chains --name demo_` |
| `hand-deadlock.expected` | `msgscope --read tests/fixtures/hand-deadlock.kev --name demo_` |
| `hand-deadlock.chains.expected` | `msgscope --read tests/fixtures/hand-deadlock.kev --chains --name demo_` |

These three files were not made by msgscope. They were worked out from the
times in the script and from the formats, and then compared:

- The chain: the top call runs from 10 us to 61,070 us after its start, so
  61.1 ms. The call inside it runs from 10,030 us to 60,050 us: 50.0 ms.
  OWN of the top call is the difference, 11.0 ms, which is 18% of 61.1 ms.
- The deadlock: the last of its three calls is sent 100.502050 s after boot.
  msgscope looks for deadlocks four times a second of trace time. The look at
  100.8 s is the first to see it, and the look at 102.0 s is the first one a
  full second later: "blocked for 1.5s". The look at 105.6 s is the first
  after the kill: "over after 5.1s".

The first 2,631 bytes of `hand-deadlock.kev` end before the kill. The test
`deadlock_in_table` replays just those, to see the table's `DEADLOCK` line.

To write the two traces again:

```sh
python3 tests/fake/hand_trace.py tests/fixtures
```

## When the output format changes on purpose

Look at the difference first. Then make the files again. (`t9d` has no demo
program in it, so it has no `.expected` file.)

When the TYPE column was added, on 2026-12-04, the five older files were
compared with the new output with that column cut out: the same, byte for
byte. Their traces hold no send events, so TYPE is `-` on every line.

The files were made once more the same day, when the lines view learned to
keep the thread id of a long name: `procnto-smp-instr/16` had been cut to
`procnto-smp-instr/1`, and is now `procnto-smp-inst/16`. The check then: only
the CLIENT and SERVER columns differ, and only on lines where one of them had
been cut.

```sh
make host
for t in t3a t3c t3d t3e t3f t9a t9b t9c t15a t15b; do
  build/host/msgscope --read tests/fixtures/$t.kev --name demo_ > tests/fixtures/$t.expected
done
for t in t15a t15b; do
  build/host/msgscope --read tests/fixtures/$t.kev --chains --name demo_ > tests/fixtures/$t.chains.expected
done
```
