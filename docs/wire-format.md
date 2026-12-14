# Wire format, version 1

What a device sends to the fleet server, and what the server answers. This
file is the definition. msgscope (`src/batch.c`) writes it and the server
(`server/wire/`) reads it. `server/wire/testdata/` holds example batches that
both sides are tested on.

Phase 1 is plain HTTP on a network you trust. There is no login and no
encryption.

## The request

One batch is one request:

```
POST /ingest HTTP/1.1
Host: 192.168.122.1:8080
Content-Type: application/x-ndjson
Content-Length: 612
Connection: close
```

The body is JSON lines: one JSON object per line, each ended by a newline.
Every line has a key `k` that says what kind of line it is. The first line is
always the `hello` line.

```
{"k":"hello","v":1,"device":"car-2","run":"6751a3f2-00000a1c","seq":12,"from_us":8107359560,"to_us":8117359560,"release":"8.0.0","machine":"x86pc","lost":0,"partial":1,"dropped_batches":0,"calls_in_other":0,"calls_left_out":0,"slow_us":10000,"tail":false}
{"k":"sum","client":"demo_client","server":"demo_server","type":"0x200","result":"ok","n":5,"total_us":254763,"max_us":51190}
{"k":"sum","client":"demo_client","server":"pipe","type":"write","result":"ok","n":5,"total_us":355,"max_us":149}
{"k":"open","client":"demo_client","ctid":1,"server":"demo_server","age_us":2400000,"received":true,"id":4711,"parent":null,"root":4711,"stid":1,"deadlock":0}
{"k":"call","t":"02:10:16.359","end_us":8107359560,"client":{"pid":6828056,"tid":1,"name":"demo_client"},"server":{"pid":6803478,"tid":1,"name":"demo_server"},"wait_us":0,"service_us":51864,"total_us":51865,"result":"reply","type":null,"type_id":512,"ok":true,"status":0,"errno":null,"error":null,"id":4702,"parent":null,"root":4702,"guess":false,"handed":false,"show_type":"0x200","show_result":"ok"}
```

### `hello`: who sends, and which batch this is

| Key | Type | Meaning |
| --- | --- | --- |
| `v` | number | The format version. Always 1. |
| `device` | text, 1 to 64 characters | The device's name: `--device`, or its hostname. Not `.` and not `..`: a browser could not open such a device's page. |
| `run` | text, 1 to 32 characters | One start of msgscope. A new start has a new run id: the clock, the process id and a part that differs from boot to boot, in hex. |
| `seq` | number, 1 or more | The batch's number inside its run. The first is 1. Each batch made gets the next number, also the ones the device then drops, so a gap means dropped batches. |
| `from_us`, `to_us` | number | The time this batch covers, in microseconds on the device's trace clock. That clock counts from the device's boot. |
| `release`, `machine` | text | The system, from the trace header: `8.0.0`, `x86pc`. |
| `lost` | number | Trace events the kernel dropped, since msgscope started. |
| `partial` | number | Calls msgscope could not follow, since it started. |
| `dropped_batches` | number | Batches this device dropped because they could not be sent, since msgscope started. |
| `calls_in_other` | number | A batch has at most 1,000 summary rows. Calls beyond that are added up in one row named `(other)`. This is how many calls went there. 0 in a normal batch. |
| `calls_left_out` | number | Calls that should have been sent in full and were not: beyond 200 in a normal batch, beyond 2,000 in a tail batch, beyond the 64 of one tree, or beyond what fits into 1 MB. They are still in the summary rows. |
| `slow_us` | number | This device's limit for "slow", in microseconds: `--push-slow-ms`. A call at or above it is sent in full. An older msgscope does not send the key. |
| `tail` | true or false | This batch was made during a live tail: it holds every call of its time span, up to 2,000 and up to 1 MB (`calls_left_out` counts the rest). A batch is all tail or all normal: when a tail starts or ends, the batch that was being filled is ended at that moment. |

### `sum`: the calls of one kind, added up

One row per client, server, type and result, for the time span of the batch.

| Key | Type | Meaning |
| --- | --- | --- |
| `client`, `server` | text | Program names, as the terminal shows them: `demo_client`, or `pid 4242` when the name is not known. In `sum` and `open` rows a name is cut at 39 bytes; a `call` line has it whole. |
| `type` | text | What the lines view shows under TYPE: `write`, `open`, `0x200`, or `-`. |
| `result` | text | What the lines view shows under RESULT: `ok`, an error name such as `ETIMEDOUT`, or `reply`, `status`, `unblocked`. |
| `n` | number | How many calls. At most 10,000,000,000: the server refuses a batch with more in one row. |
| `total_us` | number | Their total time added up, in microseconds. The average is `total_us / n`. At most 100,000,000,000,000 (three years), and the same for `max_us`. |
| `max_us` | number | The longest one. |

### `open`: a call that is blocked right now

One row per call that has been open for longer than the slow limit, at the
end of the batch's time span. A call in a deadlock gets a row whatever its
age, and those rows come first. At most 100 rows; nothing counts the rest.

| Key | Type | Meaning |
| --- | --- | --- |
| `client`, `server` | text | Program names. |
| `ctid` | number | The client's thread. |
| `age_us` | number | How long it has been open. |
| `received` | true or false | The server has taken the message (reply-blocked), or not yet (send-blocked). |
| `id` | number, 1 or more | The call's number in this run. See "Chains" below. |
| `parent` | number or null | The call it was made inside. null for a top call. |
| `root` | number | The top call of its chain. Its own `id` for a top call. |
| `stid` | number or null | The server thread that has the message. null when none has taken it. |
| `deadlock` | number | 0, or the number of the deadlock the call is in, from 1. Calls with the same number block each other for good. |

