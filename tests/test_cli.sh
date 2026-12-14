#!/bin/sh
# Tests for the msgscope program itself: flags, exit codes, and
# replaying the recorded traces from the command line.
#
# Run from the top of the repo: make host-test
# Usage: test_cli.sh <path to a msgscope built for this machine>
#
# A live run cannot be tested here: it needs QNX and root. See spike/t7.sh.

M=${1:?usage: test_cli.sh <msgscope>}
T=${TMPDIR:-/tmp}/msgscope-cli.$$
mkdir -p "$T"
pass=0; fail=0

ok()   { pass=$((pass+1)); echo "ok   $1"; }
bad()  { fail=$((fail+1)); echo "FAIL $1"; shift; for l in "$@"; do echo "    $l"; done; }

# run <name> <expected exit code> <args...>: output goes to $T/out and $T/err
run() {
    name=$1; want=$2; shift; shift
    "$M" "$@" > "$T/out" 2> "$T/err"; got=$?
    if [ "$got" = "$want" ]; then return 0; fi
    bad "$name" "exit code $got, expected $want" "stderr: $(head -2 "$T/err")"
    return 1
}
has()   { grep -q -- "$2" "$T/$1"; }                 # has out|err <text>
lines() { wc -l < "$T/out" | tr -d ' '; }

# ---- flags and exit codes
run help 0 --help && { has out 'usage: msgscope' && ok help || bad help "no usage text on stdout"; }
run unknown_flag 2 --bogus && { has err 'unknown flag: --bogus' && has err 'msgscope --help' && ok unknown_flag || bad unknown_flag "$(cat "$T/err")"; }
run flag_without_value 2 --pid && ok flag_without_value
run pid_not_a_number 2 --pid abc && ok pid_not_a_number
run table_and_json 2 --table --json && ok table_and_json

# ---- the table needs a terminal for a live run (edge case: --table with the output piped)
run table_in_a_pipe 2 --table && { has err 'needs a terminal' && ok table_in_a_pipe || bad table_in_a_pipe "$(cat "$T/err")"; }

# ---- a live run needs root. Skipped when the tests themselves run as root.
if [ "$(id -u)" != "0" ]; then
    run live_needs_root 1 && { has err 'must run as root' && [ "$(lines)" = "0" ] && ok live_needs_root || bad live_needs_root "$(cat "$T/err")"; }
else
    echo "skip live_needs_root (running as root)"
fi

# ---- replay: the lines view (edge case: a recorded file is replayed with --read)
if run replay_lines 0 --read tests/fixtures/t3a.kev; then
    n=$(lines)
    demo=$(grep -c 'demo_client/1  *demo_server/1 .* reply$' "$T/out")
    if [ "$n" = "600" ] && [ "$demo" = "2" ] && head -1 "$T/out" | grep -q '^TIME  *CLIENT' && has err '599 calls shown'; then ok replay_lines
    else bad replay_lines "$n lines (expected 600: a header and 599 calls), $demo demo calls (expected 2)" "stderr: $(cat "$T/err")"; fi
fi

# ---- replay: the filters (through the command line)
if run filter_name 0 --read tests/fixtures/t3a.kev --name demo_; then
    other=$(tail -n +2 "$T/out" | grep -v -c 'demo_')
    demo=$(grep -c 'demo_client/1  *demo_server/1 ' "$T/out")
    [ "$other" = "0" ] && [ "$demo" = "2" ] && [ "$(lines)" -lt 200 ] && ok filter_name || bad filter_name "$other lines without demo_, $demo demo calls, $(lines) lines"
fi
if run filter_min 0 --read tests/fixtures/t3a.kev --min-us 40000; then
    demo=$(grep -c 'demo_client/1  *demo_server/1 ' "$T/out")
    fast=$(tail -n +2 "$T/out" | grep -c '[0-9]us  *[a-z]*$')
    [ "$demo" = "2" ] && [ "$fast" = "0" ] && [ "$(lines)" -lt 30 ] && ok filter_min || bad filter_min "$demo demo calls, $fast lines under a millisecond, $(lines) lines"
