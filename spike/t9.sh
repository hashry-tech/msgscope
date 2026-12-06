#!/bin/sh
# Records the traces that hold the send events (tests/fixtures/t9*.kev).
# Runs ON the QNX target, in /tmp, as root. Needs te_add, demo_server and demo_client there.
#
# Each trace is recorded the way msgscope will run: tracelogger with kernel
# calls off (-F1), then the entry and exit of the send calls added by te_add.
# The fourth trace, t9d, is recorded by t9d.sh.
cd /tmp
quiet() { for p in msgscope tracelogger demo_client demo_server; do slay -f $p >/dev/null 2>&1; done; sleep 1; }
quiet
rm -f /tmp/t9*.kev

# rec <name> <seconds>: start the trace, then add the send events one second later
rec() {
    tracelogger -c -w -F1 -F2 -F7 -s $2 -f /tmp/$1.kev &
    T=$!
    sleep 1
    ./te_add >/dev/null || echo "te_add FAILED"
}

echo "=== a: plain calls. The server works 50 ms on each."
./demo_server --work-ms 50 >/dev/null &
sleep 1
rec t9a 4
./demo_client --count 5 --every-ms 100
wait $T
quiet

echo "=== b: a timeout while send-blocked. The server is busy 300 ms before each receive."
./demo_server --busy-ms 300 >/dev/null &
sleep 1
rec t9b 4
./demo_client --count 3 --every-ms 100 --timeout-ms 100
wait $T
quiet

echo "=== c: a timeout while reply-blocked. First a late reply, then a server that never replies."
./demo_server --work-ms 300 >/dev/null &
sleep 1
rec t9c 6
./demo_client --count 2 --every-ms 100 --timeout-ms 100
slay -f demo_server >/dev/null 2>&1
sleep 1
./demo_server --no-reply >/dev/null &
sleep 1
./demo_client --count 1 --timeout-ms 100
wait $T
quiet

ls -l /tmp/t9*.kev | awk '{print $5, $9}'
echo "=== done"
