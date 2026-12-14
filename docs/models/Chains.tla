------------------------------- MODULE Chains -------------------------------
(***************************************************************************)
(* msgscope: call chains and the deadlock alarm.                           *)
(*                                                                         *)
(* A server thread that holds a client's message may send a message of     *)
(* its own before it replies. msgscope links that new call to the one the  *)
(* thread holds: a chain. This model checks three things.                  *)
(*                                                                         *)
(*   1. The link. When is "this call was made inside that call" right,     *)
(*      and when must it be marked as a guess?                             *)
(*   2. The chains view. Calls are kept until their top call ends. Is      *)
(*      every finished call printed, and printed once, also after the      *)
(*      kernel dropped events?                                             *)
(*   3. The deadlock alarm. Does it only fire when no thread it names can  *)
(*      go on?                                                             *)
(*                                                                         *)
(* The kernel side is the truth. Each call remembers which message its     *)
(* thread was really working on (`for`), and which thread really has to    *)
(* answer it (`owner`). The tracker never reads those two. It sees what    *)
(* the trace shows: who sent, which thread received, which thread replied. *)
(*                                                                         *)
(* A server may pass a message from the thread that received it to         *)
(* another thread of the same process (HandOff). The trace does not show   *)
(* that. It only shows, later, that another thread replied.                *)
(*                                                                         *)
(* Two constants switch on the fixes TLC's findings led to:                *)
(*   FixKnown         F1: msgscope remembers which servers do not work     *)
(*                    "one message per thread" and marks their links as    *)
(*                    guesses                                              *)
(*   FixWholeProcess  F2: the alarm needs every thread of a server to be   *)
(*                    stuck                                                *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS FixKnown, FixWholeProcess

Threads == {"c", "s1", "s2", "b"}            \* a client, a server with two threads, a backend with one
Proc    == [t \in Threads |-> CASE t = "c" -> "C" [] t \in {"s1", "s2"} -> "S" [] OTHER -> "B"]
Targets == [t \in Threads |-> CASE t = "c" -> {"S"} [] t \in {"s1", "s2"} -> {"B"} [] OTHER -> {"S"}]
ThreadsOf(p) == {t \in Threads : Proc[t] = p}
None == "-"

\* Each thread makes at most one call, so a call is named by its thread.
VARIABLES
  call,         \* truth: thread -> its call: ph, to, by (who received), owner (who must answer), for, rs
  nrecv,        \* truth: receives so far, to tell which message a thread took last
  work,         \* truth: the message each thread is working on, or None
  handsOn,      \* truth, history: processes that passed a message to another thread
  multi,        \* truth, history: processes where one thread had two messages at once
  seenForeign,  \* history: processes msgscope saw answer from a thread that did not receive
  fdone,        \* history: calls msgscope saw answered by another thread than the receiver
  topen,        \* tracker: the calls it holds open
  links,        \* tracker: child call -> the call it was made inside
  known,        \* tracker: processes it knows do not work one message per thread
  kept,         \* chains view: finished calls that wait for their top call
  prints,       \* history: how often each call was printed
  how,          \* history: how each call was printed: no, tree, late, orphan
  done,         \* history: calls the tracker handed out as finished
  gapped        \* the kernel dropped events once

vars == <<call, nrecv, work, handsOn, multi, seenForeign, fdone, topen, links, known, kept, prints, how, done, gapped>>

NoCall == [ph |-> "none", to |-> None, by |-> None, owner |-> None, for |-> None, rs |-> 0]

Blocked(t) == call[t].ph \in {"sent", "recv"}
Owned(t)   == {m \in Threads : call[m].ph = "recv" /\ call[m].owner = t}      \* truth: what t has to answer
Holders(t) == {m \in topen : call[m].ph = "recv" /\ call[m].by = t}           \* tracker: what it thinks t holds
Newest(S)  == CHOOSE m \in S : \A k \in S : call[k].rs <= call[m].rs
LinkOf(t)  == {l \in links : l.child = t}
RootOf(t)  == IF LinkOf(t) = {} THEN t ELSE (CHOOSE l \in LinkOf(t) : TRUE).root
OtherWork(t, m) == IF Owned(t) \ {m} = {} THEN None ELSE CHOOSE k \in Owned(t) \ {m} : TRUE

Init ==
  /\ call = [t \in Threads |-> NoCall]
  /\ nrecv = 0
  /\ work = [t \in Threads |-> None]
  /\ handsOn = {} /\ multi = {} /\ seenForeign = {} /\ fdone = {}
  /\ topen = {} /\ links = {} /\ known = {}
  /\ kept = {}
  /\ prints = [t \in Threads |-> 0]
  /\ how = [t \in Threads |-> "no"]
  /\ done = {}
  /\ gapped = FALSE

(* ------------------------------ the kernel, and what the tracker does with each event ------------------------------ *)

\* Thread t sends to process p. The tracker gives the call an id and looks for the call t holds.
Send(t, p) ==
  /\ call[t].ph = "none" /\ p \in Targets[t]
  /\ call' = [call EXCEPT ![t] = [ph |-> "sent", to |-> p, by |-> None, owner |-> None, for |-> work[t], rs |-> 0]]
  /\ topen' = topen \cup {t}
  /\ LET H == Holders(t) IN
     links' = IF H = {} THEN links
              ELSE links \cup {[child |-> t, parent |-> Newest(H), root |-> RootOf(Newest(H)),
                                guess |-> (Cardinality(H) > 1 \/ (FixKnown /\ Proc[t] \in known)),
                                aft   |-> (Proc[t] \in seenForeign)]}
  /\ UNCHANGED <<nrecv, work, handsOn, multi, seenForeign, fdone, known, kept, prints, how, done, gapped>>

\* Thread r of the server receives m. A thread seen with two messages marks its process.
Receive(r, m) ==
  /\ ~Blocked(r) /\ call[m].ph = "sent" /\ call[m].to = Proc[r]
  /\ call' = [call EXCEPT ![m].ph = "recv", ![m].by = r, ![m].owner = r, ![m].rs = nrecv + 1]
  /\ nrecv' = nrecv + 1
  /\ work' = [work EXCEPT ![r] = m]
  /\ multi' = IF Owned(r) # {} THEN multi \cup {Proc[r]} ELSE multi
  /\ known' = IF FixKnown /\ m \in topen /\ Holders(r) # {} THEN known \cup {Proc[r]} ELSE known
  /\ UNCHANGED <<handsOn, seenForeign, fdone, topen, links, kept, prints, how, done, gapped>>

\* The receiving thread passes the message to another thread of its process. The trace shows nothing.
\* A message is passed on once: a thread that takes it back is not in the model (the README names that limit).
HandOff(r, w, m) ==
  /\ call[m].ph = "recv" /\ call[m].owner = r /\ call[m].by = r
  /\ ~Blocked(r) /\ w \in ThreadsOf(Proc[r]) \ {r} /\ ~Blocked(w)
  /\ call' = [call EXCEPT ![m].owner = w]
  /\ work' = [work EXCEPT ![w] = m, ![r] = OtherWork(r, m)]
  /\ handsOn' = handsOn \cup {Proc[r]}
  /\ multi' = IF Owned(w) # {} THEN multi \cup {Proc[w]} ELSE multi
  /\ UNCHANGED <<nrecv, seenForeign, fdone, topen, links, known, kept, prints, how, done, gapped>>

\* A thread with two messages turns to the other one.
SwitchWork(t, m) ==
  /\ m \in Owned(t) /\ work[t] # m /\ ~Blocked(t)
  /\ work' = [work EXCEPT ![t] = m]
  /\ UNCHANGED <<call, nrecv, handsOn, multi, seenForeign, fdone, topen, links, known, kept, prints, how, done, gapped>>

\* Thread x answers m. The tracker hands the call out (if it still knows it), and the chains view takes it.
Reply(x, m) ==
  /\ call[m].ph = "recv" /\ call[m].owner = x /\ ~Blocked(x)
  /\ LET foreign == x # call[m].by             \* the reply comes from another thread than the receiver
         seen    == m \in topen                \* the tracker still holds this call
         mine    == {k \in kept : RootOf(k) = m}
     IN
     /\ call' = [call EXCEPT ![m].ph = "done"]
     /\ work' = [work EXCEPT ![x] = IF work[x] = m THEN OtherWork(x, m) ELSE work[x]]
     /\ seenForeign' = IF foreign /\ seen THEN seenForeign \cup {Proc[x]} ELSE seenForeign
     /\ fdone' = IF foreign /\ seen THEN fdone \cup {m} ELSE fdone
     \* The process is marked when another thread answers, or when a thread answers a call
     \* msgscope never saw while it holds one msgscope did see.
     /\ known' = IF FixKnown /\ ((foreign /\ seen) \/ (~seen /\ Holders(x) # {})) THEN known \cup {Proc[x]} ELSE known
     \* The links under a call that another thread answered become guesses.
     /\ links' = IF FixKnown /\ foreign /\ seen
                 THEN {IF l.parent = m THEN [l EXCEPT !.guess = TRUE] ELSE l : l \in links}
                 ELSE links
     /\ topen' = topen \ {m}
     /\ done' = IF seen THEN done \cup {m} ELSE done
     \* The chains view. A top call prints with what was kept for it. A call inside another
     \* is kept while its top call is open, and printed at once ("late") when it is not.
     /\ IF ~seen THEN UNCHANGED <<kept, prints, how>>
        ELSE IF LinkOf(m) = {}
        THEN /\ kept' = kept \ mine
             /\ prints' = [t \in Threads |-> IF t = m \/ t \in mine THEN prints[t] + 1 ELSE prints[t]]
             /\ how' = [t \in Threads |-> IF t = m \/ t \in mine THEN "tree" ELSE how[t]]
        ELSE IF RootOf(m) \in topen
        THEN /\ kept' = kept \cup {m}
             /\ UNCHANGED <<prints, how>>
        ELSE /\ prints' = [prints EXCEPT ![m] = @ + 1]
             /\ how' = [how EXCEPT ![m] = "late"]
             /\ UNCHANGED kept
  /\ UNCHANGED <<nrecv, handsOn, multi, gapped>>

\* The kernel dropped events: the tracker forgets every open call.
Gap ==
  /\ ~gapped /\ gapped' = TRUE
  /\ topen' = {}
  /\ UNCHANGED <<call, nrecv, work, handsOn, multi, seenForeign, fdone, links, known, kept, prints, how, done>>

\* Four times a second the chains view looks for kept calls whose top call is gone.
Sweep ==
  /\ \E k \in kept : RootOf(k) \notin topen
  /\ LET gone == {k \in kept : RootOf(k) \notin topen} IN
     /\ kept' = kept \ gone
     /\ prints' = [t \in Threads |-> IF t \in gone THEN prints[t] + 1 ELSE prints[t]]
     /\ how' = [t \in Threads |-> IF t \in gone THEN "orphan" ELSE how[t]]
  /\ UNCHANGED <<call, nrecv, work, handsOn, multi, seenForeign, fdone, topen, links, known, done, gapped>>

Next ==
  \/ \E t \in Threads, p \in {"S", "B"} : Send(t, p)
  \/ \E r, m \in Threads : Receive(r, m) \/ SwitchWork(r, m) \/ Reply(r, m)
  \/ \E r, w, m \in Threads : HandOff(r, w, m)
  \/ Gap \/ Sweep

Spec == Init /\ [][Next]_vars

(* ------------------------------ the deadlock alarm ------------------------------ *)

\* With F2's fix: a blocked thread is stuck only when every thread of the server it
\* waits on is stuck too. Start from all open calls and take away what can still move.
StrictStep(K) == {t \in K : ThreadsOf(call[t].to) \subseteq K}
Strict == StrictStep(StrictStep(StrictStep(StrictStep(topen))))

\* As first planned: a loop of threads. A call that was received points at the thread that
\* received it. A call not received yet points at the blocked threads of the server.
Edge(t, u) == /\ t \in topen /\ u \in topen
              /\ \/ call[t].ph = "recv" /\ call[t].by = u
                 \/ call[t].ph = "sent" /\ Proc[u] = call[t].to
Grow(R) == R \cup {v \in Threads : \E u \in R : Edge(u, v)}
Reach(t) == Grow(Grow(Grow({v \in Threads : Edge(t, v)})))
Loose == {t \in topen : t \in Reach(t)}

Alarm == IF FixWholeProcess THEN Strict ELSE Loose

\* The truth: a send-blocked thread can go on when any thread of the server is free to receive.
\* A reply-blocked thread can go on when the thread that owns its message can.
TrueStep(K) == {t \in K : IF call[t].ph = "sent" THEN ThreadsOf(call[t].to) \subseteq K ELSE call[t].owner \in K}
AllBlocked == {t \in Threads : Blocked(t)}
TrulyStuck == TrueStep(TrueStep(TrueStep(TrueStep(AllBlocked))))

(* ------------------------------ safety: must always hold ------------------------------ *)
TypeOK ==
  /\ \A t \in Threads : call[t].ph \in {"none", "sent", "recv", "done"}
  /\ topen \subseteq Threads /\ kept \subseteq Threads /\ done \subseteq Threads
  /\ \A t \in Threads : prints[t] \in 0..2 /\ how[t] \in {"no", "tree", "late", "orphan"}
  /\ \A l \in links : l.child \in Threads /\ l.parent \in Threads /\ l.root \in Threads

\* In a server whose threads take one message at a time and answer it themselves, a link
\* not marked as a guess is right: the thread really worked on that message. Also after a gap.
SureLinkIsRight == \A l \in links :
  (~l.guess /\ Proc[l.child] \notin (handsOn \cup multi)) => call[l.child].for = l.parent

\* Once msgscope has seen a server answer from another thread than the one that received,
\* every later link through that server is a guess. So are the links under the call that showed it.
KnownMeansGuess == \A l \in links : (l.aft \/ l.parent \in fdone) => l.guess

\* The chains view prints no call twice.
PrintedOnce == \A t \in Threads : prints[t] <= 1

\* A call the tracker handed out is printed, or is kept for its top call. None is dropped.
NoLostPrint == \A m \in done : prints[m] >= 1 \/ m \in kept

\* A call is only kept while there is something to wait for, or until the next sweep.
KeptIsInsideAnother == \A k \in kept : LinkOf(k) # {}

\* Every thread the alarm names is truly stuck: none of them can go on by itself.
AlarmIsReal == Alarm \subseteq TrulyStuck

(* ------------------------------ not rules: each must be reachable, so TLC must find it false ------------------------------ *)
TreeOf(r) == {t \in Threads : how[t] = "tree" /\ RootOf(t) = r}
NeverTreeOfThree == ~\E r \in Threads : Cardinality(TreeOf(r)) >= 3                   \* a chain three calls deep is printed as one tree
NeverSureRight   == ~\E l \in links : ~l.guess /\ call[l.child].for = l.parent /\ how[l.child] = "tree"   \* a right link is shown as sure
NeverGuess       == ~\E l \in links : l.guess                                          \* an unsure link is marked
NeverLate        == ~\E t \in Threads : how[t] = "late"                                \* a call that ends after its top call is still printed
NeverOrphan      == ~\E t \in Threads : how[t] = "orphan"                              \* after dropped events the kept calls are printed
NeverAlarm       == Alarm = {}                                                         \* a real deadlock raises the alarm
NeverWrongSure   == ~\E l \in links : ~l.guess /\ call[l.child].for # l.parent         \* the limit: before msgscope has seen a server pass a message on
=============================================================================
