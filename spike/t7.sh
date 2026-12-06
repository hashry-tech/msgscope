#!/bin/sh
# Step 7 check. Runs ON the QNX target, in /tmp, as root. The real msgscope program.
cd /tmp
quiet() { for p in msgscope tracelogger demo_client demo_server; do slay -f $p >/dev/null 2>&1; done; sleep 1; }
left()  { echo "left running: msgscope $(pidin -F '%n' | grep -c msgscope), tracelogger $(pidin -F '%n' | grep -c tracelogger)"; }
quiet
rm -f /tmp/t7*.out /tmp/t7*.err

echo "=== A: as a normal user"
su qnxuser -c '/tmp/msgscope; echo "exit code $?"' 2>&1
left

echo "=== B: live, --name demo_, then Ctrl+C"
./demo_server --busy-ms 20 --work-ms 50 >/dev/null &
sleep 1
./msgscope --name demo_server > /tmp/t7b.out 2> /tmp/t7b.err & P=$!
sleep 2
./demo_client --count 3 --every-ms 300 >/dev/null
sleep 2
left
echo "--- output while it runs:"; grep -E 'TIME|demo_client' /tmp/t7b.out
slay -s SIGINT msgscope; wait $P; echo "exit code after SIGINT: $?"
cat /tmp/t7b.err
left

echo "=== C: live, --min-us 40000: only slow calls"
./msgscope --min-us 40000 > /tmp/t7c.out 2> /tmp/t7c.err & P=$!
sleep 2
./demo_client --count 2 --every-ms 100 >/dev/null
sleep 2
slay -s SIGINT msgscope; wait $P
cat /tmp/t7c.out; cat /tmp/t7c.err
quiet

echo "=== D: the reader stops early: msgscope --json | head -2"
./demo_server --work-ms 5 >/dev/null &
sleep 1
./demo_client --count 400 --every-ms 5 >/dev/null &
./msgscope --json --name demo_client 2> /tmp/t7d.err | head -2 | cut -c1-110
sleep 3
cat /tmp/t7d.err
left
quiet

echo "=== E: another tracelogger is already running"
tracelogger -c -f /dev/null >/dev/null 2>&1 &
sleep 1
./msgscope > /tmp/t7e.out 2> /tmp/t7e.err & P=$!
sleep 3
echo "msgscope still running after 3 s: $(pidin -F '%n' | grep -c msgscope)"
wait $P; echo "exit code: $?"
cat /tmp/t7e.err
quiet

echo "=== F: tracelogger is killed while msgscope runs"
./msgscope --name demo_ > /tmp/t7f.out 2> /tmp/t7f.err & P=$!
sleep 3
slay -f tracelogger
wait $P; echo "exit code: $?"
cat /tmp/t7f.err
left

echo "=== G: --table in a pipe"
./msgscope --table | cat; echo "exit code: $?"
./msgscope --table > /tmp/t7g.out 2> /tmp/t7g.err; echo "exit code: $?"; cat /tmp/t7g.err
left

echo "=== H: replay a file as a normal user: no root, no tracelogger"
chmod 644 /tmp/t3a.kev
su qnxuser -c '/tmp/msgscope --read /tmp/t3a.kev --name demo_client | head -4; /tmp/msgscope --read /tmp/t3a.kev > /dev/null; echo "exit code $?"' 2>&1
left

echo "=== I: msgscope is killed hard"
./msgscope > /dev/null 2>&1 &
sleep 2
left
slay -s SIGKILL msgscope; sleep 3
left
quiet
echo "=== done"
