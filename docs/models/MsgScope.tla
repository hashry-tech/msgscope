------------------------------ MODULE MsgScope ------------------------------
(***************************************************************************)
(* msgscope's capture program and terminal viewer, as state                *)
(* machines that run together:                                             *)
(*   - client thread (kernel truth): run -> send -> reply -> run           *)
(*   - tracelogger child : none -> spawned -> up -> exited                 *)
(*   - capture session   : off -> starting -> running -> stopping -> stopped*)
(*   - call (implicit)   : the tracker's entry per client thread:          *)
(*                         none -> sent -> recv -> closed, with a          *)
(*                         "leaving" mark while the end is not yet known   *)
(*                                                                         *)
(* The kernel side is the truth. The tracker only sees the events that     *)
(* reach it through the stream. Each event carries the real call number    *)
(* `n` so the rules can compare what the tracker prints with what          *)
(* happened. The tracker never reads `n` to decide anything.               *)
(*                                                                         *)
(* The kernel actions follow what the day-one test T3 saw on QNX 8.0:      *)
(*   - a reply logs REPLY_MESSAGE, then the client is ready                *)
(*   - a call that ends with no reply logs only "client is ready"          *)
(*   - a timeout or signal on a reply-blocked client, on a channel with    *)
(*     the unblock flag, logs "client is ready", then the client is        *)
(*     reply-blocked again. The call is still open.                        *)
(*                                                                         *)
(* Each tracker and session action copies the guard and effect of the      *)
(* code it stands for. The Fix constants switch on the fixes, so one       *)
(* spec checks the design as first written, the design with the first      *)
(* fixes, and the design as it now stands.                                 *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS FixAbandon,    \* F1: a ready client with an open call ends the call
          FixGap,        \* F2: dropped events clear every open call
          FixStartHang,  \* F3: read a pipe, so a dead tracelogger is seen at once
          FixLeaving     \* F4: "ready" only marks the call as leaving; what comes next decides

Clients  == {"c1", "c2"}
Servers  == {"s1"}
MaxCalls == 2          \* calls each client thread makes
MaxLoss  == 2          \* events the kernel may drop
MaxQ     == 3          \* events the stream holds (a bound of the model)

VARIABLES
  kst,      \* kernel truth: client thread state "run" | "send" | "reply"
  ksrv,     \* kernel truth: the server of the client's current call
  kn,       \* kernel truth: calls the client has started
  pulsed,   \* kernel truth: the current call already got an unblock pulse
  q,        \* trace events in the stream, oldest first
  lost,     \* events dropped so far
  sess,     \* msgscope: "off" | "starting" | "running" | "stopping" | "stopped"
  logger,   \* tracelogger child: "none" | "spawned" | "up" | "exited"
  wopened,  \* tracelogger has started to write the stream
  fifo,     \* the stream exists (a FIFO as first planned, a pipe now)
  stopWhy,  \* history: why msgscope stopped: "-" | "user" | "logger"
  open,     \* tracker: client thread -> its entry               (ms_open)
  lines,    \* history: every call the views were given
  partial,  \* history: a reply arrived with no open call
  gapSeen   \* history: the tracker was told events were dropped

kernel  == <<kst, ksrv, kn, pulsed>>
session == <<sess, logger, wopened, fifo, stopWhy>>
tracker == <<open, lines, partial, gapSeen>>
vars    == <<kst, ksrv, kn, pulsed, q, lost, sess, logger, wopened, fifo, stopWhy, open, lines, partial, gapSeen>>

\* ph: phase.  lv: leaving (a ready event was seen, the end is not known yet).
\* n, lvn, lvwhy, hp are history fields for the rules only.
NoEntry == [ph |-> "none", s |-> "-", n |-> 0, lv |-> FALSE, lvn |-> 0, lvwhy |-> "-", hp |-> FALSE]
Ev(t, c, s, n, why) == [t |-> t, c |-> c, s |-> s, n |-> n, why |-> why]
GapEv == Ev("gap", "-", "-", 0, "-")
Line(c, n, rn, kind, why, hp) == [c |-> c, n |-> n, rn |-> rn, kind |-> kind, why |-> why, hp |-> hp, afterGap |-> gapSeen]

Init ==
  /\ kst = [c \in Clients |-> "run"]
  /\ ksrv = [c \in Clients |-> "-"]
  /\ kn = [c \in Clients |-> 0]
  /\ pulsed = [c \in Clients |-> FALSE]
  /\ q = <<>> /\ lost = 0
  /\ sess = "off" /\ logger = "none" /\ wopened = FALSE /\ fifo = FALSE /\ stopWhy = "-"
  /\ open = [c \in Clients |-> NoEntry]
  /\ lines = {} /\ partial = FALSE /\ gapSeen = FALSE

(* ----------------------------- the kernel (QNX, unchanged) ----------------------------- *)
(* Events reach the stream only while tracelogger writes. Calls made before that are real  *)
(* but unseen: this is msgscope starting while calls are in flight.                        *)
CanEmit(k) == logger = "up" => Len(q) + k <= MaxQ
Emit(es)   == q' = IF logger = "up" THEN q \o es ELSE q

Send(c, s) ==                                \* MsgSend: SND_MESSAGE, the client is send-blocked
  /\ kst[c] = "run" /\ kn[c] < MaxCalls /\ CanEmit(1)
  /\ kst' = [kst EXCEPT ![c] = "send"]
  /\ ksrv' = [ksrv EXCEPT ![c] = s]
  /\ kn' = [kn EXCEPT ![c] = @ + 1]
  /\ pulsed' = [pulsed EXCEPT ![c] = FALSE]
  /\ Emit(<<Ev("smsg", c, s, kn[c] + 1, "-")>>)
  /\ UNCHANGED <<lost, session, tracker>>

Receive(c) ==                                \* MsgReceive: REC_MESSAGE, the client is reply-blocked
  /\ kst[c] = "send" /\ CanEmit(1)
  /\ kst' = [kst EXCEPT ![c] = "reply"]
  /\ Emit(<<Ev("rmsg", c, ksrv[c], kn[c], "-")>>)
  /\ UNCHANGED <<ksrv, kn, pulsed, lost, session, tracker>>

Reply(c) ==                                  \* MsgReply or MsgError: REPLY_MESSAGE, then the client is ready
  /\ kst[c] = "reply" /\ CanEmit(2)
  /\ kst' = [kst EXCEPT ![c] = "run"]
  /\ Emit(<<Ev("reply", c, ksrv[c], kn[c], "-"), Ev("ready", c, ksrv[c], kn[c], "reply")>>)
  /\ UNCHANGED <<ksrv, kn, pulsed, lost, session, tracker>>

Unblock(c) ==                                \* the call ends with no reply: a timeout while send-blocked, or the
  /\ kst[c] \in {"send", "reply"} /\ CanEmit(2)  \* server died. The client is ready, then does something else.
  /\ kst' = [kst EXCEPT ![c] = "run"]
  /\ Emit(<<Ev("ready", c, ksrv[c], kn[c], "unblock"), Ev("other", c, ksrv[c], kn[c], "-")>>)
  /\ UNCHANGED <<ksrv, kn, pulsed, lost, session, tracker>>

PulseUnblock(c) ==                           \* T3: timeout or signal while reply-blocked on an unblock-flag channel.
  /\ kst[c] = "reply" /\ ~pulsed[c] /\ CanEmit(2)  \* The client is ready, pulses the server, and is reply-blocked again.
  /\ pulsed' = [pulsed EXCEPT ![c] = TRUE]
  /\ Emit(<<Ev("ready", c, ksrv[c], kn[c], "pulse"), Ev("reblock", c, ksrv[c], kn[c], "-")>>)
  /\ UNCHANGED <<kst, ksrv, kn, lost, session, tracker>>

Lose(i) ==                                   \* the kernel drops an event and says so (DROPPED, or a jump in buffer numbers)
  /\ i \in 1..Len(q) /\ q[i].t # "gap" /\ lost < MaxLoss
  /\ q' = [q EXCEPT ![i] = GapEv]
  /\ lost' = lost + 1
  /\ UNCHANGED <<kernel, session, tracker>>

(* ----------------------------- tracelogger child ----------------------------- *)
LoggerOpens ==                               \* tracelogger starts to write
  /\ logger = "spawned" /\ fifo
  /\ logger' = "up" /\ wopened' = TRUE
  /\ UNCHANGED <<kernel, q, lost, sess, fifo, stopWhy, tracker>>

LoggerDies ==                                \* "resource busy" at start, killed, or it fails
  /\ logger \in {"spawned", "up"}
  /\ logger' = "exited"
  /\ UNCHANGED <<kernel, q, lost, sess, wopened, fifo, stopWhy, tracker>>

(* ----------------------------- capture session ----------------------------- *)
CanReady       == sess = "starting" /\ wopened                                  \* the stream header arrives
CanConsume     == sess = "running" /\ q # <<>>
CanEof         == sess = "running" /\ logger = "exited" /\ q = <<>>            \* the stream ends
CanStartFailed == FixStartHang /\ sess = "starting" /\ logger = "exited" /\ ~wopened

Start ==                                     \* Root check, then make the stream and start tracelogger
  /\ sess = "off"
  /\ sess' = "starting" /\ fifo' = TRUE /\ logger' = "spawned"
  /\ UNCHANGED <<kernel, q, lost, wopened, stopWhy, tracker>>

Ready ==                                     \* The header is read, decoding starts
  /\ CanReady
  /\ sess' = "running"
  /\ UNCHANGED <<kernel, q, lost, logger, wopened, fifo, stopWhy, tracker>>

Eof ==                                       \* Tracelogger is gone and the stream is empty
  /\ CanEof
  /\ sess' = "stopping" /\ stopWhy' = "logger"
  /\ UNCHANGED <<kernel, q, lost, logger, wopened, fifo, tracker>>

StartFailed ==                               \* fix F3: with a pipe, the read ends when the child is gone
  /\ CanStartFailed
  /\ sess' = "stopping" /\ stopWhy' = "logger"
  /\ UNCHANGED <<kernel, q, lost, logger, wopened, fifo, tracker>>

UserStop ==                                  \* Ctrl+C or SIGTERM
  /\ sess \in {"starting", "running"}
  /\ sess' = "stopping" /\ stopWhy' = "user"
  /\ UNCHANGED <<kernel, q, lost, logger, wopened, fifo, tracker>>

Cleanup ==                                   \* Stop the child, close the stream, restore the terminal
  /\ sess = "stopping"
  /\ sess' = "stopped"
  /\ logger' = IF logger \in {"spawned", "up"} THEN "exited" ELSE logger
  /\ fifo' = FALSE
  /\ q' = <<>>
  /\ open' = [c \in Clients |-> NoEntry]
  /\ UNCHANGED <<kernel, lost, wopened, stopWhy, lines, partial, gapSeen>>

(* ----------------------------- the tracker ----------------------------- *)
Leaving(c)   == FixLeaving /\ open[c].ph # "none" /\ open[c].lv
EndLine(c)   == Line(c, open[c].n, open[c].lvn, "unblocked", open[c].lvwhy, open[c].hp)

Consume ==
  /\ CanConsume
  /\ q' = Tail(q)
  /\ LET e == Head(q) IN
     CASE e.t = "smsg" ->                    \* SND_MESSAGE opens the entry. A leaving call ended with no reply.
            /\ lines' = IF Leaving(e.c) THEN lines \cup {EndLine(e.c)} ELSE lines
            /\ open' = [open EXCEPT ![e.c] = [NoEntry EXCEPT !.ph = "sent", !.s = e.s, !.n = e.n]]
            /\ UNCHANGED <<partial, gapSeen>>
       [] e.t = "rmsg" ->                    \* REC_MESSAGE with the same server and rcvid marks it received
            /\ open' = IF open[e.c].ph = "sent" /\ open[e.c].s = e.s
                       THEN [open EXCEPT ![e.c].ph = "recv"] ELSE open
            /\ UNCHANGED <<lines, partial, gapSeen>>
       [] e.t = "reply" ->                   \* REPLY_MESSAGE or MSG_ERROR closes it; no entry = partial
            IF open[e.c].ph # "none"
            THEN /\ lines' = lines \cup {Line(e.c, open[e.c].n, e.n, "ok", "reply", open[e.c].hp)}
                 /\ open' = [open EXCEPT ![e.c] = NoEntry]
                 /\ UNCHANGED <<partial, gapSeen>>
            ELSE /\ partial' = TRUE
                 /\ UNCHANGED <<open, lines, gapSeen>>
       [] e.t = "ready" ->                   \* The client is ready while its call is open
            IF open[e.c].ph = "none" THEN UNCHANGED <<open, lines, partial, gapSeen>>
            ELSE IF FixLeaving               \* now: only mark it; the next event of this thread decides
            THEN /\ open' = [open EXCEPT ![e.c].lv = TRUE, ![e.c].lvn = e.n, ![e.c].lvwhy = e.why,
                                         ![e.c].hp = (open[e.c].hp \/ e.why = "pulse")]
                 /\ UNCHANGED <<lines, partial, gapSeen>>
            ELSE IF FixAbandon               \* first fix: end the call at once
            THEN /\ lines' = lines \cup {Line(e.c, open[e.c].n, e.n, "unblocked", e.why, open[e.c].hp)}
                 /\ open' = [open EXCEPT ![e.c] = NoEntry]
                 /\ UNCHANGED <<partial, gapSeen>>
            ELSE /\ open' = [open EXCEPT ![e.c].hp = (open[e.c].hp \/ e.why = "pulse")]
                 /\ UNCHANGED <<lines, partial, gapSeen>>
       [] e.t = "reblock" ->                 \* Blocked again with no new send: the same call is still open
            /\ open' = IF Leaving(e.c) THEN [open EXCEPT ![e.c].lv = FALSE] ELSE open
            /\ UNCHANGED <<lines, partial, gapSeen>>
       [] e.t = "other" ->                   \* The thread went on to something else: the call ended with no reply
            IF Leaving(e.c)
            THEN /\ lines' = lines \cup {EndLine(e.c)}
                 /\ open' = [open EXCEPT ![e.c] = NoEntry]
                 /\ UNCHANGED <<partial, gapSeen>>
            ELSE UNCHANGED <<open, lines, partial, gapSeen>>
       [] e.t = "gap" ->                     \* Fix F2: dropped events clear every open entry
            /\ gapSeen' = TRUE
            /\ open' = IF FixGap THEN [c \in Clients |-> NoEntry] ELSE open
            /\ UNCHANGED <<lines, partial>>
  /\ UNCHANGED <<kernel, lost, session>>

Next ==
  \/ \E c \in Clients, s \in Servers : Send(c, s)
  \/ \E c \in Clients : Receive(c) \/ Reply(c) \/ Unblock(c) \/ PulseUnblock(c)
  \/ \E i \in 1..MaxQ : Lose(i)
  \/ LoggerOpens \/ LoggerDies
  \/ Start \/ Ready \/ Eof \/ StartFailed \/ UserStop \/ Cleanup
  \/ Consume

Spec == Init /\ [][Next]_vars

(* ----------------------------- safety: must always hold ----------------------------- *)
TypeOK ==
  /\ kst \in [Clients -> {"run", "send", "reply"}]
  /\ kn \in [Clients -> 0..MaxCalls]
  /\ pulsed \in [Clients -> BOOLEAN]
  /\ Len(q) <= MaxQ /\ lost \in 0..MaxLoss
  /\ sess \in {"off", "starting", "running", "stopping", "stopped"}
  /\ logger \in {"none", "spawned", "up", "exited"}
  /\ \A c \in Clients : open[c].ph \in {"none", "sent", "recv"}

\* Everything written has been read, and nothing more can be missing.
Drained == sess = "running" /\ q = <<>> /\ logger = "up"

\* A printed call starts and ends with the same real call: never one call's start with another's reply.
NoWrongLine == \A l \in lines : l.kind = "ok" => l.n = l.rn

\* A call shown as "unblocked" really ended with no reply.
UnblockedIsReal == \A l \in lines : l.kind = "unblocked" => (l.n = l.rn /\ l.why = "unblock")

\* Once the stream is read, a call the tracker holds open is really open, in the same phase, and not half-ended.
NoStaleOpen == Drained => \A c \in Clients : open[c].ph # "none" =>
                 /\ ~open[c].lv
                 /\ open[c].n = kn[c]
                 /\ \/ open[c].ph = "sent" /\ kst[c] = "send"
                    \/ open[c].ph = "recv" /\ kst[c] = "reply"

\* When tracelogger is gone, msgscope can always move on by itself. It never waits forever.
NoHang == (sess \in {"starting", "running"} /\ logger = "exited") =>
            (CanReady \/ CanConsume \/ CanEof \/ CanStartFailed)

\* After msgscope stops, no tracelogger is left running and the stream is closed.
NoOrphanLogger == sess = "stopped" => (logger \notin {"spawned", "up"} /\ ~fifo)

(* ----------------------------- claims the design makes: must be reachable ----------------------------- *)
(* Checked as invariants that TLC is expected to BREAK. If TLC finds no violation, the claim can never happen. *)
NeverFullLine       == ~\E l \in lines : l.kind = "ok" /\ l.n = l.rn                       \* A finished call gives a line
NeverBlockedShown   == ~(Drained /\ \E c \in Clients : open[c].ph = "recv" /\ kst[c] = "reply" /\ open[c].n = kn[c])  \* "Blocked now" is shown
NeverUnblockedShown == ~\E l \in lines : l.kind = "unblocked" /\ l.why = "unblock"         \* A call with no reply is shown as unblocked
NeverLateReplyShown == ~\E l \in lines : l.kind = "ok" /\ l.n = l.rn /\ l.hp               \* A reply after a timeout pulse is shown as a reply
NeverRecovers       == ~\E l \in lines : l.kind = "ok" /\ l.n = l.rn /\ l.afterGap         \* After dropped events, new calls show again
NeverPartial        == ~partial                                                             \* A reply with no start is counted, not printed
NeverStopsByItself  == ~(sess = "stopped" /\ stopWhy = "logger")                           \* Msgscope stops when tracelogger exits
=============================================================================
