# The models

Four parts of msgscope were written as state machines in TLA+ and checked
with TLC, the TLA+ model checker, before their code was written. A model
tries every order of events within its bounds. A test only tries the orders
someone thought of.

| Model | What it covers | States checked |
| --- | --- | --- |
| [MsgScope.tla](MsgScope.tla) | Capturing and matching calls: the client thread in the kernel, the `tracelogger` child, the capture session, and the tracker's entry per call. Events can be dropped. | 8,105,732 |
| [CallTypes.tla](CallTypes.tla) | The entry and exit events of `MsgSend`: when a call is shown, and with what result. | 11,689,760 |
| [Fleet.tla](Fleet.tla) | A device and the fleet server: the device's queue, lost requests and answers, repeats, and the live tail. Two devices report the same name. | 734,080 |
| [Chains.tla](Chains.tla) | Call chains and the deadlock alarm: which call was made inside which, the chains view that keeps a call until its top call ends, and when the alarm may fire. A client, a server with two threads and a backend with one. The server may pass a message from one thread to another, which the trace does not show. Events can be dropped. | 167,439 |

## The rules

Each rule must hold in every state the model can reach.

| Model | Rule | What it says |
| --- | --- | --- |
| MsgScope | `NoWrongLine` | A printed line never joins two different calls. |
| MsgScope | `UnblockedIsReal` | A call is shown as unblocked only if it really ended with no reply. |
| MsgScope | `NoStaleOpen` | Once the stream is read, a call the tracker holds open is really open. A call that is over does not stay "blocked" on screen. |
| MsgScope | `NoHang` | When `tracelogger` is gone, msgscope can always move on by itself. It never waits forever. |
| MsgScope | `NoOrphanLogger` | After msgscope stops, no `tracelogger` is left running. |
| CallTypes | `NoWrongLine`, `UnblockedIsReal`, `NoStaleOpen` | As above, with the new events. |
| CallTypes | `CodeIsRight` | The result on a line is what `MsgSend` returned for that call. |
| CallTypes | `NeverSentNeverShown` | A send that failed before any message was sent is not shown as a call. |
| CallTypes | `OneLinePerCall` | No call is printed twice. |
| Fleet | `NoDoubleCount` | The server stores no batch twice. |
| Fleet | `NothingVanishes` | Every batch is stored, still waiting, or counted as dropped. |
| Fleet | `NeverWaits` | Reading the trace never waits for the network. |
| Fleet | `TailAgrees` | When the page shows a tail as running and the device is not tailing, the next answer tells the device. |
| Chains | `SureLinkIsRight` | In a server whose threads take one message at a time and answer it themselves, a link without a `?` is right. Also after dropped events. |
| Chains | `KnownMeansGuess` | Once msgscope has seen a server answer from another thread than the one that received, every later link through that server is a guess. So are the links under the call that showed it. |
| Chains | `PrintedOnce` | The chains view prints no call twice. |
| Chains | `NoLostPrint` | Every call the tracker hands out is printed, or is kept for its top call. |
| Chains | `KeptIsInsideAnother` | Only a call made inside another call is ever kept. |
| Chains | `AlarmIsReal` | Every thread the deadlock alarm names is truly stuck: none of them can go on by itself. |

The definitions named `Never...` near the end of each file are not rules.
Each says that something good never happens, and TLC must find it false. That
shows the model can reach the cases it is meant to cover.

One of them in `Chains.tla` is a limit, not something good:
`NeverWrongSure`. TLC finds it false too. A link can be shown without a `?`
and be wrong, as long as msgscope has not yet seen that server pass a message
on. The README says so under "What it cannot do".

## What the models found

- **MsgScope** found three bugs in the first design: a call that ends with no
  reply stayed "blocked" on screen, one lost event could join two calls into
  one line, and msgscope hung at start when `tracelogger` could not start. It
  also confirmed a fourth, found by a test on the target: a timeout that does
  not end the call was shown as unblocked.
- **CallTypes** found none. A recorded trace found one instead: while a
  process is spawned, the kernel wakes the calling thread inside its
  `MsgSend`.
- **Fleet** found three: two devices under one name had a batch counted
  twice, a full queue made a batch vanish without a count, and a lost answer
  left the page waiting for a tail that never started.
- **Chains** found two. A server thread passed a client's message to another
  thread and then made a call of its own; that call was shown inside the
  client's call, as a sure link, and it was not. And the alarm fired for a
  loop of blocked threads while a free thread of one server could still take
  the message and end it.

The `Fix...` constants in `MsgScope.tla`, `Fleet.tla` and `Chains.tla` switch
each fix on or off. Set one to `FALSE` in the `.cfg` file and TLC shows the
bug again, with the steps that lead to it.

## Run them

You need Java and `tla2tools.jar` from the
[TLA+ releases](https://github.com/tlaplus/tlaplus/releases).

```sh
cd docs/models
java -cp tla2tools.jar tlc2.TLC -config Fleet.cfg -workers auto -deadlock Fleet.tla
java -cp tla2tools.jar tlc2.TLC -config MsgScope.cfg -workers auto -deadlock MsgScope.tla
java -cp tla2tools.jar tlc2.TLC -config CallTypes.cfg -workers auto -deadlock CallTypes.tla
java -cp tla2tools.jar tlc2.TLC -config Chains.cfg -workers auto -deadlock Chains.tla
```

Each run ends with "Model checking completed. No error has been found." On a
16-thread PC they took 6, 40, 71 and 6 seconds. `-deadlock` turns off TLC's
deadlock check: each model ends on purpose, when its calls or batches are
used up.

The tests in `tests/test_tracker.c`, `tests/test_source.c` and
`tests/test_push.c` that name a rule or a finding replay the steps TLC found,
against the real code.
