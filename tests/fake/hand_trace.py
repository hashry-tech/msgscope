#!/usr/bin/env python3
"""Writes the two traces that were made by hand, not recorded.

    python3 tests/fake/hand_trace.py tests/fixtures

    hand-chain.kev     demo_client calls demo_relay, which calls demo_server
                       before it answers. Five times, half a second apart.
    hand-deadlock.kev  The same three programs, but demo_server calls
                       demo_relay back before it answers. Nothing can move.
                       Five seconds later demo_server is killed.

They hold only the events msgscope reads, in the shapes measured on QNX 8.0
(docs/day-one-tests.md, docs/message-types-test.md): one CPU, a clock of one
tick per microsecond. They are for the tests of the chains view and of the
deadlock alarm, which need a chain and a deadlock that are the same on every
run. What they are checked against: tests/fixtures/README.md.
"""
import struct
import sys

HEADER = (
    "TRACE_HEADER_BEGIN::TRACE_DATE::Mon Dec  7 14:01:40 2026TRACE_VER_MAJOR::2TRACE_VER_MINOR::01"
    "TRACE_LITTLE_ENDIAN::TRUETRACE_ENCODING::16 byte eventsTRACE_BOOT_DATE::Mon Dec  7 14:00:00 2026"
    "TRACE_CYCLES_PER_SEC::1000000TRACE_CPU_NUM::1TRACE_SYSNAME::QNXTRACE_NODENAME::by-hand"
    "TRACE_SYS_RELEASE::8.0.0TRACE_MACHINE::by-handTRACE_SYSPAGE_LEN::0TRACE_HEADER_END::"
)

# classes and event numbers, as in src/decoder.c
CONTROL, KER, PR_TH, COMM = 1, 2, 4, 7
TIME = 1
DEAD, RUNNING, READY, SEND, RECEIVE, REPLY_BLOCKED, NANOSLEEP, CREATE = 0, 1, 2, 4, 5, 6, 9, 24
PROC_DESTROY, PROC_NAME = 0x80, 0xC0
SMSG, RMSG, REPLY, ERROR = 0, 2, 0xA, 0xB
SENDV, K_EXIT, K_64 = 11, 0x80, 0x200

CLIENT, RELAY, SERVER, IDLE = 5001, 5002, 5003, 5000
DEMO_TYPE = 0x200          # the demo's own message type
ESRCH = 3                  # what MsgSend returns when the server is gone


