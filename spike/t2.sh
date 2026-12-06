#!/bin/sh
# Day-one test T2. Runs ON the QNX target, in /tmp, as root.
# Question: can QNX's libtraceparser read a FIFO while tracelogger writes to it?
cd /tmp
slay -f tracelogger >/dev/null 2>&1
slay -f tp_live >/dev/null 2>&1
rm -f /tmp/t2.fifo; mkfifo /tmp/t2.fifo

for SORT in default off on; do
  echo "=== T2 with sort $SORT: tp_live on the FIFO, tracelogger runs for 6 s"
  ./tp_live /tmp/t2.fifo 0 $SORT > /tmp/t2-$SORT.out 2>&1 &
  sleep 1
  tracelogger -c -w -D 1 -F1 -F2 -F7 -f /tmp/t2.fifo >/dev/null 2>&1 &
  sleep 3
  echo "--- output after 3 s of tracing:"
  cat /tmp/t2-$SORT.out
  sleep 3
  slay -f tracelogger; sleep 2
  echo "--- output after tracelogger was stopped:"
  cat /tmp/t2-$SORT.out
  if pidin -p tp_live 2>/dev/null | grep -q tp_live; then echo "!!! tp_live did not exit"; slay -f tp_live; else echo "tp_live exited by itself"; fi
done

echo "=== T2 with traceprinter copied to the target"
LD_LIBRARY_PATH=/tmp ./traceprinter -f /tmp/t2.fifo > /tmp/t2-tp.out 2>&1 &
sleep 1
tracelogger -c -w -D 1 -F1 -F2 -F7 -f /tmp/t2.fifo >/dev/null 2>&1 &
for i in 1 2 3 4; do sleep 1; echo "after $i s: $(wc -l < /tmp/t2-tp.out) lines"; done
slay -f tracelogger; sleep 2
echo "after stop: $(wc -l < /tmp/t2-tp.out) lines"; head -5 /tmp/t2-tp.out
slay -f traceprinter >/dev/null 2>&1
rm -f /tmp/t2.fifo
echo "=== done"