fi
if run filter_pid 0 --read tests/fixtures/t3a.kev --pid 2441238; then
    other=$(tail -n +2 "$T/out" | grep -v -c 'demo_server')
    [ "$other" = "0" ] && [ "$(lines)" -gt 2 ] && ok filter_pid || bad filter_pid "$other lines without demo_server, $(lines) lines"
fi

# ---- replay: JSON and the table
if run replay_json 0 --read tests/fixtures/t3a.kev --json; then
    notjson=$(grep -v -c '^{"t":".*"result":"[a-z]*","type":.*"error":[^,]*,"id":[0-9]*,"parent":[a-z0-9]*,"root":[0-9]*,"guess":[a-z]*,"handed":[a-z]*}$' "$T/out")
    [ "$(lines)" = "599" ] && [ "$notjson" = "0" ] && ok replay_json || bad replay_json "$(lines) lines, $notjson not shaped like JSON"
fi
if run replay_json_types 0 --read tests/fixtures/t9a.kev --json; then
    notjson=$(grep -v -c '^{"t":".*"result":"[a-z]*","type":.*"error":[^,]*,"id":[0-9]*,"parent":[a-z0-9]*,"root":[0-9]*,"guess":[a-z]*,"handed":[a-z]*}$' "$T/out")
    demo=$(grep -c '"name":"demo_client".*"name":"demo_server".*"type":null,"type_id":512,"ok":true,"status":0,"errno":null,"error":null,"id":[0-9]*,"parent":null,"root":[0-9]*,"guess":false,"handed":false}$' "$T/out")
    writes=$(grep -c '"type":"_IO_WRITE","type_id":258,"ok":true' "$T/out")
    noent=$(grep -c '"ok":false,"status":null,"errno":2,"error":"ENOENT","id":[0-9]*,.*"handed":[a-z]*}$' "$T/out")
    [ "$(lines)" = "467" ] && [ "$notjson" = "0" ] && [ "$demo" = "5" ] && [ "$writes" -gt 0 ] && [ "$noent" = "36" ] && ok replay_json_types ||
        bad replay_json_types "$(lines) lines, $notjson not shaped like JSON, $demo demo calls (expected 5), $writes writes, $noent ENOENT (expected 36)"
fi
if run replay_table 0 --read tests/fixtures/t3a.kev --table; then
    esc=$(printf '\033')
    if head -1 "$T/out" | grep -q '^msgscope  QNX 8.0.0 x86pc  pairs .* calls 599  lost 0  partial 0' && has out '^demo_client  *demo_server  *2 ' && ! grep -q "$esc" "$T/out"; then ok replay_table
    else bad replay_table "$(head -3 "$T/out")"; fi
fi

# ---- replay: the other recorded cases, as a user would see them
run replay_timeout 0 --read tests/fixtures/t3c.kev --name demo_client &&
    { [ "$(grep -c 'demo_client/1  *demo_server  *-  *-  *-  *102.0ms  unblocked$' "$T/out")" = "1" ] && ok replay_timeout || bad replay_timeout "$(grep demo_server "$T/out")"; }
run replay_f4_status 0 --read tests/fixtures/t3d.kev --name demo_client &&
    { [ "$(grep -c 'demo_client/1  *demo_server/1 .* status$' "$T/out")" = "2" ] && ! has out 'unblocked' && ok replay_f4_status || bad replay_f4_status "$(grep demo_server "$T/out")"; }
run replay_f4_late_reply 0 --read tests/fixtures/t3e.kev --name demo_client &&
    { [ "$(grep -c 'demo_client/1  *demo_server/1 .* 300[0-9]\.[0-9]ms  reply$' "$T/out")" = "1" ] && ok replay_f4_late_reply || bad replay_f4_late_reply "$(grep demo_server "$T/out")"; }
run replay_killed_server 0 --read tests/fixtures/t3f.kev --name demo_client &&
    { [ "$(grep -c 'demo_client/1  *demo_server/1 .* -  *1001.8ms  unblocked$' "$T/out")" = "1" ] && ok replay_killed_server || bad replay_killed_server "$(grep demo_server "$T/out")"; }
run replay_with_drops 0 --read tests/fixtures/t4.kev &&
    { has err 'lost events' && ! has err ' 0 lost events' && ok replay_with_drops || bad replay_with_drops "$(cat "$T/err")"; }

