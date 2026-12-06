#!/bin/sh
# Fleet viewer: a device that keeps pushing, so that the page has something to show.
# Runs ON the QNX target, in /tmp, as root. Usage: t14.sh [device name] [seconds] [server work in ms] [seconds per batch]
# With a long work time (1500) a call is blocked at the end of most batches.
S=http://192.168.122.1:8080
cd /tmp
for p in msgscope tracelogger demo_client demo_server; do slay -f $p >/dev/null 2>&1; done
sleep 1
./demo_server --work-ms ${3:-50} </dev/null >/dev/null 2>&1 &
sleep 1
./msgscope --quiet --push $S --push-every ${4:-2} --device ${1:-qemu-1} </dev/null > /dev/null 2> /tmp/t14.err &
M=$!
sleep 2
./demo_client --every-ms 300 </dev/null >/dev/null 2>&1 &
sleep ${2:-60}
kill -INT $M; wait $M; echo "exit code: $?"
cat /tmp/t14.err
for p in demo_client demo_server; do slay -f $p >/dev/null 2>&1; done
echo "left running: $(pidin -F '%n' | grep -c -E 'msgscope|tracelogger')"
