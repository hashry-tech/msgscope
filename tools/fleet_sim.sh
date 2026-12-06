#!/bin/bash
# A fleet on one machine: many copies of msgscope, each replaying a recorded
# trace again and again under its own device name, against one fleet server.
#
#   tools/fleet_sim.sh [-n DEVICES] [-t SECONDS] [-e SECONDS] [-s URL] [-p PREFIX]
#
# Needs the laptop build of msgscope (make host), a running fleet server
# (build/server/msgscope-server), bash and curl. No QNX.
#
# One replay sends its whole trace as one batch, and is a run of its own. So a
# played device sends like a real one, one batch every few seconds, but the
# same calls each time.

usage() {
    cat >&2 <<'END'
usage: fleet_sim.sh [-n DEVICES] [-t SECONDS] [-e SECONDS] [-s URL] [-p PREFIX]

  -n DEVICES   how many devices to play, 1 to 5000. Without it: 10
  -t SECONDS   how long. Without it: 60
  -e SECONDS   each device sends one batch every so many seconds. Without it: 10
  -s URL       the fleet server. Without it: http://127.0.0.1:8080
  -p PREFIX    the devices are named PREFIX-001, PREFIX-002, ... Without it: sim

  MSGSCOPE     the msgscope to run. Without it: build/host/msgscope
  TRACES       the trace files to replay, in turn. Without it: tests/fixtures/t9*.kev

Ends with 0 when no batch was dropped and the server lists every device.
END
    exit 2
}

ROOT=$(cd "$(dirname "$0")/.." && pwd)
N=10; T=60; EVERY=10; URL=http://127.0.0.1:8080; PREFIX=sim
while getopts "n:t:e:s:p:h" flag; do
    case $flag in
        n) N=$OPTARG ;; t) T=$OPTARG ;; e) EVERY=$OPTARG ;; s) URL=$OPTARG ;; p) PREFIX=$OPTARG ;;
        *) usage ;;
    esac