# ---- replay: traces recorded with the send events on: TYPE, and RESULT from the exit event
run types_on_replay 0 --read tests/fixtures/t9a.kev --name demo_client &&
    { [ "$(grep -c 'demo_client/1  *demo_server/1  *0x200 .* 5[01]\.[0-9]ms  ok$' "$T/out")" = "5" ] && has out ' write  .* ok$' && head -1 "$T/out" | grep -q 'SERVER  *TYPE  *WAIT' &&
      ok types_on_replay || bad types_on_replay "$(grep demo_server "$T/out")"; }
run replay_types_timeout 0 --read tests/fixtures/t9b.kev --name demo_client &&
    { [ "$(grep -c 'demo_client/1  *demo_server  *0x200  *-  *-  *10[01]\.[0-9]ms  ETIMEDOUT$' "$T/out")" = "1" ] && ! has out 'unblocked' &&
      ok replay_types_timeout || bad replay_types_timeout "$(grep demo_server "$T/out")"; }
run replay_types_late_reply 0 --read tests/fixtures/t9c.kev --name demo_client &&
    { [ "$(grep -c 'demo_client/1  *demo_server/1  *0x200 .* 30[01]\.[0-9]ms  ok$' "$T/out")" = "2" ] &&
      [ "$(grep -c 'demo_client/1  *demo_server/1  *0x200 .* 101\.[0-9]ms  ETIMEDOUT$' "$T/out")" = "1" ] &&
      ok replay_types_late_reply || bad replay_types_late_reply "$(grep demo_server "$T/out")"; }
# A shell that spawns a child is woken inside its MsgSend. That is not the end of the call.
run replay_spawn_f1 0 --read tests/fixtures/t9d.kev &&
    { [ "$(grep -c '^[0-9:.]*  *sh/1  *procnto-smp-instr*/[0-9]*  *proc_spawn .* ok$' "$T/out")" = "8" ] && ! has out 'unblocked$' && has err ' 0 partial' &&
      ok replay_spawn_f1 || bad replay_spawn_f1 "$(grep proc_spawn "$T/out")" "stderr: $(cat "$T/err")"; }

# ---- --no-types: the send events in a file are ignored (edge case)
run no_types_flag 0 --read tests/fixtures/t9a.kev --name demo_client --no-types &&
    { [ "$(grep -c 'demo_client/1  *demo_server/1  *-  .* 5[01]\.[0-9]ms  reply$' "$T/out")" = "5" ] && ! has out '0x200' && ! has out ' ok$' &&
      ok no_types_flag || bad no_types_flag "$(grep demo_server "$T/out")"; }

# ---- replay: the exact lines for the demo programs in each recorded trace
# tests/fixtures/<trace>.expected holds what `msgscope --read <trace>.kev --name demo_` must print.
# How those files were made and checked: tests/fixtures/README.md
differ=""
for trace in t3a t3c t3d t3e t3f t9a t9b t9c t15a t15b; do
    if [ ! -f "tests/fixtures/$trace.expected" ]; then differ="$differ $trace(no .expected file)"; continue; fi
    "$M" --read "tests/fixtures/$trace.kev" --name demo_ > "$T/out" 2> "$T/err" || differ="$differ $trace(exit code)"
    cmp -s "$T/out" "tests/fixtures/$trace.expected" || differ="$differ $trace"
done
[ -z "$differ" ] && ok test_replay_fixtures || bad test_replay_fixtures "the output differs from tests/fixtures/*.expected for:$differ"

# ---- --chains: one tree per top call
# hand-chain.kev and hand-deadlock.kev were made by hand, so that a chain and a deadlock are the
# same on every run. Their .expected files were worked out from the times in the traces, not
# made by msgscope: tests/fixtures/README.md
H=tests/fixtures/hand-chain
run chains_hand_trace 0 --read $H.kev --chains --name demo_ &&
    { cmp -s "$T/out" $H.chains.expected && has err '^msgscope: 10 calls shown, 0 partial' && ok chains_hand_trace ||
      bad chains_hand_trace "the output differs from $H.chains.expected" "$(head -3 "$T/out")" "stderr: $(cat "$T/err")"; }
