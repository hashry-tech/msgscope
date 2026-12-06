#!/bin/sh
# Step 5 check. Runs ON the QNX target, in /tmp, as root.
# The trace source with the real tracelogger: live calls, one child, clean stop, no hang.
cd /tmp
quiet() { slay -f src_try >/dev/null 2>&1; slay -f tracelogger >/dev/null 2>&1; slay -f demo_client >/dev/null 2>&1; slay -f demo_server >/dev/null 2>&1; sleep 1; }
count() { pidin -p "$1" 2>/dev/null | grep -c "$1"; }
quiet

echo "=== A: live calls, then Ctrl+C"
./demo_server --busy-ms 20 --work-ms 50 >/dev/null &
sleep 1
./src_try > /tmp/t5a.out 2>&1 &
sleep 2
echo "tracelogger processes while it runs: $(pidin -p tracelogger | grep -c 'tracelogger  *[0-9]*r* *[A-Z]')  (threads listed: $(count tracelogger))"
./demo_client --count 4 --every-ms 300 >/dev/null
sleep 2
echo "--- output so far (before the stop):"; cat /tmp/t5a.out
slay -s SIGINT src_try; sleep 2
echo "--- after SIGINT:"; tail -1 /tmp/t5a.out
echo "src_try still running: $(count src_try)   tracelogger still running: $(count tracelogger)"
quiet

echo "=== B: a call that times out, and one that is answered late"
./demo_server --busy-ms 300 >/dev/null &
sleep 1
./src_try > /tmp/t5b.out 2>&1 &
sleep 2
./demo_client --count 3 --every-ms 100 --timeout-ms 100 >/dev/null
slay -f demo_server; sleep 1
./demo_server --work-ms 300 >/dev/null &
sleep 1
./demo_client --count 1 --timeout-ms 100
sleep 2
slay -s SIGINT src_try; sleep 2
cat /tmp/t5b.out
quiet

echo "=== C: another tracelogger is already running (must not hang)"
tracelogger -c -f /dev/null >/dev/null 2>&1 &
sleep 1
./src_try > /tmp/t5c.out 2>&1 &
sleep 4
echo "src_try still running after 4 s: $(count src_try)"
cat /tmp/t5c.out
quiet

echo "=== D: src_try is killed hard"
./src_try > /tmp/t5d.out 2>&1 &
sleep 2
echo "before: tracelogger running: $(count tracelogger)"
slay -s SIGKILL src_try; sleep 3
echo "after kill -9: src_try running: $(count src_try)   tracelogger running: $(count tracelogger)"
quiet
echo "=== done"