done
whole() { [[ $1 =~ ^[0-9]{1,6}$ ]] && (( 10#$1 >= 1 )); }
whole "$N" && whole "$T" && whole "$EVERY" && (( 10#$N <= 5000 )) && [[ $PREFIX =~ ^[A-Za-z0-9_.-]+$ ]] || usage
N=$((10#$N)); T=$((10#$T)); EVERY=$((10#$EVERY)); URL=${URL%/}

MSGSCOPE=${MSGSCOPE:-$ROOT/build/host/msgscope}
if [ -n "$TRACES" ]; then
    read -r -a traces <<< "$TRACES"                           # file names, with spaces between them
else
    traces=("$ROOT"/tests/fixtures/t9*.kev)                   # an array: the repo's path may have a space in it
fi
if [ ! -x "$MSGSCOPE" ]; then echo "fleet_sim: there is no $MSGSCOPE. Build it first: make host" >&2; exit 1; fi
for f in "${traces[@]}"; do
    if [ ! -r "$f" ]; then echo "fleet_sim: cannot read the trace $f" >&2; exit 1; fi
done
if ! curl -fsS -m 3 -o /dev/null "$URL/api/devices" 2> /dev/null; then
    echo "fleet_sim: No fleet server answers at $URL. Start one first: build/server/msgscope-server" >&2
    exit 1
fi

TMP=$(mktemp -d "${TMPDIR:-/tmp}/fleet-sim.XXXXXX") || exit 1
mkdir "$TMP/d"
trap 'rm -rf "$TMP"' EXIT
trap 'if [ ! -e "$TMP/stop" ]; then touch "$TMP/stop"; echo "fleet_sim: stopping. Each device ends its replay or its wait first: up to $EVERY s."; fi' INT TERM

# One device: wait for its turn, then replay, sleep, replay, until the time is up.
# What msgscope says at its end goes to the device's own file.
device() {
    sleep "$3"
    [ -e "$TMP/stop" ] && return
    while :; do                                               # every device replays at least once: SECONDS counts whole seconds only
        echo "replay" >> "$TMP/d/$1"
        "$MSGSCOPE" --read "$2" --push "$URL" --device "$1" --push-every 86400 --quiet > /dev/null 2>> "$TMP/d/$1"
        sleep "$EVERY"
        (( SECONDS < T )) && [ ! -e "$TMP/stop" ] || break
    done
}

# Asks the server for its device list. Sets: took (ms), found, online, late, offline, dropped.
# Fails when the server does not answer.
longest=0
look() {
    local body counts
    body=$(curl -fsS -m 10 -w '\n%{time_total}' "$URL/api/devices" 2> /dev/null) || return 1
    took=$(awk -v s="${body##*$'\n'}" 'BEGIN { printf "%d", s * 1000 + 0.5 }')
    (( took > longest )) && longest=$took
    # Only this run's own names count, PREFIX-001 to PREFIX-N: the server may still list
    # devices of an earlier, bigger run.
    counts=$(printf '%s' "${body%$'\n'*}" | tr '{' '\n' | awk -v ours="\"name\":\"$PREFIX-" -v most="$N" '
        (at = index($0, ours)) && match(substr($0, at + length(ours)), /^[0-9]+"/) {
            number = substr($0, at + length(ours), RLENGTH - 1) + 0
            if (number < 1 || number > most) next
            n++
            if (match($0, /"state":"[a-z]+"/)) state[substr($0, RSTART + 9, RLENGTH - 10)]++
            if (match($0, /"dropped_batches":[0-9]+/)) d += substr($0, RSTART + 18, RLENGTH - 18)
        }
        END { printf "%d %d %d %d %d", n, state["online"], state["late"], state["offline"], d }')
    read -r found online late offline dropped <<< "$counts"
}

echo "fleet_sim: $N devices for $T s, each sends one batch every $EVERY s to $URL"
SPREAD=$(( EVERY < T ? EVERY : T ))                           # every device starts before the time is up, also with -t below -e
SECONDS=0
for (( i = 1; i <= N; i++ )); do
    name=$(printf '%s-%03d' "$PREFIX" "$i")
    ms=$(( (i - 1) * SPREAD * 1000 / N ))                     # spread the devices over one interval
    device "$name" "${traces[$(( (i - 1) % ${#traces[@]} ))]}" "$(printf '%d.%03d' $((ms / 1000)) $((ms % 1000)))" &
done

# While they run: a look at the server every 10 seconds.
while (( SECONDS + 10 <= T )) && [ ! -e "$TMP/stop" ]; do
    sleep 10
    if look; then
        printf '%6d s  %d of %d devices in the list: %d online, %d late, %d offline. The list took %d ms\n' \
            "$SECONDS" "$found" "$N" "$online" "$late" "$offline" "$took"
    else
        printf '%6d s  the server does not answer\n' "$SECONDS"
    fi
done
until wait; do :; done

# msgscope's own last line, once per replay: "msgscope: pushed 1 batches, 0 dropped"
read -r replays counted sent lost <<< "$(cat "$TMP"/d/* 2> /dev/null | awk '
    $1 == "replay" { r++ }
    $2 == "pushed" { c++; s += $3; d += $5 }
    END { printf "%d %d %d %d", r, c, s, d }')"
echo "msgscope's own count: $replays replays, $sent batches sent, $lost dropped"
bad=0
(( lost > 0 )) && bad=1
if (( counted != replays )); then
    echo "fleet_sim: $((replays - counted)) replays ended without their count. The last lines of one:" >&2
    grep -L pushed "$TMP"/d/* 2> /dev/null | head -1 | xargs -r tail -3 >&2
    bad=1
fi

if ! look; then
    echo "fleet_sim: the server at $URL does not answer any more." >&2
    exit 1
fi
echo "The server's device list: $found of $N devices: $online online, $late late, $offline offline." \
     "dropped_batches $dropped. It took $took ms, at most $longest ms during the run."
(( found != N || dropped > 0 )) && bad=1
exit $bad
