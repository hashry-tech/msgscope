#!/bin/sh
# Day-one tests T1d and T4. Runs ON the QNX target, in /tmp, as root.
cd /tmp
quiet() { slay -f tracelogger >/dev/null 2>&1; slay -f demo_client >/dev/null 2>&1; slay -f demo_server >/dev/null 2>&1; slay -f fifo_meter >/dev/null 2>&1; sleep 1; }
quiet

echo "=== T1d: tracelogger -f - into a pipe (no FIFO file)"
tracelogger -c -w -D 1 -F1 -F2 -F7 -f - 2>/tmp/t1d.err | ./fifo_meter - 5 /tmp/t1d.kev
echo "--- first bytes of the piped stream: $(head -c 20 /tmp/t1d.kev)"
echo "--- tracelogger stderr: $(wc -c < /tmp/t1d.err) bytes"; head -3 /tmp/t1d.err
sleep 2
if pidin -p tracelogger 2>/dev/null | grep -q tracelogger; then echo "tracelogger is STILL RUNNING after its reader exited"; else echo "tracelogger exited after its reader exited"; fi
quiet

echo "=== T4: make the kernel drop events. Every class on, 1 kernel buffer per CPU, a reader that sleeps 400 ms per read, heavy load."
./demo_server >/dev/null &
sleep 1
rm -f /tmp/t4.fifo; mkfifo /tmp/t4.fifo
./fifo_meter /tmp/t4.fifo 8 /tmp/t4.kev 400 > /tmp/t4.meter 2>&1 &
sleep 1
tracelogger -c -w -k 1 -b 2 -f /tmp/t4.fifo > /tmp/t4.tl 2>&1 &
sleep 1
( ./demo_client --count 30000 --every-ms 0 >/dev/null & ./demo_client --count 30000 --every-ms 0 >/dev/null & wait )
sleep 2
slay -f tracelogger; sleep 2
echo "--- reader:"; cat /tmp/t4.meter
echo "--- tracelogger said:"; cat /tmp/t4.tl
ls -l /tmp/t4.kev | awk '{print "--- saved:", $5, "bytes"}'
quiet; rm -f /tmp/t4.fifo
echo "=== done"
