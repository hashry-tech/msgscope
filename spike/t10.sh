#!/bin/sh
# Call types: msgscope itself asks the kernel for the send events.
# Runs ON the QNX target, in /tmp, as root. Needs msgscope, demo_server and demo_client there.
cd /tmp
quiet() { for p in msgscope tracelogger demo_client demo_server; do slay -f $p >/dev/null 2>&1; done; sleep 1; }
left() { pidin -F '%n' | grep -c -E 'msgscope|tracelogger'; }
quiet
rm -f /tmp/t10*

./demo_server --work-ms 50 >/dev/null &
sleep 1

echo "=== 1: a live run. Do the demo's calls show a type and a result?"
./msgscope --name demo_client > /tmp/t10a.out 2> /tmp/t10a.err &
M=$!
sleep 2
./demo_client --count 5 --every-ms 100
sleep 2
kill -INT $M; wait $M; echo "exit code: $?"
grep -E 'TIME|demo_server' /tmp/t10a.out
cat /tmp/t10a.err
echo "msgscope or tracelogger left running: $(left)"

echo "=== 2: how soon after the start do types show? A run with no filter, 3 s."
./msgscope > /tmp/t10b.out 2> /tmp/t10b.err &
M=$!
sleep 3
kill -INT $M; wait $M
echo "lines: $(tail -n +2 /tmp/t10b.out | wc -l)   with no type: $(tail -n +2 /tmp/t10b.out | awk '{print $4}' | grep -c '^-$')"
echo "first line with a type:"; tail -n +2 /tmp/t10b.out | awk '$4 != "-"' | head -1
echo "first lines of all:"; sed -n '2,4p' /tmp/t10b.out
echo "last line with no type:"; tail -n +2 /tmp/t10b.out | awk '$4 == "-"' | tail -1
cat /tmp/t10b.err

echo "=== 3: --no-types"
./msgscope --name demo_client --no-types > /tmp/t10c.out 2> /tmp/t10c.err &
M=$!
sleep 2
./demo_client --count 3 --every-ms 100 > /dev/null
sleep 2
kill -INT $M; wait $M; echo "exit code: $?"
grep -E 'demo_server' /tmp/t10c.out
echo "lines with a type: $(tail -n +2 /tmp/t10c.out | awk '$4 != "-"' | wc -l)"
cat /tmp/t10c.err

echo "=== 4: JSON"
./msgscope --name demo_client --json > /tmp/t10d.out 2> /tmp/t10d.err &
M=$!
sleep 2
./demo_client --count 2 --every-ms 100 > /dev/null
sleep 2
kill -INT $M; wait $M
grep '"name":"demo_server"' /tmp/t10d.out | sed 's/.*"wait_us"/"wait_us"/'

echo "=== 5: a timeout, live"
quiet
./demo_server --busy-ms 300 >/dev/null &
sleep 1
./msgscope --name demo_client > /tmp/t10e.out 2> /tmp/t10e.err &
M=$!
sleep 2
./demo_client --count 3 --every-ms 100 --timeout-ms 100
sleep 2
kill -INT $M; wait $M
grep -E 'demo_server' /tmp/t10e.out
quiet

echo "=== 6: after msgscope: is the kernel back to normal? A plain tracelogger -F1 for 2 s."
tracelogger -c -w -F1 -F2 -F7 -s 2 -f /tmp/t10f.kev
ls -l /tmp/t10f.kev | awk '{print $5, $9}'
echo "msgscope or tracelogger left running: $(left)"
echo "=== done"
