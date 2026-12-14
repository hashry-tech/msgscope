# Ask the trace

The fleet server has one more address: `/mcp`. An AI assistant that is given
this address can read what the devices reported and answer questions in plain
words: which device is in trouble, where a slow call spent its time, what is
blocked right now.

```
http://<server>:8080/mcp
```

It speaks MCP, the Model Context Protocol: the open protocol assistants use
to call tools on a server. The address has six tools. All six only read.
Nothing an assistant does there can change the data, start a tail or change a
setting.

The address is on by default. `msgscope-server --no-mcp` turns it off.

You need no assistant to try it. Every tool can be called with `curl`, and
this guide shows each one that way.

## Try it in five minutes

This needs no QNX target. Three recorded traces act as three devices. From
the top of the repo:

```sh
make host web server
build/server/msgscope-server --listen 127.0.0.1:8080 --offline-after 1d
```

`--listen 127.0.0.1:8080` keeps the server to its own machine. `make web`
needs Node and is only for the page; `make host server` is enough for this
guide.

In a second terminal:

```sh
build/host/msgscope --read tests/fixtures/t15a.kev --push http://127.0.0.1:8080 --device car-chain --quiet
head -c 300000 tests/fixtures/t15b.kev > /tmp/t15b-start.kev
build/host/msgscope --read /tmp/t15b-start.kev --push http://127.0.0.1:8080 --device car-deadlock --quiet
build/host/msgscope --read tests/fixtures/t9a.kev --push http://127.0.0.1:8080 --device car-idle --quiet
```

| Device | What it replays |
| --- | --- |
| `car-chain` | Five slow calls that go through a relay to a server. |
| `car-deadlock` | The first half of a trace with a deadlock. The file is cut off while the deadlock is on, so the device's last word is: three calls are blocked. |
| `car-idle` | A quiet system with a demo client and server. |

A replayed device sends once and is then silent. The server calls a silent
device offline after five minutes, and an offline device's blocked calls are
no longer listed. `--offline-after 1d` gives you a day.

## Connect an assistant

Give the assistant the address. How that is done depends on the assistant.
There are two common ways.

**A settings file.** Many assistants keep a list of MCP servers in a JSON
file. The entry for this server looks like this:

```json
{
  "mcpServers": {
    "msgscope": { "type": "http", "url": "http://127.0.0.1:8080/mcp" }
  }
}
```

That is the form the assistant used for the test below took. Others name the
keys differently. Look for "MCP", "remote server" or "streamable HTTP" in
your assistant's documentation.

**A command.** Some assistants have a command that writes that entry for
you. It takes a name, the word `http` for the kind of server, and the
address.

Three things to know:

- **The assistant must be able to reach the address.** An assistant that
  runs on your PC reaches `127.0.0.1`. One that runs in its maker's cloud
  does not, and it does not reach a server inside your network either.
- **There is no login.** Leave any field for a key or a token empty.
- **Some assistants only start local programs** and cannot use an address.
  They need a small bridge program in between. msgscope does not have one.

Then ask. For example:

- "Which device is in trouble, and why?"
- "Where did the slowest call on car-chain spend its time?"
- "Is anything deadlocked?"
- "What is the slowest kind of call across all devices?"

## With curl

Two shell functions are enough. `ask` calls a tool. `show` prints the answer
on more than one line; it needs `python3` and nothing else.

```sh
ask() {
    curl -s http://127.0.0.1:8080/mcp -H 'Content-Type: application/json' \
        -d '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"'"$1"'","arguments":'"${2:-{\}}"'}}'
}
show() {
    python3 -c 'import json,sys; r=json.load(sys.stdin)["result"]; print(json.dumps(r.get("structuredContent") or r, indent=1))'
}
```

The names of the tools:

```sh
curl -s http://127.0.0.1:8080/mcp -H 'Content-Type: application/json' \
    -d '{"jsonrpc":"2.0","id":1,"method":"tools/list"}' \
    | python3 -c 'import json,sys; [print(t["name"]) for t in json.load(sys.stdin)["result"]["tools"]]'
```

```
list_devices
device_overview
slow_calls
call_chain
blocked_now
fleet_pairs
```

`tools/list` also gives each tool's description and its arguments, with
their ranges. That is what an assistant reads.

## The six tools

The answers below are real. They come from the three replayed devices above.
Some keys are left out to keep them short; `...` marks each place. Times
ending in `_us` are microseconds. Times ending in `_ms` are milliseconds
since 1970, by the server's clock, so yours will differ.

