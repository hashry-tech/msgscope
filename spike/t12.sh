#!/bin/sh
# Fleet viewer: msgscope --push from the QNX target to a server on the build machine.
# Runs ON the QNX target, in /tmp, as root. Needs msgscope, demo_server and demo_client there,
# and something that takes POST /ingest at 192.168.122.1:8080 (tests/fake/ingest.py 0.0.0.0 8080).
#
#   t12.sh          parts A to C
#   t12.sh start    start a pushing msgscope and leave it running (for the outage test)
#   t12.sh stop     stop it and print its last lines
S=http://192.168.122.1:8080
cd /tmp
quiet() { for p in msgscope tracelogger demo_client demo_server; do slay -f $p >/dev/null 2>&1; done; sleep 1; }
left() { pidin -F '%n' | grep -c -E 'msgscope|tracelogger'; }

if [ "$1" = "start" ]; then
    # Every job gives up the terminal's input and output, or the ssh call that started this never returns.
    quiet
    ./demo_server --work-ms 50 </dev/null >/dev/null 2>&1 &
    ( while true; do ./demo_client --count 5 --every-ms 200; sleep 1; done ) </dev/null >/dev/null 2>&1 &
    echo $! > /tmp/t12.loop
    ./msgscope --quiet --push $S --push-every 2 --device qemu-outage </dev/null > /tmp/t12d.out 2> /tmp/t12d.err &
    echo "started"
    exit 0
fi
if [ "$1" = "cost" ]; then
    # What does sending cost in message calls? 20 s with no push, then 20 s with a batch every second.
    quiet
    ./msgscope --quiet > /dev/null 2> /tmp/t12f0.err & M=$!
    sleep 20; kill -INT $M; wait $M
    echo "no push, 20 s:           $(grep 'calls shown' /tmp/t12f0.err)"
    ./msgscope --quiet --push $S --push-every 1 --device qemu-cost > /dev/null 2> /tmp/t12f1.err & M=$!
    sleep 20; kill -INT $M; wait $M
    echo "a batch a second, 20 s:  $(grep 'calls shown' /tmp/t12f1.err)   $(grep pushed /tmp/t12f1.err)"
    ./msgscope --quiet --push http://192.168.122.1:8099 --push-every 1 --device qemu-cost > /dev/null 2> /tmp/t12f2.err & M=$!
    sleep 20; kill -INT $M; wait $M
    echo "nothing listens, 20 s:   $(grep 'calls shown' /tmp/t12f2.err)   $(grep pushed /tmp/t12f2.err)"
    exit 0
fi
if [ "$1" = "stop" ]; then
    kill $(cat /tmp/t12.loop) 2>/dev/null
    slay -s SIGINT msgscope >/dev/null 2>&1
    sleep 4
    cat /tmp/t12d.err
    quiet
    echo "left running: $(left)"
    exit 0
fi

quiet
echo "=== A: no --push, 20 s. How many calls does an idle target make?"
./msgscope --quiet > /dev/null 2> /tmp/t12a.err & M=$!
sleep 20; kill -INT $M; wait $M; echo "exit code: $?"
cat /tmp/t12a.err

echo "=== B: --push every 10 s, no --device, 25 s"
./msgscope --quiet --push $S > /dev/null 2> /tmp/t12b.err & M=$!
sleep 25; kill -INT $M; wait $M; echo "exit code: $?"
cat /tmp/t12b.err

echo "=== C: --push every 2 s as qemu-1, with the demo running, and the lines still on the terminal"
./demo_server --work-ms 50 >/dev/null 2>&1 &
sleep 1
./msgscope --name demo_client --push $S --push-every 2 --device qemu-1 > /tmp/t12c.out 2> /tmp/t12c.err & M=$!
sleep 3
./demo_client --count 5 --every-ms 100
sleep 5
kill -INT $M; wait $M; echo "exit code: $?"
grep -E 'TIME|demo_server' /tmp/t12c.out
cat /tmp/t12c.err
quiet

echo "=== D: nothing listens (port 8099), 12 s, then Ctrl+C: how long does the stop take?"
./msgscope --quiet --push http://192.168.122.1:8099 --push-every 2 > /dev/null 2> /tmp/t12e.err & M=$!
sleep 12
T0=$(date +%s); kill -INT $M; wait $M; echo "exit code: $?, stopped in $(( $(date +%s) - T0 )) s"
cat /tmp/t12e.err
echo "left running: $(left)"
echo "=== done"
