#!/usr/bin/env python3
"""
Cross-check msgscope against QNX's own traceprinter, with separate code.

  crosscheck.py <trace.kev> <traceprinter output of the same file> <msgscope built for this machine>

traceprinter's text is taken as the truth for what events there are and when.
This script matches sends to replies in its own, simpler way, and compares
every finished call with what `msgscope --read <trace.kev> --json` prints.

It is deliberately not a copy of the tracker:
  - it finds the sender of a SND_MESSAGE from the NEXT thread event on that CPU
    (the sender going send-blocked or reply-blocked). The tracker uses the
    thread that was last logged as running there.
  - it knows nothing of timeouts, pulses, dead threads or exec. It only pairs
    a thread's latest send with the next reply to that thread.

So calls that end with no reply are not compared here.

When the trace holds the entry and the exit of the send calls (KER_CALL and
KER_EXIT of MSG_SENDV and MSG_SENDVNC), the script also compares what kind of
message each call was and what MsgSend returned:
  - the type is the first word traceprinter prints for msg[0] in the KER_CALL
    that comes right before the SND_MESSAGE on the same CPU. traceprinter read
    that word out of the event, not msgscope's decoder.
  - the result is the first KER_EXIT of a send on a CPU where the client is
    the thread last logged as running, after the reply.
"""
import json, re, subprocess, sys

kev, txt, msgscope = sys.argv[1:4]

cps = None
events = []          # (cycles, cpu, class, event, fields)
for line in open(txt, errors='replace'):
    if cps is None:
        m = re.search(r'TRACE_CYCLES_PER_SEC:: *(\d+)', line)
        if m: cps = int(m.group(1))
    m = re.match(r't:0x([0-9a-f]+) CPU:(\d+) (\S+)\s*:(\S*)\s*(.*)', line)
    if m:
        fields = dict(re.findall(r'(\w+):(0x[0-9a-f]+|\d+)', m.group(5)))
        events.append((int(m.group(1), 16), int(m.group(2)), m.group(3), m.group(4), fields))
    elif events and events[-1][2] in ('KER_CALL', 'KER_EXIT'):
        # A kernel-call event goes on over the next lines: "status:0", "ret_val:0x...", and
        # msg[0]:"text" (0x00000102 0x... 0x...). The text may hold anything, a line break too.
        f = events[-1][4]
        m = re.match(r'\s*(status|ret_val):(0x[0-9a-f]+|\d+)\s*$', line)
        if m: f[m.group(1)] = m.group(2)
        m = re.search(r'\(0x([0-9a-f]{8}) 0x[0-9a-f]{8} 0x[0-9a-f]{8}\)\s*$', line)
        if m and events[-1][2] == 'KER_CALL' and 'msg0' not in f: f['msg0'] = '0x' + m.group(1)

def ns(c): return c // cps * 10**9 + c % cps * 10**9 // cps
def num(s): return int(s, 16) if s.startswith('0x') else int(s)
def is_send(ev): return ev.startswith('MSG_SENDV')