class Trace:
    def __init__(self):
        self.out = bytearray(HEADER.encode("ascii"))
        self.event(0, CONTROL, TIME, [0, 0])

    def event(self, t, cls, ev, words):
        """One event at t microseconds. Two data words fit one record; more are sent in parts."""
        words = list(words)
        if len(words) % 2:
            words.append(0)
        for i in range(0, len(words), 2):
            part = 0 if len(words) == 2 else 1 if i == 0 else 3 if i + 2 == len(words) else 2
            self.out += struct.pack("<4I", part << 30 | cls << 10 | ev, t, words[i], words[i + 1])

    def name(self, t, pid, path):
        raw = path.encode("ascii") + b"\0"
        raw += b"\0" * (-len(raw) % 4)
        self.event(t, PR_TH, PROC_NAME, [1, pid] + list(struct.unpack("<%dI" % (len(raw) // 4), raw)))

    def state(self, t, state, pid, tid=1):
        self.event(t, PR_TH, state, [pid, tid])

    def enter(self, t):                       # the running thread enters MsgSend
        self.event(t, KER, SENDV | K_64, [3, 1, 0, 1, 0, DEMO_TYPE, 0, 0])

    def left_ok(self, t):                     # MsgSend returned 0 in the running thread
        self.event(t, KER, SENDV | K_EXIT | K_64, [0, 0])

    def left_error(self, t, errno):           # MsgSend returned -1
        self.event(t, KER, SENDV | K_EXIT, [0xFFFFFFFF, errno])

    def send(self, t, rcvid, server):
        self.event(t, COMM, SMSG, [rcvid, server])

    def receive(self, t, rcvid, server):
        self.event(t, COMM, RMSG, [rcvid, server])

    def reply(self, t, client, tid=1):
        self.event(t, COMM, REPLY, [tid, client])

    def error(self, t, client, tid=1):
        self.event(t, COMM, ERROR, [tid, client])

    def start(self, t, with_idle):
        """The programs exist, and the two servers wait for a message."""
        programs = [(CLIENT, "./demo_client"), (RELAY, "./demo_relay"), (SERVER, "./demo_server")]
        if with_idle:
            programs.append((IDLE, "./ticker"))
        for i, (pid, path) in enumerate(programs):          # events are in time order, as on one CPU
            self.name(t + i, pid, path)
        for i, (pid, path) in enumerate(programs):
            self.state(t + 10 + i, CREATE, pid)
        self.state(t + 20, RECEIVE, RELAY)
        self.state(t + 21, RECEIVE, SERVER)
        self.state(t + 22, NANOSLEEP, CLIENT)
        if with_idle:
            self.state(t + 23, NANOSLEEP, IDLE)

    def call(self, t, client, server, rcvid):
        """client sends to server, which receives. Ends with the server thread running."""
        self.state(t, RUNNING, client)
        self.enter(t + 5)
        self.send(t + 10, rcvid, server)
        self.state(t + 12, REPLY_BLOCKED, client)
        self.state(t + 20, RUNNING, server)
        self.receive(t + 30, rcvid, server)


def chain():
    tr = Trace()
    tr.start(100_000_000, with_idle=False)
    for i in range(5):
        b = 100_500_000 + i * 500_000
        tr.call(b, CLIENT, RELAY, 0x10 + i)
        # the relay works for 10 ms, then calls the server and waits
        tr.enter(b + 10_025)
        tr.send(b + 10_030, 0x20 + i, SERVER)
        tr.state(b + 10_032, REPLY_BLOCKED, RELAY)
        tr.state(b + 10_040, RUNNING, SERVER)
        tr.receive(b + 10_050, 0x20 + i, SERVER)
        # the server works for 50 ms and answers
        tr.reply(b + 60_050, RELAY)
        tr.state(b + 60_052, READY, RELAY)
        tr.state(b + 60_060, RECEIVE, SERVER)
        tr.state(b + 60_070, RUNNING, RELAY)
        tr.left_ok(b + 60_075)
        # the relay works for 1 ms more and answers its own client
        tr.reply(b + 61_070, CLIENT)
        tr.state(b + 61_072, READY, CLIENT)
        tr.state(b + 61_080, RECEIVE, RELAY)
        tr.state(b + 61_090, RUNNING, CLIENT)
        tr.left_ok(b + 61_095)
        tr.state(b + 61_100, NANOSLEEP, CLIENT)
    return tr.out


def deadlock():
    tr = Trace()
    tr.start(100_000_000, with_idle=True)
    b = 100_500_000
    tr.call(b, CLIENT, RELAY, 0x10)
    # after 1 ms the relay calls the server and waits
    tr.enter(b + 1_025)
    tr.send(b + 1_030, 0x20, SERVER)
    tr.state(b + 1_032, REPLY_BLOCKED, RELAY)
    tr.state(b + 1_040, RUNNING, SERVER)
    tr.receive(b + 1_050, 0x20, SERVER)
    # after 1 ms more the server calls the relay back. The relay's one thread
    # waits for this very server, so nobody receives: all three are stuck.
    tr.enter(b + 2_045)
    tr.send(b + 2_050, 0x30, RELAY)
    tr.state(b + 2_052, SEND, SERVER)

    def ticks(first, last):                   # the system goes on: another thread runs ten times a second
        for k in range(first, last + 1):
            tr.state(b + k * 100_000, RUNNING, IDLE)
            tr.state(b + k * 100_000 + 20, NANOSLEEP, IDLE)

    ticks(1, 49)
    still_on = len(tr.out)                    # up to here the deadlock is on

    # five seconds in, the server is killed
    k = b + 5_000_000
    tr.state(k + 100, DEAD, SERVER)
    tr.state(k + 300, READY, RELAY)
    tr.state(k + 400, RUNNING, RELAY)
    tr.left_error(k + 405, ESRCH)
    # the relay tells its client that it failed
    tr.error(k + 500, CLIENT)
    tr.state(k + 502, READY, CLIENT)
    tr.state(k + 510, RECEIVE, RELAY)
    tr.state(k + 520, RUNNING, CLIENT)
    tr.left_error(k + 525, ESRCH)
    tr.state(k + 530, NANOSLEEP, CLIENT)
    # the dead server's process goes last, as in the recorded trace t3f
    tr.event(k + 600, PR_TH, PROC_DESTROY, [1, SERVER])
    ticks(51, 60)
    return tr.out, still_on


def main():
    if len(sys.argv) != 2:
        sys.exit("usage: hand_trace.py <folder to write into>")
    folder = sys.argv[1]
    with open(folder + "/hand-chain.kev", "wb") as f:
        f.write(chain())
    data, still_on = deadlock()
    with open(folder + "/hand-deadlock.kev", "wb") as f:
        f.write(data)
    print("hand-chain.kev and hand-deadlock.kev written to " + folder)
    print("the first %d bytes of hand-deadlock.kev end while the deadlock is on" % still_on)


if __name__ == "__main__":
    main()
