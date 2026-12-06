#!/bin/sh
# Day-one test T2, third try. Runs ON the QNX target, in /tmp, as root.
# traceparser_one_event() crashed on a fresh state. Question: does it work
# after the library has parsed the header from a small regular file?
cd /tmp
slay -f tracelogger >/dev/null 2>&1; slay -f tp_live >/dev/null 2>&1

echo "=== recorded file, read by the library itself: totals"
./tp_live /tmp/t3a.kev 0 default 2>&1 | grep -E 'returned|^second' | tail -2
echo "=== the same file, header through a prime file, events fed one by one"
TP_PRIME=/tmp/prime.kev ./tp_live /tmp/t3a.kev 6 feed 2>&1 | grep -v -E '^ +TRACE_|^second 1:'

echo "=== live: FIFO, primed, fed event by event, tracelogger runs for 6 s"
rm -f /tmp/t2.fifo; mkfifo /tmp/t2.fifo
TP_PRIME=/tmp/prime.kev ./tp_live /tmp/t2.fifo 0 feed > /tmp/t2-feed.out 2>&1 &
sleep 1
tracelogger -c -w -D 1 -F1 -F2 -F7 -f /tmp/t2.fifo >/dev/null 2>&1 &
sleep 3
echo "--- output after 3 s of tracing:"; grep -v -E '^ +TRACE_' /tmp/t2-feed.out
sleep 3
slay -f tracelogger; sleep 2
echo "--- output after tracelogger was stopped:"; grep -v -E '^ +TRACE_' /tmp/t2-feed.out
if pidin -p tp_live 2>/dev/null | grep -q tp_live; then echo "!!! tp_live did not exit"; slay -f tp_live; else echo "tp_live exited by itself"; fi
rm -f /tmp/t2.fifo /tmp/prime.kev
echo "=== done"
