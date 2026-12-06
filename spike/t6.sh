#!/bin/sh
# Step 6 check. Runs ON the QNX target, in /tmp, as root. The three views, live.
cd /tmp
quiet() { for p in src_try tracelogger demo_client demo_server; do slay -f $p >/dev/null 2>&1; done; sleep 1; }
quiet
rm -f /tmp/t6*.out /tmp/t6*.err

echo "=== A: the lines view through a pipe"
./demo_server --busy-ms 20 --work-ms 50 >/dev/null &
sleep 1
( ./src_try 2>/tmp/t6a.err | cat > /tmp/t6a.out ) &
sleep 2
echo "client starts at $(date +%T)"
./demo_client --count 3 --every-ms 300 >/dev/null
sleep 2
echo "--- read at $(date +%T), src_try still running. The demo's lines so far:"
head -1 /tmp/t6a.out; grep 'demo_client.*demo_server' /tmp/t6a.out
sleep 4
slay -s SIGINT src_try; sleep 2
echo "--- after 8 s in all:"; cat /tmp/t6a.err
echo "lines printed in all: $(wc -l < /tmp/t6a.out)   of those, calls by cat (the reader of our output): $(grep -c '^[0-9:.]*  cat' /tmp/t6a.out)"
quiet

echo "=== B: JSON lines"
./demo_server --work-ms 50 >/dev/null &
sleep 1
./src_try --json > /tmp/t6b.out 2>/dev/null &
sleep 2
./demo_client --count 2 --every-ms 100 >/dev/null
sleep 3
slay -s SIGINT src_try; sleep 2
echo "lines in all: $(wc -l < /tmp/t6b.out)"
grep demo_client /tmp/t6b.out | grep demo_server
quiet

echo "=== C: the table, with one call held open for 3 s, then nothing running"
./demo_server --work-ms 3000 >/dev/null &
sleep 1
./src_try --table > /tmp/t6c.out 2>/tmp/t6c.err &
sleep 2
./demo_client --count 1 >/dev/null &
sleep 9
slay -f demo_client >/dev/null 2>&1; slay -f demo_server >/dev/null 2>&1
sleep 4
slay -s SIGINT src_try; sleep 2
cat /tmp/t6c.err
quiet
echo "=== done"