| Tool | Arguments | What it answers |
| --- | --- | --- |
| `list_devices` | none | Every device, the worst first. |
| `device_overview` | `device`, `minutes` (1 to 1440, default 15) | One device and its 20 slowest kinds of call. |
| `slow_calls` | `device`, `limit` (1 to 50, default 20) | The newest calls the device sent in full, each with the slowest part of its chain. |
| `call_chain` | `device`, `call` | One call and every call made inside it. |
| `blocked_now` | `device` (optional) | Blocked calls and deadlocks, for one device or for all. |
| `fleet_pairs` | `minutes`, `limit` (1 to 200, default 20) | All devices added up, per kind of call. |

### list_devices

"Which devices are there, and which is worst?"

```sh
ask list_devices | show
```

```
{
 "devices": [
  {
   "name": "car-deadlock",
   "state": "late",
   ...
   "release": "8.0.0",
   "machine": "x86pc",
   ...
   "worst_us": 1640,
   "worst_client": "sh",
   "worst_server": "procnto-smp-instr",
   "worst_type": "proc_spawn",
   "blocked_now": 3,
   "oldest_blocked_us": 3245148,
   "deadlocked": 3,
   ...
  },
  {
   "name": "car-chain",
   "state": "late",
   ...
   "worst_us": 66095,
   "worst_client": "demo_client",
   "worst_server": "demo_relay",
   "worst_type": "0x200",
   "blocked_now": 0,
   "oldest_blocked_us": null,
   "deadlocked": 0,
   ...
  },
  {
   "name": "car-idle",
   ...
  }
 ],
 "now_ms": 1796693644774
}
```

A device with a deadlock comes first. `deadlocked` is how many of its
blocked calls are in one. `worst_us` is the longest finished call of the last
15 minutes; a call that is still blocked is not in it.

Some values depend on when you ask, because a replayed device sends once.
`state` is `online` for 30 seconds and then `late`. The keys left out here
include `calls_per_s` and `failed_share`, which count the last minute, and
the times. The `worst_` keys are empty 15 minutes after the replay. The
examples of `device_overview` and `fleet_pairs` below look back 60 minutes,
so ask them within the hour.

### device_overview

"What does car-chain spend its time on?"

```sh
ask device_overview '{"device":"car-chain","minutes":60}' | show
```

```
{
 "device": {
  "name": "car-chain",
  ...
 },
 "minutes": 60,
 "now_ms": 1796693644893,
 "pairs": [
  {
   "client": "demo_client",
   "server": "demo_relay",
   "type": "0x200",
   "result": "ok",
   "n": 5,
   "avg_us": 64974,
   "max_us": 66095
  },
  {
   "client": "demo_relay",
   "server": "demo_server",
   "type": "0x200",
   "result": "ok",
   "n": 5,
   "avg_us": 53883,
   "max_us": 55147
  },
  {
   "client": "tracelogger",
   "server": "devb-eide",
   "type": "write",
   "result": "ok",
   "n": 6,
   "avg_us": 3017,
   "max_us": 17166
  },
  ...
 ],
 "pairs_in_all": 76
}
```

`device` is the device's row, as `list_devices` gives it. `pairs` holds the
20 slowest of the 76 kinds of call the device made.

### slow_calls

"Which calls on car-chain were slow?"

```sh
ask slow_calls '{"device":"car-chain","limit":2}' | show
```

```
{
 "calls": [
  {
   "calls_inside": 0,
   "client": "tracelogger",
   "ctid": 1,
   "id": 11,
   "result": "ok",
   "server": "devb-eide",
   "service_us": 17163,
   "slowest_part": null,
   "stid": 16,
   "t_ms": 1796693639943,
   "total_us": 17166,
   "type": "write",
   "wait_us": 3
  },
  {
   "calls_inside": 1,
   "client": "demo_client",
   "ctid": 1,
   "id": 9,
   "result": "ok",
   "server": "demo_relay",
   "service_us": 66088,
   "slowest_part": {
    "client": "demo_relay",
    "depth": 1,
    "guess": false,
    "id": 10,
    "own_us": 55147,
    "server": "demo_server",
    "share": 0.8344227568467242,
    "type": "0x200"
   },
   "stid": 1,
   "t_ms": 1796693638510,
   "total_us": 66090,
   "type": "0x200",
   "wait_us": 2
  }
 ],
 "device": "car-chain",
 "now_ms": 1796693644834,
 "reading": "The newest first. calls_inside: how many calls the server made while it held this one. ..."
}
```