# edge case: only the inner call matches the filter. The whole tree prints.
run chains_filter_by_name 0 --read $H.kev --chains --name demo_server &&
    { cmp -s "$T/out" $H.chains.expected && ok chains_filter_by_name || bad chains_filter_by_name "$(head -3 "$T/out")"; }
run chains_filter_by_pid 0 --read $H.kev --chains --pid 5003 &&
    { cmp -s "$T/out" $H.chains.expected && ok chains_filter_by_pid || bad chains_filter_by_pid "$(head -3 "$T/out")"; }
# --min-us is held against the top call: 61 ms. The call inside it took 50 ms and still shows.
if run chains_min_us 0 --read $H.kev --chains --min-us 55000; then
    same=no; cmp -s "$T/out" $H.chains.expected && same=yes
    "$M" --read $H.kev --chains --min-us 70000 > "$T/out" 2> "$T/err"
    [ "$same" = "yes" ] && [ "$(lines)" = "1" ] && has err '^msgscope: 0 calls shown' && ok chains_min_us ||
        bad chains_min_us "with 55000 the same as the expected file: $same" "with 70000: $(lines) lines (expected 1, the header)"
fi
# The lines view of the same trace is what it was: one line per call, the inner call first.
run chains_trace_in_lines 0 --read $H.kev --name demo_ &&
    { [ "$(lines)" = "11" ] && [ "$(grep -c '^14:01:4[0-2]\.[05]60  demo_relay/1  *demo_server/1  *0x200  *20us  *50.0ms  *50.0ms  ok$' "$T/out")" = "5" ] &&
      ! has out '>' && ok chains_trace_in_lines || bad chains_trace_in_lines "$(head -3 "$T/out")"; }
# A recorded trace: every call the lines view shows is in a tree, once. t9d holds real chains,
# and procnto is a server msgscope is not sure of.
"$M" --read tests/fixtures/t9d.kev 2> "$T/err" > /dev/null; shown=$(sed -n 's/^msgscope: \([0-9]*\) calls shown.*/\1/p' "$T/err")
if run chains_recorded_trace 0 --read tests/fixtures/t9d.kev --chains; then
    inner=$(grep -c '^   ' "$T/out"); guesses=$(grep -c '^  *? procnto-smp-instr' "$T/out"); most=$(grep -c '% <$' "$T/out")
    if [ -n "$shown" ] && has err "^msgscope: $shown calls shown" && [ "$(lines)" = "$((shown + 1))" ] &&
       [ "$inner" -gt 20 ] && [ "$guesses" -gt 0 ] && [ "$most" -gt 10 ] && ! has out 'DEADLOCK'; then ok chains_recorded_trace
    else bad chains_recorded_trace "$(lines) lines for $shown calls, $inner inner lines, $guesses guesses, $most trees with a mark" "stderr: $(cat "$T/err")"; fi
fi
# The chain as recorded on the target: demo_client > demo_relay (works 10 ms) > demo_server (works 50 ms).
run chains_replay 0 --read tests/fixtures/t15a.kev --chains --name demo_ &&
    { cmp -s "$T/out" tests/fixtures/t15a.chains.expected &&
      [ "$(grep -c '^[0-9:.]*  demo_client/1 > demo_relay/1  *0x200  *6[3-6]\.[0-9]ms  *1[01]\.[0-9]ms  ok  *1[6-8]%$' "$T/out")" = "5" ] &&
      [ "$(grep -c '^  *demo_relay/1 > demo_server/1  *0x200  *5[1-5]\.[0-9]ms  *5[1-5]\.[0-9]ms  ok  *8[2-4]% <$' "$T/out")" = "5" ] &&
      ! grep -q -E '  (late|early|orphan)$' "$T/out" && ok chains_replay ||
      bad chains_replay "the output differs from tests/fixtures/t15a.chains.expected" "$(grep 0x200 "$T/out" | head -4)"; }
run chains_and_table 2 --chains --table && { has err '--chains' && ok chains_and_table || bad chains_and_table "$(cat "$T/err")"; }

