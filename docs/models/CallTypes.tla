------------------------------ MODULE CallTypes ------------------------------
(***************************************************************************)
(* msgscope: call types and real results.                                  *)
(*                                                                         *)
(* The kernel can also log the entry and the exit of MsgSend. The entry    *)
(* holds the message type. The exit holds what the call returned. This     *)
(* model checks how the tracker uses them:                                 *)
(*   - a call that began with an entry event waits for its exit event      *)
(*     before it is shown, so the line can carry the real result           *)
(*   - a call with no entry event (types off, an old recorded file, or a   *)
(*     call that began before msgscope switched the events on) is shown    *)
(*     the way msgscope shows calls today                                  *)
(*   - a send that fails before any message is sent is not a call          *)
(*                                                                         *)
(* The kernel side is the truth and follows the traces recorded on QNX     *)
(* 8.0 (docs/day-one-tests.md, docs/message-types-test.md). Each event     *)
(* carries the real call number `n`, so the rules can compare what the     *)
(* tracker shows with what happened. The tracker never reads `n` to        *)
(* decide anything.                                                        *)
(*                                                                         *)
(* TLC found no fault in the design as first written, so there is no Fix   *)
(* constant. One fault was found on a recorded trace instead: while a      *)
(* process is spawned, the kernel wakes the calling thread                 *)
(* inside its MsgSend and it waits on a mutex. This model's kernel does    *)
(* not do that. The tracker rule it led to is in the "other" branch below: *)
(* a call that began with an entry event is not ended by a thread state.   *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

Clients  == {"c1", "c2"}
MaxCalls == 2          \* calls each client thread makes
MaxLoss  == 1          \* events the kernel may drop
MaxQ     == 3          \* events the stream holds (a bound of the model)
Calls    == 1..MaxCalls

VARIABLES
  kst,      \* kernel truth: "run" | "calling" | "send" | "reply" | "ret"
  kn,       \* kernel truth: calls the client has started
  pulsed,   \* kernel truth: the current call already got an unblock pulse
  how,      \* kernel truth: how each call ended: "none" | "reply" | "unblock" | "early"
  typesOn,  \* the kernel logs the entry and exit of MsgSend (msgscope asked for it)
  on,       \* the trace stream is running
  q,        \* trace events in the stream, oldest first
  lost,     \* events dropped so far
  open,     \* tracker: client thread -> its entry
  lines,    \* history: every call the views were given
  partial,  \* history: something was counted as partial
  skipped,  \* history: a send that failed before any message was sent was left out
  gapSeen   \* history: the tracker was told events were dropped

kernel  == <<kst, kn, pulsed, how, typesOn, on>>
tracker == <<open, lines, partial, skipped, gapSeen>>
vars    == <<kst, kn, pulsed, how, typesOn, on, q, lost, open, lines, partial, skipped, gapSeen>>

\* ph: none | calling | sent | recv | answered.   exact: the call began with an entry event.
\* lv: leaving (ready seen, no reply seen).       n, rn, lvn, lvwhy, hp: history for the rules.
NoEntry == [ph |-> "none", n |-> 0, exact |-> FALSE, lv |-> FALSE, lvn |-> 0, lvwhy |-> "-", rn |-> 0, hp |-> FALSE]
Ev(t, c, n, why) == [t |-> t, c |-> c, n |-> n, why |-> why]
GapEv == Ev("gap", "-", 0, "-")

\* kind: "ok" (a reply was seen) | "unblocked" (none was).  code: "none" | "ok" | "err" (from the exit event).
Line(c, o, rn, xn, kind, code, why) ==
  [c |-> c, n |-> o.n, rn |-> rn, xn |-> xn, kind |-> kind, code |-> code, why |-> why, hp |-> o.hp, afterGap |-> gapSeen]

Init ==
  /\ kst = [c \in Clients |-> "run"]
  /\ kn = [c \in Clients |-> 0]
  /\ pulsed = [c \in Clients |-> FALSE]
  /\ how = [c \in Clients |-> [k \in Calls |-> "none"]]
  /\ typesOn = FALSE /\ on = FALSE
  /\ q = <<>> /\ lost = 0
  /\ open = [c \in Clients |-> NoEntry]
  /\ lines = {} /\ partial = FALSE /\ skipped = FALSE /\ gapSeen = FALSE

(* ----------------------------- the kernel (QNX, unchanged) ----------------------------- *)
CanEmit(k) == on => Len(q) + k <= MaxQ
Emit(es)   == q' = IF on THEN q \o es ELSE q
IfTypes(es) == IF typesOn THEN es ELSE <<>>

StartStream ==                               \* msgscope starts; calls already in flight are real but unseen
  /\ ~on /\ on' = TRUE
  /\ UNCHANGED <<kst, kn, pulsed, how, typesOn, q, lost, tracker>>

TurnOn ==                                    \* Msgscope asks the kernel for the entry and exit of MsgSend
  /\ on /\ ~typesOn /\ typesOn' = TRUE
  /\ UNCHANGED <<kst, kn, pulsed, how, on, q, lost, tracker>>

Enter(c) ==                                  \* the thread enters MsgSend: the entry event, with the message type
  /\ kst[c] = "run" /\ kn[c] < MaxCalls /\ CanEmit(1)
  /\ kst' = [kst EXCEPT ![c] = "calling"]
  /\ kn' = [kn EXCEPT ![c] = @ + 1]
  /\ pulsed' = [pulsed EXCEPT ![c] = FALSE]
  /\ Emit(IfTypes(<<Ev("kenter", c, kn[c] + 1, "-")>>))
  /\ UNCHANGED <<how, typesOn, on, lost, tracker>>

FailEarly(c) ==                              \* a bad connection: MsgSend fails before any message is sent
  /\ kst[c] = "calling" /\ CanEmit(1)
  /\ kst' = [kst EXCEPT ![c] = "run"]
  /\ how' = [how EXCEPT ![c][kn[c]] = "early"]
  /\ Emit(IfTypes(<<Ev("kexit", c, kn[c], "err")>>))
  /\ UNCHANGED <<kn, pulsed, typesOn, on, lost, tracker>>

Send(c) ==                                   \* SND_MESSAGE
  /\ kst[c] = "calling" /\ CanEmit(1)
  /\ kst' = [kst EXCEPT ![c] = "send"]
  /\ Emit(<<Ev("smsg", c, kn[c], "-")>>)
  /\ UNCHANGED <<kn, pulsed, how, typesOn, on, lost, tracker>>

Receive(c) ==                                \* REC_MESSAGE
  /\ kst[c] = "send" /\ CanEmit(1)
  /\ kst' = [kst EXCEPT ![c] = "reply"]
  /\ Emit(<<Ev("rmsg", c, kn[c], "-")>>)
  /\ UNCHANGED <<kn, pulsed, how, typesOn, on, lost, tracker>>

Reply(c) ==                                  \* MsgReply or MsgError: REPLY_MESSAGE, then the client is ready
  /\ kst[c] = "reply" /\ CanEmit(2)
  /\ kst' = [kst EXCEPT ![c] = "ret"]
  /\ how' = [how EXCEPT ![c][kn[c]] = "reply"]
  /\ Emit(<<Ev("reply", c, kn[c], "-"), Ev("ready", c, kn[c], "reply")>>)
  /\ UNCHANGED <<kn, pulsed, typesOn, on, lost, tracker>>

Unblock(c) ==                                \* no reply: a timeout while send-blocked, or the server died
  /\ kst[c] \in {"send", "reply"} /\ CanEmit(1)
  /\ kst' = [kst EXCEPT ![c] = "ret"]
  /\ how' = [how EXCEPT ![c][kn[c]] = "unblock"]
  /\ Emit(<<Ev("ready", c, kn[c], "unblock")>>)
  /\ UNCHANGED <<kn, pulsed, typesOn, on, lost, tracker>>

PulseUnblock(c) ==                           \* a timeout while reply-blocked on an unblock-flag channel: still blocked
  /\ kst[c] = "reply" /\ ~pulsed[c] /\ CanEmit(2)
  /\ pulsed' = [pulsed EXCEPT ![c] = TRUE]
  /\ Emit(<<Ev("ready", c, kn[c], "pulse"), Ev("reblock", c, kn[c], "-")>>)
  /\ UNCHANGED <<kst, kn, how, typesOn, on, lost, tracker>>

Return(c) ==                                 \* MsgSend returns: the exit event, then the thread goes on
  /\ kst[c] = "ret" /\ CanEmit(2)
  /\ kst' = [kst EXCEPT ![c] = "run"]
  /\ Emit(IfTypes(<<Ev("kexit", c, kn[c], IF how[c][kn[c]] = "reply" THEN "ok" ELSE "err")>>) \o <<Ev("other", c, kn[c], "-")>>)
  /\ UNCHANGED <<kn, pulsed, how, typesOn, on, lost, tracker>>

Lose(i) ==                                   \* the kernel drops an event and says so
  /\ i \in 1..Len(q) /\ q[i].t # "gap" /\ lost < MaxLoss
  /\ q' = [q EXCEPT ![i] = GapEv]
  /\ lost' = lost + 1
  /\ UNCHANGED <<kernel, tracker>>

(* ----------------------------- the tracker ----------------------------- *)
Blocked(o) == o.ph \in {"sent", "recv"}

\* A new call by this thread starts while an entry is still there: what is shown for the old one.
FlushOld(c) ==
  LET o == open[c] IN
  IF o.ph = "answered" THEN {Line(c, o, o.rn, 0, "ok", "none", "reply")}             \* its exit never came
  ELSE IF Blocked(o) /\ o.lv THEN {Line(c, o, o.lvn, 0, "unblocked", "none", o.lvwhy)}
  ELSE {}

Consume ==
  /\ q # <<>>
  /\ q' = Tail(q)
  /\ LET e == Head(q) IN
     CASE e.t = "kenter" ->                  \* The entry of MsgSend opens the entry; the type is known
            /\ lines' = lines \cup FlushOld(e.c)
            /\ open' = [open EXCEPT ![e.c] = [NoEntry EXCEPT !.ph = "calling", !.n = e.n, !.exact = TRUE]]
            /\ UNCHANGED <<partial, skipped, gapSeen>>
       [] e.t = "smsg" ->                    \* SND_MESSAGE: the call is sent
            IF open[e.c].ph = "calling"
            THEN /\ open' = [open EXCEPT ![e.c].ph = "sent"]
                 /\ UNCHANGED <<lines, partial, skipped, gapSeen>>
            ELSE /\ lines' = lines \cup FlushOld(e.c)                      \* no entry event: as today
                 /\ open' = [open EXCEPT ![e.c] = [NoEntry EXCEPT !.ph = "sent", !.n = e.n]]
                 /\ UNCHANGED <<partial, skipped, gapSeen>>
       [] e.t = "rmsg" ->
            /\ open' = IF open[e.c].ph = "sent" THEN [open EXCEPT ![e.c].ph = "recv"] ELSE open
            /\ UNCHANGED <<lines, partial, skipped, gapSeen>>
       [] e.t = "reply" ->                   \* With an entry event, wait for the exit; without, show it now
            IF Blocked(open[e.c]) /\ open[e.c].exact
            THEN /\ open' = [open EXCEPT ![e.c].ph = "answered", ![e.c].rn = e.n, ![e.c].lv = FALSE]
                 /\ UNCHANGED <<lines, partial, skipped, gapSeen>>
            ELSE IF Blocked(open[e.c])
            THEN /\ lines' = lines \cup {Line(e.c, open[e.c], e.n, 0, "ok", "none", "reply")}
                 /\ open' = [open EXCEPT ![e.c] = NoEntry]
                 /\ UNCHANGED <<partial, skipped, gapSeen>>
            ELSE /\ partial' = TRUE
                 /\ open' = [open EXCEPT ![e.c] = NoEntry]
                 /\ UNCHANGED <<lines, skipped, gapSeen>>
       [] e.t = "ready" ->
            /\ open' = IF Blocked(open[e.c])
                       THEN [open EXCEPT ![e.c].lv = TRUE, ![e.c].lvn = e.n, ![e.c].lvwhy = e.why,
                                         ![e.c].hp = (open[e.c].hp \/ e.why = "pulse")]
                       ELSE open
            /\ UNCHANGED <<lines, partial, skipped, gapSeen>>
       [] e.t = "reblock" ->
            /\ open' = IF Blocked(open[e.c]) /\ open[e.c].lv THEN [open EXCEPT ![e.c].lv = FALSE] ELSE open
            /\ UNCHANGED <<lines, partial, skipped, gapSeen>>
       [] e.t = "kexit" ->                   \* The exit of MsgSend ends the call, with the real result
            LET o == open[e.c] IN
            IF o.ph = "answered"
            THEN /\ lines' = lines \cup {Line(e.c, o, o.rn, e.n, "ok", e.why, "reply")}
                 /\ open' = [open EXCEPT ![e.c] = NoEntry]
                 /\ UNCHANGED <<partial, skipped, gapSeen>>
            ELSE IF Blocked(o) /\ e.why = "err"   \* no reply and MsgSend failed: the call ended here, with this error
            THEN /\ lines' = lines \cup {Line(e.c, o, IF o.lv THEN o.lvn ELSE e.n, e.n, "unblocked", "err",
                                              IF o.lv THEN o.lvwhy ELSE "unblock")}
                 /\ open' = [open EXCEPT ![e.c] = NoEntry]
                 /\ UNCHANGED <<partial, skipped, gapSeen>>
            ELSE IF Blocked(o) /\ o.exact    \* an exit that says "ok" with no reply seen: events are missing
            THEN /\ partial' = TRUE
                 /\ open' = [open EXCEPT ![e.c] = NoEntry]
                 /\ UNCHANGED <<lines, skipped, gapSeen>>
            ELSE IF o.ph = "calling"         \* it failed before any message was sent: not a call
            THEN /\ skipped' = TRUE
                 /\ open' = [open EXCEPT ![e.c] = NoEntry]
                 /\ UNCHANGED <<lines, partial, gapSeen>>
            ELSE UNCHANGED <<open, lines, partial, skipped, gapSeen>>      \* nothing open, or as today: ignore
       [] e.t = "other" ->                   \* the thread went on to something else
            LET o == open[e.c] IN
            IF Blocked(o) /\ o.lv /\ ~o.exact   \* only without an entry event. With one, the exit event is the end.
            THEN /\ lines' = lines \cup {Line(e.c, o, o.lvn, 0, "unblocked", "none", o.lvwhy)}
                 /\ open' = [open EXCEPT ![e.c] = NoEntry]
                 /\ UNCHANGED <<partial, skipped, gapSeen>>
            ELSE IF o.ph = "answered"        \* its exit never came: show it without a code
            THEN /\ lines' = lines \cup {Line(e.c, o, o.rn, 0, "ok", "none", "reply")}
                 /\ open' = [open EXCEPT ![e.c] = NoEntry]
                 /\ UNCHANGED <<partial, skipped, gapSeen>>
            ELSE UNCHANGED <<open, lines, partial, skipped, gapSeen>>
       [] e.t = "gap" ->                     \* dropped events: answered calls are complete and are shown; the rest is cleared
            /\ gapSeen' = TRUE
            /\ lines' = lines \cup {Line(c, open[c], open[c].rn, 0, "ok", "none", "reply") : c \in {x \in Clients : open[x].ph = "answered"}}
            /\ open' = [c \in Clients |-> NoEntry]
            /\ UNCHANGED <<partial, skipped>>
  /\ UNCHANGED <<kernel, lost>>

