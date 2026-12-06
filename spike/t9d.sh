#!/bin/sh
# Records tests/fixtures/t9d.kev: a shell pipeline, with the send events on.
# Runs ON the QNX target, in /tmp, as root. Needs te_add there.
#
# A shell that runs a pipeline spawns its children. While a child is made, the
# kernel wakes the shell's thread inside its MsgSend and it waits on a mutex;
# the reply comes later. This trace holds that case.
cd /tmp
for p in msgscope tracelogger demo_client demo_server; do slay -f $p >/dev/null 2>&1; done
sleep 1
rm -f /tmp/t9d.kev

tracelogger -c -w -F1 -F2 -F7 -s 3 -f /tmp/t9d.kev &
T=$!
sleep 1
./te_add >/dev/null || echo "te_add FAILED"
echo "files in /proc/boot with nto in the name: $(ls /proc/boot | grep -c nto)"
echo "files in /tmp: $(ls /tmp | wc -l)"
wait $T
ls -l /tmp/t9d.kev | awk '{print $5, $9}'
echo "=== done"