# ---- the deadlock alarm, in every view
D=tests/fixtures/hand-deadlock
run deadlock_hand_trace 0 --read $D.kev --name demo_ &&
    { cmp -s "$T/out" $D.expected && has err ', 1 deadlock$' && ok deadlock_hand_trace ||
      bad deadlock_hand_trace "the output differs from $D.expected" "$(head -8 "$T/out")" "stderr: $(cat "$T/err")"; }
run deadlock_in_chains 0 --read $D.kev --chains --name demo_ &&
    { cmp -s "$T/out" $D.chains.expected && ok deadlock_in_chains || bad deadlock_in_chains "$(head -9 "$T/out")"; }
# The alarm is not narrowed by --name: nobody wants to miss a deadlock for a filter.
run deadlock_despite_filter 0 --read $D.kev --name no_such_program &&
    { [ "$(grep -c '^DEADLOCK  3 calls' "$T/out")" = "1" ] && [ "$(grep -c '^DEADLOCK over after 5.1s$' "$T/out")" = "1" ] && [ "$(lines)" = "7" ] &&
      ok deadlock_despite_filter || bad deadlock_despite_filter "$(cat "$T/out")"; }
if run deadlock_json 0 --read $D.kev --json; then
    alarms=$(grep -c '^{"event":"deadlock","t":"14:01:42.000","blocked_us":1497950,"n":3,"calls":\[{"id":1,.*"received":false,"open_us":1497950}\]}$' "$T/out")
    overs=$(grep -c '^{"event":"deadlock_over","t":"14:01:45.600","lasted_us":5097950}$' "$T/out")
    calls=$(grep -v '"event"' "$T/out" | grep -c '^{"t":".*"error":"ESRCH","id":[0-9]*,.*"handed":false}$')
    [ "$alarms" = "1" ] && [ "$overs" = "1" ] && [ "$calls" = "2" ] && [ "$(lines)" = "4" ] && ok deadlock_json ||
        bad deadlock_json "$alarms alarm lines, $overs over lines, $calls call lines, $(lines) lines"
fi
# The table shows a deadlock while it lasts. The first 2631 bytes of the trace end before
# demo_server is killed (tests/fake/hand_trace.py prints that number).
head -c 2631 $D.kev > "$T/on.kev"
if run deadlock_in_table 0 --read "$T/on.kev" --table; then
    line2=$(sed -n 2p "$T/out")
    "$M" --read $D.kev --table > "$T/out2" 2> /dev/null
    [ "$line2" = "DEADLOCK  demo_client/1 > demo_relay/1 > demo_server/1 > demo_relay  (4.9s)" ] && has out '^demo_server  *demo_relay  *0 .* 1 (4898.0ms)$' &&
        ! grep -q DEADLOCK "$T/out2" && ok deadlock_in_table || bad deadlock_in_table "line 2: $line2" "$(cat "$T/out")"
fi
# The deadlock as recorded on the target: demo_server --call-back, slain five seconds after the call.
run deadlock_replay 0 --read tests/fixtures/t15b.kev --name demo_ &&
    { [ "$(grep -c '^DEADLOCK  3 calls can never end by themselves (blocked for 1\.[0-9]s)$' "$T/out")" = "1" ] &&
      has out '^          demo_relay/1 > demo_server/1  received$' &&
      has out '^          demo_server/1 > demo_relay    not received: every thread of demo_relay is stuck$' &&
      [ "$(grep -c '^DEADLOCK' "$T/out")" = "2" ] && has out '^DEADLOCK over after 5\.[0-9]s$' && has err ', 1 deadlock$' &&
      ok deadlock_replay || bad deadlock_replay "$(grep -A4 DEADLOCK "$T/out")" "stderr: $(cat "$T/err")"; }
# In the chains view its three calls are one tree, and the call nobody could take holds all the time.
run deadlock_replay_chains 0 --read tests/fixtures/t15b.kev --chains --name demo_ &&
    { cmp -s "$T/out" tests/fixtures/t15b.chains.expected &&
      has out '^                  demo_server/1 > demo_relay  *0x200  *5009.0ms  *5009.0ms  EL3HLT  *100% <$' &&
      ok deadlock_replay_chains || bad deadlock_replay_chains "$(grep -e 0x200 -e DEADLOCK "$T/out")"; }