Next ==
  \/ StartStream \/ TurnOn
  \/ \E c \in Clients : Enter(c) \/ FailEarly(c) \/ Send(c) \/ Receive(c) \/ Reply(c) \/ Unblock(c) \/ PulseUnblock(c) \/ Return(c)
  \/ \E i \in 1..MaxQ : Lose(i)
  \/ Consume

Spec == Init /\ [][Next]_vars

(* ----------------------------- safety: must always hold ----------------------------- *)
TypeOK ==
  /\ kst \in [Clients -> {"run", "calling", "send", "reply", "ret"}]
  /\ kn \in [Clients -> 0..MaxCalls]
  /\ Len(q) <= MaxQ /\ lost \in 0..MaxLoss
  /\ \A c \in Clients : open[c].ph \in {"none", "calling", "sent", "recv", "answered"}

Drained == on /\ q = <<>>

\* A shown reply starts and ends with the same real call, and that call really got a reply.
NoWrongLine == \A l \in lines : l.kind = "ok" => (l.n = l.rn /\ how[l.c][l.n] = "reply")

\* A call shown as ended with no reply really ended with no reply.
UnblockedIsReal == \A l \in lines : l.kind = "unblocked" => how[l.c][l.n] = "unblock"

\* A result code on a line is the code of that same call.
CodeIsRight == \A l \in lines : l.code # "none" =>
                 (l.xn = l.n /\ (l.code = "ok" <=> how[l.c][l.n] = "reply"))