open_calls = {}      # (pid, tid) -> call
pending = {}         # cpu -> a SND_MESSAGE whose sender is not known yet
calls = set()
entry = {}           # cpu -> type of the send call just entered there
running = {}         # cpu -> the thread last logged as running there
awaiting = {}        # (pid, tid) -> the finished call whose KER_EXIT has not come yet
ref_type, ref_result = {}, {}     # call -> type id; call -> (ok, errno, status)
own_entries = {}     # thread -> [(cycles, type)]: the send calls it entered while it was the running thread
for c, cpu, cls, ev, f in events:
    if cls == 'THREAD' and ev == 'THRUNNING':
        running[cpu] = (num(f['pid']), num(f['tid']))
    elif cls == 'KER_CALL' and is_send(ev) and 'msg0' in f:
        entry[cpu] = num(f['msg0']) & 0xffff
        if cpu in running: own_entries.setdefault(running[cpu], []).append((c, entry[cpu]))
    elif cls == 'KER_EXIT' and is_send(ev):
        who = running.get(cpu)
        if who in awaiting:
            if 'errno' in f:    ref_result[awaiting.pop(who)] = (False, num(f['errno']), None)
            else:               ref_result[awaiting.pop(who)] = (True, None, num(f.get('status', f.get('ret_val', '0'))))
    if cls == 'COMM' and ev == 'SND_MESSAGE':
        pending[cpu] = dict(t_send=c, spid=num(f['pid']), rcvid=num(f['rcvid']), t_recv=None, mtype=entry.pop(cpu, None))
    elif cls == 'THREAD' and ev in ('THSEND', 'THREPLY') and cpu in pending:
        open_calls[(num(f['pid']), num(f['tid']))] = pending.pop(cpu)       # the sender is this thread
    elif cls == 'COMM' and ev == 'REC_MESSAGE':
        cand = [k for k, v in open_calls.items() if v['spid'] == num(f['pid']) and v['rcvid'] == num(f['rcvid']) and v['t_recv'] is None]
        if cand:
            k = min(cand, key=lambda k: open_calls[k]['t_send'])
            open_calls[k]['t_recv'] = c
    elif cls == 'COMM' and ev in ('REPLY_MESSAGE', 'MSG_ERROR'):
        k = (num(f['pid']), num(f['tid']))
        if k in open_calls:
            v = open_calls.pop(k)
            wait = (ns(v['t_recv']) - ns(v['t_send'])) // 1000 if v['t_recv'] is not None else None
            call = (k[0], k[1], v['spid'], ns(c) // 1000, (ns(c) - ns(v['t_send'])) // 1000, wait,
                    'reply' if ev == 'REPLY_MESSAGE' else 'status')
            calls.add(call)
            if v['mtype'] is not None:
                ref_type[call] = v['mtype']
                awaiting[k] = call           # a call that began with a KER_CALL ends with a KER_EXIT

out = subprocess.run([msgscope, '--read', kev, '--json'], capture_output=True, text=True)
mine, unblocked = set(), 0
my_type, my_result = {}, {}
for line in out.stdout.splitlines():
    j = json.loads(line)
    if 'event' in j:                     # a deadlock alarm, not a call
        continue
    if j['result'] == 'unblocked':
        unblocked += 1
        continue
    call = (j['client']['pid'], j['client']['tid'], j['server']['pid'], j['end_us'], j['total_us'], j['wait_us'], j['result'])
    mine.add(call)
    if j['type_id'] is not None: my_type[call] = j['type_id']
    if j['ok'] is not None:      my_result[call] = (j['ok'], j['errno'], j['status'])

both = calls & mine

