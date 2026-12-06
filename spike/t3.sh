#!/bin/sh
# Day-one test T3. Runs ON the QNX target, in /tmp, as root.
# Records short traces of the demo programs, one file per case. The files are
# decoded on the build machine with traceprinter.
cd /tmp
quiet() { slay -f tracelogger >/dev/null 2>&1; slay -f demo_client >/dev/null 2>&1; slay -f demo_server >/dev/null 2>&1; sleep 1; }
spid() { pidin -p demo_server | tail -n +2 | head -1 | awk '{print $1}'; }
quiet
rm -f /tmp/t3*.kev

# record <case> <tracelogger flags> ; then the caller runs the client and calls finish
record() { tracelogger -c -w $2 -f /tmp/$1.kev >/dev/null 2>&1 & sleep 1; }
finish() { sleep 1; slay -f tracelogger; sleep 1; ls -l /tmp/$1.kev | awk '{print "  file:", $5, "bytes"}'; quiet; }

echo "=== t3a: 2 normal calls. Server busy 20 ms, work 50 ms. Planned flags."
./demo_server --busy-ms 20 --work-ms 50 >/dev/null & sleep 1; echo "  server pid $(spid)"
record t3a "-F1 -F2 -F7"
./demo_client --count 2 --every-ms 200 & echo "  client pid $!"; wait $!
finish t3a

echo "=== t3b: the same, with kernel-call events on"
./demo_server --busy-ms 20 --work-ms 50 >/dev/null & sleep 1; echo "  server pid $(spid)"
record t3b "-F2 -F7"
./demo_client --count 2 --every-ms 200 & echo "  client pid $!"; wait $!
finish t3b

echo "=== t3c: timeout while send-blocked. Server busy 300 ms, client timeout 100 ms."
./demo_server --busy-ms 300 >/dev/null & sleep 1; echo "  server pid $(spid)"
record t3c "-F1 -F2 -F7"
./demo_client --count 3 --every-ms 100 --timeout-ms 100 & echo "  client pid $!"; wait $!
finish t3c

echo "=== t3d: timeout while reply-blocked. Server never replies, client timeout 100 ms."
./demo_server --no-reply >/dev/null & sleep 1; echo "  server pid $(spid)"
record t3d "-F1 -F2 -F7"
./demo_client --count 2 --every-ms 100 --timeout-ms 100 & echo "  client pid $!"; wait $!
finish t3d

echo "=== t3e: the client is killed while reply-blocked. Server work 3000 ms."
./demo_server --work-ms 3000 >/dev/null & sleep 1; echo "  server pid $(spid)"
record t3e "-F1 -F2 -F7"
./demo_client --count 1 & C=$!; echo "  client pid $C"; sleep 1; kill -9 $C; sleep 1
finish t3e

echo "=== t3f: the server is killed while the client is reply-blocked. Server work 3000 ms."
./demo_server --work-ms 3000 >/dev/null & sleep 1; S=$(spid); echo "  server pid $S"
record t3f "-F1 -F2 -F7"
./demo_client --count 1 & C=$!; echo "  client pid $C"; sleep 1; kill -9 $S; sleep 1
finish t3f
echo "=== done"