\* A send that failed before any message was sent never shows up as a call.
NeverSentNeverShown == \A l \in lines : how[l.c][l.n] # "early"

\* No call is shown twice.
OneLinePerCall == \A l1, l2 \in lines : (l1.c = l2.c /\ l1.n = l2.n) => l1 = l2

\* Once the stream is read, what the tracker holds open matches the kernel.
NoStaleOpen == Drained => \A c \in Clients : LET o == open[c] IN o.ph # "none" =>
                 /\ o.n = kn[c]
                 /\ \/ o.ph = "calling" /\ kst[c] = "calling"
                    \/ o.ph = "sent" /\ ~o.lv /\ kst[c] = "send"
                    \/ o.ph = "recv" /\ ~o.lv /\ kst[c] = "reply"
                    \/ Blocked(o) /\ o.lv /\ kst[c] = "ret"          \* unblocked, MsgSend has not returned yet
                    \/ o.ph = "answered" /\ kst[c] = "ret"          \* replied, MsgSend has not returned yet

(* ----------------------------- claims the design makes: must be reachable ----------------------------- *)
NeverExactOk          == ~\E l \in lines : l.kind = "ok" /\ l.code = "ok"                 \* A call that worked shows ok
NeverExactError       == ~\E l \in lines : l.kind = "unblocked" /\ l.code = "err"        \* A call with no reply shows its error
NeverLateReplyExact   == ~\E l \in lines : l.code = "ok" /\ l.hp                          \* A reply after a timeout pulse shows ok
NeverFallbackShown    == ~\E l \in lines : l.kind = "ok" /\ l.code = "none"              \* With no exit event, the call is still shown
NeverFallbackUnblock  == ~\E l \in lines : l.kind = "unblocked" /\ l.code = "none"       \* As today when types are off
NeverEarlySkipped     == ~skipped                                                         \* A send that never sent is left out
NeverExactAfterGap    == ~\E l \in lines : l.code = "ok" /\ l.afterGap                    \* after dropped events, exact results come back
=============================================================================