The second call took 66.1 ms. `slowest_part` says where most of it went:
55.1 ms, 83%, in the call `demo_relay` made to `demo_server`. Every answer
that needs it has a `reading` key like this one, which tells the assistant
how to read the numbers.

The `id` is the server's own number for a stored call. With a fresh data
file and the steps above you get the same ids as here.

### call_chain

"Show me the whole chain of that call."

```sh
ask call_chain '{"device":"car-chain","call":9}' | show
```

```
{
 "calls": 2,
 "device": "car-chain",
 "lines": [
  {
   "client": "demo_client",
   "ctid": 1,
   "depth": 0,
   "guess": false,
   "id": 9,
   "own_us": 10943,
   "result": "ok",
   "server": "demo_relay",
   "service_us": 66088,
   "share": 0.16557724315327585,
   "slowest_part": false,
   "stid": 1,
   "t_ms": 1796693638510,
   "total_us": 66090,
   "type": "0x200",
   "wait_us": 2
  },
  {
   "client": "demo_relay",
   "ctid": 1,
   "depth": 1,
   "guess": false,
   "id": 10,
   "own_us": 55147,
   "result": "ok",
   "server": "demo_server",
   "service_us": 55144,
   "share": 0.8344227568467242,
   "slowest_part": true,
   "stid": 1,
   "t_ms": 1796693638509,
   "total_us": 55147,
   "type": "0x200",
   "wait_us": 2
  }
 ],
 "reading": "The top call first. depth 1 is a call the server of the line above made while it held that message, and so on. ..."
}
```

This is the tree `msgscope --chains` prints for the same call: 66.1 ms in
all, 10.9 ms of it in `demo_relay` itself, 55.1 ms in `demo_server`. Any id
of the chain gives the whole chain. `guess` is true for a link msgscope is
not sure of, the `?` of the terminal.

### blocked_now

"Is anything stuck?"

```sh
ask blocked_now | show
```

```
{
 "devices": [
  {
   "blocked": [
    {
     "client": "demo_client",
     "ctid": 1,
     "server": "demo_relay",
     "age_us": 3245148,
     "received": true,
     "stid": 1,
     "deadlock": 1
    },
    {
     "client": "demo_relay",
     "ctid": 1,
     "server": "demo_server",
     "age_us": 3245144,
     "received": true,
     "stid": 1,
     "deadlock": 1
    },
    {
     "client": "demo_server",
     "ctid": 1,
     "server": "demo_relay",
     "age_us": 3245141,
     "received": false,
     "stid": null,
     "deadlock": 1
    }
   ],
   "deadlocks": [
    {
     "calls": 3,
     "number": 1,
     "summary": "3 calls can never end by themselves. Only a timeout, a signal or the end of a program can end this."
    }
   ],
   "device": "car-deadlock",
   "state": "late"
  }
 ],
 "devices_left_out": 0,
 "devices_with_a_deadlock": 1,
 "now_ms": 1796693644809,
 "reading": "blocked: the calls that were blocked at the end of the device's newest batch; those of a deadlock first, in the order who waits on whom. ..."
}
```

The client waits on the relay, the relay waits on the server, and the server
has sent a message back to the relay that nobody takes: the relay's one
thread is the one that waits. With no `device` the tool lists every device
that has a blocked call, at most 50.

### fleet_pairs

"What is slowest across all devices?"

```sh
ask fleet_pairs '{"minutes":60,"limit":3}' | show
```

```
{
 "minutes": 60,
 "now_ms": 1796693644927,
 "pairs": [
  {
   "client": "demo_client",
   "server": "demo_relay",
   "type": "0x200",
   "devices": 1,
   "n": 5,
   "failed": 0,
   "avg_us": 64974,
   "max_us": 66095
  },
  {
   "client": "demo_relay",
   "server": "demo_server",
   "type": "0x200",
   "devices": 1,
   "n": 5,
   "failed": 0,
   "avg_us": 53883,
   "max_us": 55147
  },
  {
   "client": "demo_client",
   "server": "demo_server",
   "type": "0x200",
   "devices": 1,
   "n": 5,
   "failed": 0,
   "avg_us": 50952,
   "max_us": 51190
  }
 ],
 "pairs_in_all": 80
}
```

### A mistake in a call

A wrong name or a number out of range is not a protocol error. It comes back
as an answer with `isError`, in a sentence that says what to do, so the
assistant can mend its call:

```sh
ask device_overview '{"device":"car-9"}' | show
```

```
{
 "content": [
  {
   "text": "No device is named \"car-9\". Call list_devices first: it gives the names.",
   "type": "text"
  }
 ],
 "isError": true
}
```

## From "which device" to one call

