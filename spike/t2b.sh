#!/bin/sh
# Day-one test T2, second try. Runs ON the QNX target, in /tmp, as root.
# traceparser() refuses a FIFO. Question: does it work if we read the FIFO
# ourselves and hand each event to traceparser_one_event()?
cd /tmp
slay -f tracelogger >/dev/null 2>&1; slay -f tp_live >/dev/null 2>&1

echo "=== recorded file, read by the library itself (traceparser)"
./tp_live /tmp/t3a.kev 14 default 2>&1 | grep -v '^second'
echo "=== the same file, read by us and fed event by event (traceparser_one_event)"
./tp_live /tmp/t3a.kev 14 feed 2>&1 | grep -v '^second'

echo "=== live: FIFO, fed event by event, tracelogger runs for 6 s"
rm -f /tmp/t2.fifo; mkfifo /tmp/t2.fifo
./tp_live /tmp/t2.fifo 0 feed > /tmp/t2-feed.out 2>&1 &
sleep 1
tracelogger -c -w -D 1 -F1 -F2 -F7 -f /tmp/t2.fifo >/dev/null 2>&1 &
sleep 3
echo "--- output after 3 s of tracing:"; cat /tmp/t2-feed.out
sleep 3
slay -f tracelogger; sleep 2
echo "--- output after tracelogger was stopped:"; cat /tmp/t2-feed.out
if pidin -p tp_live 2>/dev/null | grep -q tp_live; then echo "!!! tp_live did not exit"; slay -f tp_live; else echo "tp_live exited by itself"; fi
rm -f /tmp/t2.fifo
echo "=== done"