A row of a deadlock, from a recorded trace:

```
{"k":"open","client":"demo_server","ctid":1,"server":"demo_relay","age_us":1980977,"received":false,"id":364,"parent":363,"root":361,"stid":null,"deadlock":1}
```

A device marks a deadlock only once it has lasted a second: every thread of
every server in it was stuck for that long. An older msgscope sends none of
the last five keys.

### `call`: one call, in full

Sent for a call that was slow or got no reply, for the other calls of its
chain, and for every call during a tail. It is the line `msgscope --json`
prints, with `"k":"call"` in front and two keys at the end:

| Key | Type | Meaning |
| --- | --- | --- |
| `show_type` | text | The TYPE column's text for this call. |
| `show_result` | text | The RESULT column's text for this call. |

The other keys are the ones `msgscope --json` prints: `t`, `end_us`, `client` and `server` (each with `pid`, `tid`, `name`), `type`, `type_id`, `wait_us`, `service_us`, `total_us`, `result`, `ok`, `status`, `errno`, `error`, and the five chain keys. `end_us` is on the same
clock as `from_us` and `to_us`.

| Key | Type | Meaning |
| --- | --- | --- |
| `id` | number, 1 or more | The call's number in this run. |
| `parent` | number or null | The call it was made inside. null for a top call. |
| `root` | number | The top call of its chain. Its own `id` for a top call. |
| `guess` | true or false | The device is not sure of `parent`: the server thread held more than one message, or its program is known to pass messages between threads. |
| `handed` | true or false | Another thread answered this call than the one that received it. The calls made inside it are then guesses, whatever their own `guess` says. |

A call made inside another, from a recorded trace:

```
{"k":"call","t":"20:11:48.035","end_us":289035057,"client":{"pid":1302551,"tid":1,"name":"demo_relay"},"server":{"pid":1290262,"tid":1,"name":"demo_server"},"wait_us":3,"service_us":51930,"total_us":51933,"result":"reply","type":null,"type_id":512,"ok":true,"status":0,"errno":null,"error":null,"id":245,"parent":244,"root":244,"guess":false,"handed":false,"show_type":"0x200","show_result":"ok"}
```

### Chains

A server thread that holds a client's message and sends one of its own makes
a call inside the client's call. `parent` and `root` tie such calls into a
tree.

- **Ids count per run.** They start at 1 with every start of msgscope. An id
  means something only together with `device` and `run`.
- **A tree comes whole.** When the top call ends and one call of the tree was
  slow or got no reply, the lines of the whole tree are in the same batch,
  the top call's first. So a slow call arrives with the fast calls inside it.
- **A big tree is cut.** Of a tree with more than 64 calls the top call and
  the 63 slowest others are sent. `calls_left_out` counts the rest.
- **A server must cope with a missing parent.** A call can arrive without its
  parent or its top call: its top call ended first, events were dropped, the
  tree was cut, or the call waited five seconds for a top call that stayed
  open. Such a call is sent alone, when it is slow or got no reply. During a
  tail every call is sent the moment it ends, so a tree may be spread over
  several batches.
- **An older msgscope sends none of these keys.** Its calls are single calls.

## The answer

| Status | Body | The device then |
| --- | --- | --- |
| 200 | `{"ok":true,"tail_s":0}` | Takes the batch out of its queue. |
| 200 | `{"ok":true,"repeat":true,"tail_s":0}` | The same. The server had this batch already and did not store it twice. |
| 400 to 499 | `{"ok":false,"error":"..."}` | Drops this batch and counts it. The server will never take it, so sending it again is no use. |
| 500 and above, 100 to 199, 300 to 399, or no answer in 2 seconds | anything | Keeps the batch and sends it again later: after 1 s, 2 s, 4 s, up to 10 s. A redirect is not followed. |

`tail_s` is the number of seconds the device should tail from now: send
every call, once a second. 0 means no tail. The server puts the time that is
left into every answer, not only the first, because an answer can get lost.
The device counts the time down on its own clock and stops by itself.

What a device does with `tail_s`:

- More than 0: it tails until that many seconds from now. A later answer
  moves the end. Never more than 300 seconds, whatever the answer says.
- 0: it stops tailing with this answer.
- No answer at all: the end it last heard of stays, and passes by itself.

Of a tail batch's calls the server keeps only those it would have got in a
normal batch: total time at or above `slow_us`, or `"result":"unblocked"`.
All of them go to the page that asked for the tail. With no `slow_us` in the
`hello` line the server keeps every call.

## Rules

- **Times.** The server does not trust a device's clock. It stamps every
  batch with its own clock on arrival. `from_us`, `to_us` and `end_us` are
  only compared with each other, inside one batch.
- **Once only.** The server keeps the highest `seq` it has stored for each
  `device` and `run`. A batch whose `seq` is not above that is a repeat.
- **Size.** A batch is at most 1 MB. A bigger one is refused with 400.
- **Lines the server does not know.** A line with an unknown `k` is skipped.
  An unknown key in a known line is ignored. So a newer msgscope can talk to
  an older server.
- **A wrong version.** A `hello` line with another `v` is refused with 400.
- **Text.** UTF-8. Quotes, backslashes and control characters are escaped as
  JSON asks.
- **Numbers.** Whole numbers only.
