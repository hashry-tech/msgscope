#!/bin/sh
# Call chains and the deadlock alarm on the QNX target.
# Runs ON the QNX target, in /tmp, as root. Needs msgscope, te_add, demo_server, demo_relay
# and demo_client there.
#
#   t15.sh         records tests/fixtures/t15a.kev (a chain) and t15b.kev (a deadlock)
#   t15.sh live    the same two cases under a live msgscope: --chains, then the alarm
#   t15.sh cost    msgscope under load: calls shown and lost events. When an older build is
#                  there as /tmp/msgscope-old, it runs under the same load first.
#
# The traces are recorded the way msgscope runs: tracelogger with kernel calls off (-F1),
# then the entry and exit of the send calls added by te_add.
cd /tmp
quiet() { for p in msgscope msgscope-old tracelogger demo_client demo_relay demo_server; do slay -f $p >/dev/null 2>&1; done; sleep 1; }
threads() { pidin -F '%n %b' | grep -c "$1 "; }

# The chain: demo_client > demo_relay (works 10 ms) > demo_server (works 50 ms).
chain_up() {
    ./demo_server --work-ms 50 >/dev/null &
    sleep 1
    ./demo_relay --work-ms 10 >/dev/null &
    sleep 1
}
# The deadlock: demo_server calls demo_relay back before it answers. Each has one thread.
deadlock_up() {
    ./demo_server --call-back >/dev/null &
    sleep 1
    ./demo_relay >/dev/null &
    sleep 1
}

if [ "$1" = "live" ]; then
    quiet
    echo "=== live a: msgscope --chains --name demo_, five calls through the relay"
    chain_up
    ./msgscope --chains --name demo_ > /tmp/t15la.out 2> /tmp/t15la.err & M=$!
    sleep 2
    ./demo_client --to relay --count 5 --every-ms 100
    sleep 1
    kill -INT $M; wait $M; echo "exit code: $?"
    cat /tmp/t15la.out /tmp/t15la.err
    quiet

    echo "=== live b: the deadlock in the lines view. demo_server is slain 5 s after the call."
    deadlock_up
    ./msgscope --name demo_ > /tmp/t15lb.out 2> /tmp/t15lb.err & M=$!
    sleep 2
    ./demo_client --to relay --count 1 &
    C=$!
    sleep 5
    slay -f demo_server >/dev/null 2>&1
    wait $C
    sleep 2
    kill -INT $M; wait $M; echo "exit code: $?"
    cat /tmp/t15lb.out /tmp/t15lb.err
    quiet

    # One msgscope at a time: the kernel has one trace, and a second tracelogger is refused.
    for view in --chains --json; do
        echo "=== live c: the same with $view (for --json only the lines that are not calls)"
        deadlock_up
        ./msgscope $view --name demo_ > /tmp/t15lc.out 2> /tmp/t15lc.err & M=$!
        sleep 2
        ./demo_client --to relay --count 1 >/dev/null &
        C=$!
        sleep 5
        slay -f demo_server >/dev/null 2>&1
        wait $C
        sleep 2
        kill -INT $M; wait $M
        if [ "$view" = "--json" ]; then grep '"event"' /tmp/t15lc.out | cut -c1-200
        else grep -v -e 'procnto' -e 'pipe/' /tmp/t15lc.out; fi
        cat /tmp/t15lc.err
        quiet
    done
    echo "left running: $(pidin -F '%n' | grep -c -E 'msgscope|tracelogger|demo_')"
    echo "=== done"
    exit 0
fi

if [ "$1" = "cost" ]; then
    quiet
    ./demo_server >/dev/null &
    sleep 1
    ./demo_relay >/dev/null &
    sleep 1
    # The load: clients that call with no pause, one through the relay and one straight to the server.
    ./demo_client --to relay --every-ms 0 >/dev/null &
    ./demo_client --every-ms 0 >/dev/null &
    sleep 1
    # run15 <label> <program> <flags...>: 15 s of it, then its last line and the CPU time it used.
    # A msgscope that does not stop within 10 s of Ctrl+C is killed, and that is said.
    run15() {
        label=$1; shift
        [ -x "$1" ] || { echo "$label: (no $1 here)"; return; }
        "$@" > /dev/null 2> /tmp/t15cost.err & M=$!
        sleep 15
        cpu=$(ps -p $M -o time= 2>/dev/null | tr -d ' ')
        kill -INT $M
        ( sleep 10; kill -9 $M 2>/dev/null && echo "$label: DID NOT STOP in 10 s" ) & W=$!
        wait $M
        kill $W 2>/dev/null
        echo "$label: $(grep 'calls shown' /tmp/t15cost.err | sed 's/msgscope: //')   cpu $cpu"
        slay -f tracelogger >/dev/null 2>&1
        sleep 1
    }
    for round in 1 2; do
        run15 "the older build, --quiet " ./msgscope-old --quiet
        run15 "this build, --quiet      " ./msgscope --quiet
    done
    run15 "the older build, lines   " ./msgscope-old
    run15 "this build, lines        " ./msgscope
    run15 "this build, --chains     " ./msgscope --chains
    quiet
    echo "=== done"
    exit 0
fi

quiet
rm -f /tmp/t15*.kev

# rec <name> <seconds>: start the trace, then add the send events one second later
rec() {
    tracelogger -c -w -F1 -F2 -F7 -s $2 -f /tmp/$1.kev &
    T=$!
    sleep 1
    ./te_add >/dev/null || echo "te_add FAILED"
}

echo "=== a: a chain. The relay works 10 ms, then the server works 50 ms."
chain_up
rec t15a 4
./demo_client --to relay --count 5 --every-ms 100
wait $T
quiet

echo "=== b: a deadlock. The server calls the relay back. It is slain 5 s after the call."
deadlock_up
echo "threads: demo_server $(threads demo_server), demo_relay $(threads demo_relay)"
rec t15b 9
./demo_client --to relay --count 1 &
C=$!
sleep 5
slay -f demo_server >/dev/null 2>&1
wait $C
wait $T
quiet

ls -l /tmp/t15*.kev | awk '{print $5, $9}'
echo "=== done"