This is the path an assistant takes for "which device is in trouble, and
where does the time go?". Each step is one tool call from above.

| Step | Tool | What it learns |
| --- | --- | --- |
| 1 | `list_devices` | `car-deadlock` has 3 blocked calls, all 3 in a deadlock. `car-chain` has a worst call of 66.1 ms, `demo_client > demo_relay`. |
| 2 | `blocked_now` | The three calls of the deadlock, who waits on whom, and that the last message was never taken. |
| 3 | `slow_calls` for `car-chain` | The 66.1 ms call has one call inside it, and 83% of the time went there. |
| 4 | `call_chain` with that id | The whole tree: 10.9 ms in `demo_relay`, 55.1 ms in `demo_server`. |

This was tried with one assistant, a command-line one, against these three
devices. It listed the six tools and called each one. Its answers: the
device in trouble is `car-deadlock`, with three calls in one deadlock, and
the last of them was never taken by a server thread; `demo_server` used 83%
of the slow call on `car-chain`; and the slowest kind of call across the
fleet is `demo_client > demo_relay`.

## What it cannot do

- **It only reads.** There is no tool that writes, on purpose.
- **There is no login and no HTTPS**, as for the page. Anyone who can reach
  the port can ask. Run the server on a network you trust, start it with
  `--listen 127.0.0.1:8080` to keep it to its own machine, or turn the
  address off with `--no-mcp`.
- **What the assistant reads goes to whoever runs the assistant**: program
  names, call times, device names. msgscope never has more of a message than
  its type, so no message content is among it.
- **The answers come from summaries.** A device sends every 10 seconds, so
  an answer can be 10 seconds old. `blocked_now` is the state at the end of
  the device's last batch.
- **Single calls are only there when they were slow.** A device sends a call
  in full when it took 10 ms or more or got no reply, together with the calls
  made inside it. Fast calls are in the counts and averages only. So
  `call_chain` cannot show a chain whose top call was fast.
- **A big chain is cut.** A device sends at most the 64 slowest calls of one
  tree.
- **A web page cannot use it.** A request from a browser page on another
  site is refused with 403. The server looks at the `Origin` header. A page
  passes only from `localhost` or from the server's own IP address.
- **It was tried with one assistant.** That one spoke the newer form of the
  protocol. The older form is tested with `curl` and by the server's own
  tests only.

## For those who write a client

One JSON-RPC 2.0 message per POST, one JSON object back. Never a stream, no
session, and no state between requests. A message may be 64 KB at most. A
list of messages in one POST is refused.

Two forms of the protocol are answered, each request by itself:

| Form | How the server knows it | Methods |
| --- | --- | --- |
| Revision 2026-07-28 | `params._meta` has `io.modelcontextprotocol/protocolVersion` | `server/discover`, `tools/list`, `tools/call` |
| The revisions of 2025: 2025-11-25, 2025-06-18, 2025-03-26 | No version in `_meta` | `initialize`, `notifications/initialized`, `ping`, `tools/list`, `tools/call` |

The `curl` lines above use the second form. It needs no header but
`Content-Type`, and because the server keeps no state, `tools/call` works
without the handshake.

The newer form wants more on every request: the version and
`io.modelcontextprotocol/clientCapabilities` in `_meta`, and three headers
that say the same as the body.

```sh
curl -s http://127.0.0.1:8080/mcp -H 'Content-Type: application/json' \
    -H 'MCP-Protocol-Version: 2026-07-28' -H 'Mcp-Method: tools/call' -H 'Mcp-Name: list_devices' \
    -d '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"list_devices","arguments":{},"_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28","io.modelcontextprotocol/clientCapabilities":{}}}}'
```

The answer is the same, with `"resultType":"complete"` added.

| When | HTTP | JSON-RPC error |
| --- | --- | --- |
| A header is missing or says something else than the body | 400 | -32020 |
| A version the server does not speak | 400 | -32022, with the versions it speaks in `data.supported` |
| The newer form with no `clientCapabilities` | 400 | -32602 |
| A method that does not exist | 404 in the newer form, 200 in the older | -32601 |
| A tool that does not exist | 200 | -32602 |
| A wrong argument, or a device that does not exist | 200 | none: a result with `isError` |
| A message with no `id` (a notification) | 202, no body | |
| `GET` or `DELETE` | 405 | |
| An `Origin` header of another site | 403 | |
| The server was started with `--no-mcp` | 404 | |

A tool's result has the answer twice: as an object in `structuredContent`,
and as the same JSON in `content[0].text`. The list of tools does not change
while the server runs.
