#!/bin/sh
# The lines view keeps the thread id when it cuts a long name. Runs ON the QNX target, in /tmp, as root.
# The process manager, procnto-smp-instr, has threads with two-digit ids: "procnto-smp-instr/16"
# is 20 characters, one more than the column holds.
cd /tmp
for p in msgscope tracelogger demo_client demo_server; do slay -f $p >/dev/null 2>&1; done
sleep 1
./msgscope --name procnto > /tmp/t11.out 2> /tmp/t11.err &
M=$!
sleep 3
kill -INT $M; wait $M; echo "exit code: $?"
echo "threads of procnto, as pidin lists them: $(pidin -p 1 -F '%b' | tail -n +2 | tr -s ' \n' ' ')"
echo "SERVER values in msgscope's lines:"
tail -n +2 /tmp/t11.out | cut -c36-54 | sort | uniq -c
echo "lines wider than the header: $(awk 'NR == 1 { w = length($0) - 6 } NR > 1 && index($0, "  ") && length(substr($0, 1, 54)) != 54 { n++ } END { print n + 0 }' /tmp/t11.out)"
sed -n '1,4p' /tmp/t11.out
cat /tmp/t11.err
echo "left running: $(pidin -F '%n' | grep -c -E 'msgscope|tracelogger')"
