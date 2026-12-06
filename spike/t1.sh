#!/bin/sh
# Day-one test T1. Runs ON the QNX target, in /tmp, as root.
# Question: does tracelogger stream live through a FIFO, about once a second?
cd /tmp
slay -f tracelogger >/dev/null 2>&1

echo "=== can a FIFO be made?"
rm -f /tmp/t1.fifo /dev/shmem/t1.fifo
mkfifo /tmp/t1.fifo && ls -l /tmp/t1.fifo
mkfifo /dev/shmem/t1.fifo 2>&1 && ls -l /dev/shmem/t1.fifo
rm -f /dev/shmem/t1.fifo

echo "=== T1a: every event class, flush each second"
./fifo_meter /tmp/t1.fifo 6 &
sleep 1
tracelogger -c -D 1 -f /tmp/t1.fifo > /tmp/t1a.out 2>&1 &
sleep 8
slay -f tracelogger; sleep 1
echo "--- tracelogger said:"; cat /tmp/t1a.out

echo "=== T1b: the flags msgscope plans to use (-w -F1 -F2 -F7), quiet system"
./fifo_meter /tmp/t1.fifo 6 &
sleep 1
tracelogger -c -w -D 1 -F1 -F2 -F7 -f /tmp/t1.fifo > /tmp/t1b.out 2>&1 &
sleep 8
slay -f tracelogger; sleep 1
echo "--- tracelogger said:"; cat /tmp/t1b.out

echo "=== T1c: the same flags without -D 1"
./fifo_meter /tmp/t1.fifo 6 &
sleep 1
tracelogger -c -w -F1 -F2 -F7 -f /tmp/t1.fifo > /tmp/t1c.out 2>&1 &
sleep 8
slay -f tracelogger; sleep 1
echo "--- tracelogger said:"; cat /tmp/t1c.out
rm -f /tmp/t1.fifo
pidin -p tracelogger 2>/dev/null | tail -n +2 | head -2
echo "=== done"
