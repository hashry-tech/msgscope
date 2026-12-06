#!/bin/sh
# Fleet viewer: msgscope on the QNX target pushes to the real msgscope-server.
# Runs ON the QNX target, in /tmp, as root. The server listens at 192.168.122.1:8080.
S=http://192.168.122.1:8080
cd /tmp
for p in msgscope tracelogger demo_client demo_server; do slay -f $p >/dev/null 2>&1; done
sleep 1
./demo_server --work-ms 50 </dev/null >/dev/null 2>&1 &
sleep 1
./msgscope --quiet --push $S --push-every 2 --device ${1:-qemu-1} </dev/null > /dev/null 2> /tmp/t13.err &
M=$!
sleep 3
./demo_client --count 5 --every-ms 100 > /dev/null
./demo_client --count 2 --every-ms 100 --timeout-ms 20 > /dev/null     # two calls with a 20 ms timeout. The server has received them by then, so they still end ok at 51 ms.
sleep ${2:-6}
kill -INT $M; wait $M; echo "exit code: $?"
cat /tmp/t13.err
for p in demo_client demo_server; do slay -f $p >/dev/null 2>&1; done
echo "left running: $(pidin -F '%n' | grep -c -E 'msgscope|tracelogger')"