# A call only msgscope has is not wrong by that alone: this script's way of finding the sender
# misses a send when the thread is preempted and moved to another CPU before it blocks. So look
# for the call's three events directly, by their exact times: the reply to that client thread,
# a send to that server at (end - total), and a receive with the same rcvid at (send + wait).
def confirmed(call):
    cpid, ctid, spid, end_us, total_us, wait_us, result = call
    want = 'REPLY_MESSAGE' if result == 'reply' else 'MSG_ERROR'
    ends = [c for c, cpu, cls, ev, f in events if cls == 'COMM' and ev == want
            and num(f['pid']) == cpid and num(f['tid']) == ctid and ns(c) // 1000 == end_us]
    for t_end in ends:
        for c, cpu, cls, ev, f in events:
            if cls == 'COMM' and ev == 'SND_MESSAGE' and num(f['pid']) == spid and (ns(t_end) - ns(c)) // 1000 == total_us:
                if wait_us is None: return True
                for c2, cpu2, cls2, ev2, f2 in events:
                    if (cls2 == 'COMM' and ev2 == 'REC_MESSAGE' and num(f2['pid']) == spid
                            and f2['rcvid'] == f['rcvid'] and (ns(c2) - ns(c)) // 1000 == wait_us):
                        return True
    return False

extra = sorted(mine - calls, key=lambda x: x[3])
extra_ok = [x for x in extra if confirmed(x)]
mine_checked = mine - set(extra_ok)
print("%s: traceprinter has %d events" % (kev.split('/')[-1], len(events)))
print("  finished calls, by this script from traceprinter's text: %d" % len(calls))
print("  finished calls, by msgscope:                             %d  (and %d with no reply, not compared)" % (len(mine), unblocked))
print("  the same in both (client, server, end, total, wait, result): %d" % len(both))
only_ref, only_mine = sorted(calls - mine, key=lambda x: x[3]), sorted(mine_checked - calls, key=lambda x: x[3])
if extra_ok:
    print("  only in msgscope, and its send, receive and reply events are in the trace at those exact times: %d" % len(extra_ok))
    for r in extra_ok[:3]:
        print("    client %d/%d -> server %d, end_us %d, total_us %d, wait_us %s, %s" % r)
print("  only in this script: %d   only in msgscope and not found in the trace: %d" % (len(only_ref), len(only_mine)))
for name, rows in (("only in this script", only_ref), ("only in msgscope", only_mine)):
    for r in rows[:6]:
        print("    %s: client %d/%d -> server %d, end_us %d, total_us %d, wait_us %s, %s" % ((name,) + r))
# A type only msgscope has right is not wrong by that alone. This script takes the KER_CALL
# that comes right before the SND_MESSAGE on the same CPU. That is another thread's when the
# client entered MsgSend, lost the CPU before its message was sent (it can even wait on a mutex
# there), and a second thread entered a send on that CPU meanwhile. So look at the client
# thread's own events: the last send call it entered, while it was the running thread, before
# this call's send. Its type decides.
def type_confirmed(call):
    cpid, ctid, spid, end_us, total_us, wait_us, result = call
    sent_us = end_us - total_us
    before = [t for c, t in own_entries.get((cpid, ctid), []) if ns(c) // 1000 <= sent_us]
    return bool(before) and before[-1] == my_type[call]

# What kind of message, and what MsgSend returned: for the calls both sides have.
def compare(what, ref, got, show, confirmed=None):
    seen = [k for k in both if k in ref and k in got]
    differ = [k for k in seen if ref[k] != got[k]]
    cleared = [k for k in differ if confirmed is not None and confirmed(k)]
    wrong = [k for k in differ if k not in cleared]
    only_r = sum(1 for k in both if k in ref and k not in got)
    only_g = sum(1 for k in both if k in got and k not in ref)
    print("  %s: in both for %d calls, the same for %d. Only this script has one: %d. Only msgscope has one: %d."
          % (what, len(seen), len(seen) - len(differ), only_r, only_g))
    if cleared:
        print("    different in %d, and in each the client thread's own entry event says what msgscope says" % len(cleared))
        for k in cleared[:2]:
            print("      client %d/%d -> server %d, end_us %d: this script %s, msgscope %s" % (k[0], k[1], k[2], k[3], show(ref[k]), show(got[k])))
    for k in wrong[:5]:
        print("    DIFFERENT: client %d/%d -> server %d, end_us %d: this script %s, msgscope %s" % (k[0], k[1], k[2], k[3], show(ref[k]), show(got[k])))
    return not wrong

types_ok = results_ok = True
if ref_type or my_type:
    types_ok = compare("message type", ref_type, my_type, lambda t: '0x%x' % t, type_confirmed)
    results_ok = compare("result of MsgSend", ref_result, my_result,
                         lambda r: 'ok, status %s' % r[2] if r[0] else 'errno %s' % r[1])
    typed_no_result = sum(1 for k in mine if k in my_type and k not in my_result)
    print("  calls msgscope shows with a type and no result: %d" % typed_no_result)
    by = {}
    for k, r in my_result.items(): by['ok' if r[0] else 'errno %d' % r[1]] = by.get('ok' if r[0] else 'errno %d' % r[1], 0) + 1
    print("  results in msgscope: " + ', '.join('%s x%d' % kv for kv in sorted(by.items(), key=lambda kv: -kv[1])))
else:
    print("  no send entry or exit events in this trace: types and results not compared")

agree = not only_ref and not only_mine and types_ok and results_ok
print("  " + ("AGREE" if agree else "DIFFER"))
sys.exit(0 if agree else 1)
