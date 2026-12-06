#!/bin/sh
# Message-type test. Runs ON the QNX target, in /tmp, as root.
# Can the kernel log only the send calls, and what does that cost next to all kernel calls?
cd /tmp
quiet() { for p in msgscope tracelogger demo_client demo_server; do slay -f $p >/dev/null 2>&1; done; sleep 1; }
quiet
rm -f /tmp/t8*.kev

# the same load for every run: 20 calls of 50 ms each, over about 3 s
load() { ./demo_client --count 20 --every-ms 100 > /dev/null; }
size() { ls -l /tmp/$1.kev | awk '{print $5}'; }

./demo_server --work-ms 50 >/dev/null &
sleep 1

echo "=== a: as msgscope runs today (-F1 -F2 -F7), 6 s"
tracelogger -c -w -F1 -F2 -F7 -s 6 -f /tmp/t8a.kev & sleep 1; load; wait $!
echo "bytes: $(size t8a)"

echo "=== b: with every kernel call (-F2 -F7), 6 s"
tracelogger -c -w -F2 -F7 -s 6 -f /tmp/t8b.kev & sleep 1; load; wait $!
echo "bytes: $(size t8b)"

echo "=== c: as today, plus only the send calls added through TraceEvent(), 6 s"
tracelogger -c -w -F1 -F2 -F7 -s 6 -f /tmp/t8c.kev & T=$!; sleep 1; ./te_add; load; wait $T
echo "bytes: $(size t8c)"

echo "=== d: as today again, with nothing added: is the kernel back to normal?"
tracelogger -c -w -F1 -F2 -F7 -s 6 -f /tmp/t8d.kev & sleep 1; load; wait $!
echo "bytes: $(size t8d)"
quiet

echo "=== e: the cases with no normal reply, send calls added"
tracelogger -c -w -F1 -F2 -F7 -s 9 -f /tmp/t8e.kev & T=$!; sleep 1; ./te_add > /dev/null
./demo_server --busy-ms 300 >/dev/null & sleep 1; echo "  server pid $(pidin -p demo_server | tail -n +2 | head -1 | awk '{print $1}')"
./demo_client --count 3 --every-ms 100 --timeout-ms 100 & echo "  timeout client pid $!"; wait $!
slay -f demo_server >/dev/null 2>&1; sleep 1
./demo_server --no-reply >/dev/null & sleep 1; echo "  server pid $(pidin -p demo_server | tail -n +2 | head -1 | awk '{print $1}')"
./demo_client --count 1 --timeout-ms 100 & echo "  no-reply client pid $!"; wait $!
wait $T
echo "bytes: $(size t8e)"
quiet
echo "=== done"