run deadlock_quiet 0 --read $D.kev --quiet &&
    { [ "$(lines)" = "0" ] && has err ', 1 deadlock$' && ok deadlock_quiet || bad deadlock_quiet "$(lines) lines on stdout" "stderr: $(cat "$T/err")"; }
# Risk: a false alarm. No recorded trace holds a deadlock, and none may be reported.
alarms=""
for trace in t3a t3c t3d t3e t3f t4 t9a t9b t9c t9d t15a; do
    "$M" --read "tests/fixtures/$trace.kev" > "$T/out" 2> "$T/err"
    if grep -q DEADLOCK "$T/out" || grep -q deadlock "$T/err"; then alarms="$alarms $trace"; fi
done
[ -z "$alarms" ] && ok no_deadlock_in_recorded_traces || bad no_deadlock_in_recorded_traces "a deadlock was reported for:$alarms"

# ---- --push: a replayed trace sends its batches to a fleet server
# tests/fake/ingest.py stands in for the server and keeps every batch it gets.
"$M" --read tests/fixtures/t9a.kev --name demo_client > "$T/plain" 2> /dev/null     # what the terminal shows without --push
if command -v python3 > /dev/null 2>&1; then
    mkdir -p "$T/in"
    python3 tests/fake/ingest.py "$T/port" "$T/in" &
    SRV=$!
    i=0; while [ ! -s "$T/port" ] && [ $i -lt 50 ]; do sleep 0.1; i=$((i+1)); done
    PORT=$(cat "$T/port" 2> /dev/null)
    if run push_replay 0 --read tests/fixtures/t9a.kev --push "http://127.0.0.1:$PORT" --push-every 1 --device replay-a --name demo_client; then
        files=$(ls "$T/in" | wc -l | tr -d ' ')
        calls=$(cat "$T"/in/*.ndjson 2> /dev/null | grep '^{"k":"sum"' | sed 's/.*"n":\([0-9]*\).*/\1/' | awk '{ s += $1 } END { print s + 0 }')
        hellos=$(head -q -n 1 "$T"/in/*.ndjson 2> /dev/null | grep -c '^{"k":"hello","v":1,"device":"replay-a",')
        full=$(cat "$T"/in/*.ndjson 2> /dev/null | grep -c '^{"k":"call".*"name":"demo_client".*"name":"demo_server".*"show_type":"0x200","show_result":"ok"}$')
        # every call of the trace is in a summary row, whatever --name narrows on the terminal;
        # the demo's five calls of 50 ms are sent in full; and the terminal shows what it shows without --push
        if [ "$files" -ge 4 ] && [ "$calls" = "467" ] && [ "$hellos" = "$files" ] && [ "$full" = "5" ] &&
           cmp -s "$T/out" "$T/plain" && has err "pushed $files batches, 0 dropped"; then ok push_replay
        else bad push_replay "$files batches, $calls calls in their summary rows (expected 467), $hellos hello lines, $full demo calls in full (expected 5)" "stderr: $(cat "$T/err")"; fi
    fi
    # A chain goes to the server as a tree: each slow call of the client with the call made inside it.
    rm -f "$T"/in/*.ndjson
    if run push_chain 0 --read tests/fixtures/t15a.kev --push "http://127.0.0.1:$PORT" --push-every 86400 --device replay-c --quiet; then
        tops=$(cat "$T"/in/*.ndjson 2> /dev/null | grep -c '^{"k":"call".*"name":"demo_client".*"name":"demo_relay".*,"id":[0-9]*,"parent":null,"root":[0-9]*,"guess":false,"handed":false,"show_type":"0x200"')
        inner=$(cat "$T"/in/*.ndjson 2> /dev/null | grep -c '^{"k":"call".*"name":"demo_relay".*"name":"demo_server".*,"id":[0-9]*,"parent":[0-9][0-9]*,"root":[0-9]*,"guess":false,')
        [ "$tops" = "5" ] && [ "$inner" = "5" ] && has err 'pushed 1 batches, 0 dropped' && ok push_chain ||
            bad push_chain "$tops top calls and $inner calls inside them in full (expected 5 and 5)" "stderr: $(cat "$T/err")"
    fi
    # A deadlock: its three blocked calls are marked in every batch while it lasts, and in none after.
    rm -f "$T"/in/*.ndjson
    if run push_deadlock 0 --read tests/fixtures/hand-deadlock.kev --push "http://127.0.0.1:$PORT" --push-every 2 --device replay-d --quiet; then
        marked=$(cat "$T"/in/*.ndjson 2> /dev/null | grep -c '^{"k":"open".*,"id":[0-9]*,"parent":[a-z0-9]*,"root":1,"stid":[a-z0-9]*,"deadlock":1}$')
        batches=$(grep -l '"deadlock":1}' "$T"/in/*.ndjson 2> /dev/null | wc -l | tr -d ' ')
        last=$(ls "$T"/in/*.ndjson 2> /dev/null | tail -1)
        [ "$marked" = "6" ] && [ "$batches" = "2" ] && ! grep -q '^{"k":"open"' "$last" && has err ', 1 deadlock$' && ok push_deadlock ||
            bad push_deadlock "$marked marked rows in $batches batches (expected 6 in 2)" "stderr: $(cat "$T/err")"
    fi
    kill $SRV 2> /dev/null; wait $SRV 2> /dev/null
else
    echo "skip push_replay (no python3 for the stand-in server)"
fi

# ---- --push with no server there (edge case): the same output, the batches counted as dropped, and no long wait
start=$(date +%s)
if run push_server_down 0 --read tests/fixtures/t9a.kev --push http://127.0.0.1:9 --push-every 1 --name demo_client; then
    took=$(( $(date +%s) - start ))
    if cmp -s "$T/out" "$T/plain" && has err 'pushed 0 batches, [1-9][0-9]* dropped' && [ "$took" -le 5 ]; then ok push_server_down
    else bad push_server_down "took $took s" "stderr: $(cat "$T/err")"; fi
fi
run push_https 2 --read tests/fixtures/t9a.kev --push https://fleet.example:443 && { has err 'https' && ok push_https || bad push_https "$(cat "$T/err")"; }

# ---- --quiet: no calls on the terminal, the last line still there
run quiet_flag 0 --read tests/fixtures/t3a.kev --quiet &&
    { [ "$(lines)" = "0" ] && has err '599 calls shown' && ok quiet_flag || bad quiet_flag "$(lines) lines on stdout" "stderr: $(cat "$T/err")"; }

# ---- files that cannot be replayed
run missing_file 1 --read tests/fixtures/no-such-file.kev && { has err 'cannot open' && ok missing_file || bad missing_file "$(cat "$T/err")"; }
run not_a_trace 1 --read Makefile && { has err 'not a QNX kernel trace' && ok not_a_trace || bad not_a_trace "$(cat "$T/err")"; }

# ---- a reader that stops early: msgscope ends too, with no error shown
n=$("$M" --read tests/fixtures/t3a.kev 2> "$T/err" | head -3 | wc -l | tr -d ' ')
[ "$n" = "3" ] && ! has err 'rror' && ok reader_stops_early || bad reader_stops_early "$n lines, stderr: $(cat "$T/err")"

# ---- tools/fleet_sim.sh: many replayed devices against one server
# sim <name> <expected exit code> <args...>: runs the script with this msgscope
sim() {
    name=$1; want=$2; shift; shift
    MSGSCOPE="$M" bash tools/fleet_sim.sh "$@" > "$T/out" 2> "$T/err"; got=$?
    if [ "$got" = "$want" ]; then return 0; fi
    bad "$name" "exit code $got, expected $want" "stdout: $(tail -3 "$T/out")" "stderr: $(head -2 "$T/err")"
    return 1
}
if command -v python3 > /dev/null 2>&1 && command -v bash > /dev/null 2>&1 && command -v curl > /dev/null 2>&1; then
    mkdir -p "$T/sim"; rm -f "$T/port"
    python3 tests/fake/ingest.py "$T/port" "$T/sim" &
    SRV=$!
    i=0; while [ ! -s "$T/port" ] && [ $i -lt 50 ]; do sleep 0.1; i=$((i+1)); done
    PORT=$(cat "$T/port" 2> /dev/null)

    # three devices for four seconds: each sends under its own name, again and again,
    # and each replay is a run of its own with the whole trace in one batch
    if sim fleet_sim_plays_devices 0 -n 3 -t 4 -e 1 -p t -s "http://127.0.0.1:$PORT"; then
        files=$(ls "$T/sim" | wc -l | tr -d ' ')
        names=$(head -q -n 1 "$T"/sim/*.ndjson 2> /dev/null | sed 's/.*"device":"\([^"]*\)".*/\1/' | sort | uniq -c |
                awk '{ printf "%s:%s ", $2, ($1 >= 2 ? "again" : "once") }')
        runs=$(head -q -n 1 "$T"/sim/*.ndjson 2> /dev/null | sed 's/.*"run":"\([^"]*\)".*/\1/' | sort -u | wc -l | tr -d ' ')
        first=$(head -q -n 1 "$T"/sim/*.ndjson 2> /dev/null | grep -c '"seq":1,')
        if [ "$names" = "t-001:again t-002:again t-003:again " ] && [ "$runs" = "$files" ] && [ "$first" = "$files" ] &&
           has out "$files batches sent, 0 dropped" && has out '3 of 3 devices'; then ok fleet_sim_plays_devices
        else bad fleet_sim_plays_devices "$files batches, $runs runs, $first first batches, names: $names" "stdout: $(tail -3 "$T/out")"; fi
    fi

    # Review findings. The server still lists the three devices of that run: a run with two
    # counts only its own. And with -t below -e every device still gets its turn.
    sim fleet_sim_counts_its_own_devices 0 -n 2 -t 2 -e 1 -p t -s "http://127.0.0.1:$PORT" &&
        { has out '2 of 2 devices: 2 online' && ok fleet_sim_counts_its_own_devices || bad fleet_sim_counts_its_own_devices "stdout: $(tail -2 "$T/out")"; }
    if sim fleet_sim_shorter_than_one_interval 0 -n 4 -t 2 -p u -s "http://127.0.0.1:$PORT"; then
        names=$(head -q -n 1 "$T"/sim/*.ndjson 2> /dev/null | grep -o '"device":"u-[0-9]*"' | sort -u | wc -l | tr -d ' ')
        if [ "$names" = "4" ] && has out '4 of 4 devices'; then ok fleet_sim_shorter_than_one_interval
        else bad fleet_sim_shorter_than_one_interval "$names of 4 devices sent" "stdout: $(tail -2 "$T/out")"; fi
    fi

    # edge case: the server goes away in the middle. The batches are counted as dropped and the script fails
    rm -f "$T"/sim/*.ndjson
    ( sleep 2; kill $SRV 2> /dev/null ) &
    sim fleet_sim_server_goes_away 1 -n 2 -t 5 -e 1 -p t -s "http://127.0.0.1:$PORT" &&
        { has out 'batches sent, [1-9][0-9]* dropped' && has err 'does not answer' && ok fleet_sim_server_goes_away ||
          bad fleet_sim_server_goes_away "stdout: $(tail -3 "$T/out")" "stderr: $(cat "$T/err")"; }
    wait $SRV 2> /dev/null

    # edge case: no server at the start. It says so at once and plays no device
    start=$(date +%s)
    if sim fleet_sim_no_server 1 -n 3 -t 4 -s http://127.0.0.1:9; then
        took=$(( $(date +%s) - start ))
        if has err 'No fleet server answers at http://127.0.0.1:9' && [ "$took" -le 3 ]; then ok fleet_sim_no_server
        else bad fleet_sim_no_server "took $took s" "stderr: $(cat "$T/err")"; fi
    fi
    sim fleet_sim_bad_flag 2 -n 0 && { has err 'usage: fleet_sim.sh' && ok fleet_sim_bad_flag || bad fleet_sim_bad_flag "$(cat "$T/err")"; }
else
    echo "skip the fleet_sim tests (they need python3, bash and curl)"
fi

rm -rf "$T"
echo "test_cli: $pass pass, $fail fail"
[ "$fail" = "0" ]
