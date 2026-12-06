------------------------------ MODULE Fleet ------------------------------
(***************************************************************************)
(* msgscope: the fleet viewer.                                             *)
(*                                                                         *)
(* Each device runs msgscope with --push. Every few seconds it makes a     *)
(* batch (a summary of its calls) and a sender thread posts it to one      *)
(* server over plain HTTP. The server stores each batch once. A browser    *)
(* can ask for a live tail of one device; the device hears of it in the    *)
(* answer to its next batch.                                               *)
(*                                                                         *)
(* This model holds the parts that can go wrong between the two:           *)
(*   - the device's queue of batches, which is small and drops when full   *)
(*   - requests and answers that get lost, and the retry that follows      *)
(*   - how the server tells a repeated batch from a new one                *)
(*   - the live tail, which both sides must agree on                       *)
(*                                                                         *)
(* The two devices report the SAME name. That is the hard case, and it is  *)
(* real: every QEMU target made with mkqnximage is called "noname".        *)
(*                                                                         *)
(* The Fix constants switch on the fixes TLC's findings led to.            *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS FixPerRun,      \* F1: the server remembers the last batch number per run, not only for the last run it saw
          FixInFlight,    \* F2: a full queue never drops the batch that is being sent
          FixTailRepeat   \* F3: every answer carries the tail time that is left, not only the first one

Dev      == {"a", "b"}    \* two msgscope processes. Each has its own run id; both send the same device name.
MaxB     == 3             \* batches each device makes
QCap     == 2             \* batches the device's queue holds
MaxLoss  == 2             \* requests or answers the network may lose
MaxTail  == 2             \* how long a tail lasts, in ticks
Batches  == 1..MaxB

VARIABLES
  made,      \* device: batches made so far
  queue,     \* device: batch numbers waiting to be sent, oldest first. The one in flight stays in it until it is answered.
  flight,    \* device: the batch number being sent, 0 when none
  net,       \* the wire, per device: "none" | "req" (request on its way) | "resp" | "respT" (answer on its way; T: it says "tail")
  dropped,   \* device: batch numbers it dropped and counted as dropped
  count,     \* server: how often each batch of each device was stored
  srvRun,    \* server, as first planned: the run of the last batch it stored for this name
  srvSeq,    \* server, as first planned: that batch's number
  last,      \* server, with F1's fix: the last batch number stored, per run
  up,        \* the server can be reached
  loss,      \* requests and answers lost so far
  downs,     \* times the server went away
  dupSeen,   \* history: the server ignored a repeated batch
  srvTail,   \* server: ticks left of the tail of device "a", as the browser sees it
  srvTold,   \* server, as first planned: it has put the tail into an answer
  asked,     \* history: the browser asked for a tail
  devTail,   \* device "a": ticks left of the tail, as the device counts them
  tailDone   \* history: a tail ran out on the device by itself

vars == <<made, queue, flight, net, dropped, count, srvRun, srvSeq, last, up, loss, downs, dupSeen, srvTail, srvTold, asked, devTail, tailDone>>
tailVars == <<srvTail, srvTold, asked, devTail, tailDone>>
srvVars  == <<count, srvRun, srvSeq, last, dupSeen>>

Init ==
  /\ made = [d \in Dev |-> 0]
  /\ queue = [d \in Dev |-> <<>>]
  /\ flight = [d \in Dev |-> 0]
  /\ net = [d \in Dev |-> "none"]
  /\ dropped = [d \in Dev |-> {}]
  /\ count = [d \in Dev |-> [n \in Batches |-> 0]]
  /\ srvRun = "-" /\ srvSeq = 0
  /\ last = [d \in Dev |-> 0]
  /\ up = TRUE /\ loss = 0 /\ downs = 0 /\ dupSeen = FALSE
  /\ srvTail = 0 /\ srvTold = FALSE /\ asked = FALSE /\ devTail = 0 /\ tailDone = FALSE

(* ----------------------------- the device ----------------------------- *)

\* The trace side hands a finished batch to the queue. It never waits for the network.
Produce(d) ==
  /\ made[d] < MaxB
  /\ LET n == made[d] + 1
         q == queue[d]
     IN /\ made' = [made EXCEPT ![d] = n]
        /\ IF Len(q) < QCap
           THEN /\ queue' = [queue EXCEPT ![d] = Append(q, n)]
                /\ UNCHANGED dropped
           ELSE IF FixInFlight /\ flight[d] = Head(q)
           THEN /\ queue' = [queue EXCEPT ![d] = Append(<<Head(q)>> \o Tail(Tail(q)), n)]   \* the oldest one that WAITS goes
                /\ dropped' = [dropped EXCEPT ![d] = @ \cup {q[2]}]
           ELSE /\ queue' = [queue EXCEPT ![d] = Append(Tail(q), n)]                      \* the oldest one goes
                /\ dropped' = [dropped EXCEPT ![d] = @ \cup {Head(q)}]
  /\ UNCHANGED <<flight, net, srvVars, up, loss, downs, tailVars>>

\* The sender thread posts the oldest batch.
StartSend(d) ==
  /\ flight[d] = 0 /\ queue[d] # <<>> /\ net[d] = "none" /\ up
  /\ flight' = [flight EXCEPT ![d] = Head(queue[d])]
  /\ net' = [net EXCEPT ![d] = "req"]
  /\ UNCHANGED <<made, queue, dropped, srvVars, up, loss, downs, tailVars>>

\* The answer is in. The batch is done. As first planned the sender takes the head off the queue.
GetAnswer(d) ==
  /\ net[d] \in {"resp", "respT"}
  /\ queue' = [queue EXCEPT ![d] = IF @ = <<>> THEN <<>> ELSE Tail(@)]
  /\ flight' = [flight EXCEPT ![d] = 0]
  /\ net' = [net EXCEPT ![d] = "none"]
  /\ devTail' = IF net[d] = "respT" THEN MaxTail ELSE devTail              \* The answer said "tail"
  /\ UNCHANGED <<made, dropped, srvVars, up, loss, downs, srvTail, srvTold, asked, tailDone>>

\* No answer in time. The batch stays in the queue and is sent again.
GiveUp(d) ==
  /\ \/ net[d] = "req" /\ ~up                                             \* the server is away
     \/ net[d] # "none" /\ loss < MaxLoss /\ loss' = loss + 1             \* the request or the answer was lost
  /\ (net[d] = "req" /\ ~up) => UNCHANGED loss
  /\ flight' = [flight EXCEPT ![d] = 0]
  /\ net' = [net EXCEPT ![d] = "none"]
  /\ UNCHANGED <<made, queue, dropped, srvVars, up, downs, tailVars>>

\* The device counts its tail down by itself.
DevTick ==
  /\ devTail > 0
  /\ devTail' = devTail - 1
  /\ tailDone' = (tailDone \/ devTail = 1)
  /\ UNCHANGED <<made, queue, flight, net, dropped, srvVars, up, loss, downs, srvTail, srvTold, asked>>

(* ----------------------------- the server ----------------------------- *)

\* A batch arrives. Is it new? Store it once, and answer.
ServerGet(d) ==
  /\ net[d] = "req" /\ up
  /\ LET n == flight[d]
         fresh == IF FixPerRun THEN n > last[d] ELSE (srvRun # d \/ n > srvSeq)
         tell  == d = "a" /\ srvTail > 0 /\ (FixTailRepeat \/ ~srvTold)
     IN /\ count' = IF fresh THEN [count EXCEPT ![d][n] = @ + 1] ELSE count
        /\ last' = IF fresh THEN [last EXCEPT ![d] = n] ELSE last
        /\ srvRun' = IF fresh THEN d ELSE srvRun
        /\ srvSeq' = IF fresh THEN n ELSE srvSeq
        /\ dupSeen' = (dupSeen \/ ~fresh)
        /\ net' = [net EXCEPT ![d] = IF tell THEN "respT" ELSE "resp"]
        /\ srvTold' = (srvTold \/ tell)
  /\ UNCHANGED <<made, queue, flight, dropped, up, loss, downs, srvTail, asked, devTail, tailDone>>

\* Someone clicks "live tail" on device "a" in the browser.
AskTail ==
  /\ ~asked /\ asked' = TRUE
  /\ srvTail' = MaxTail /\ srvTold' = FALSE
  /\ UNCHANGED <<made, queue, flight, net, dropped, srvVars, up, loss, downs, devTail, tailDone>>

SrvTick ==
  /\ srvTail > 0 /\ srvTail' = srvTail - 1
  /\ UNCHANGED <<made, queue, flight, net, dropped, srvVars, up, loss, downs, srvTold, asked, devTail, tailDone>>

Down == /\ up /\ downs < 1 /\ up' = FALSE /\ downs' = downs + 1
        /\ UNCHANGED <<made, queue, flight, net, dropped, srvVars, loss, tailVars>>
Up   == /\ ~up /\ up' = TRUE
        /\ UNCHANGED <<made, queue, flight, net, dropped, srvVars, loss, downs, tailVars>>

Next ==
  \/ \E d \in Dev : Produce(d) \/ StartSend(d) \/ GetAnswer(d) \/ GiveUp(d) \/ ServerGet(d)
  \/ DevTick \/ SrvTick \/ AskTail \/ Down \/ Up

Spec == Init /\ [][Next]_vars

(* ----------------------------- safety: must always hold ----------------------------- *)
TypeOK ==
  /\ made \in [Dev -> 0..MaxB]
  /\ \A d \in Dev : Len(queue[d]) <= QCap /\ flight[d] \in 0..MaxB /\ net[d] \in {"none", "req", "resp", "respT"}
  /\ loss \in 0..MaxLoss /\ srvTail \in 0..MaxTail /\ devTail \in 0..MaxTail

InQueue(d, n) == \E i \in 1..Len(queue[d]) : queue[d][i] = n

\* The server never stores the same batch twice, so no call is counted twice.
NoDoubleCount == \A d \in Dev : \A n \in Batches : count[d][n] <= 1

\* Every batch a device made is stored, or still waits, or was dropped AND counted as dropped. None just vanishes.
NothingVanishes == \A d \in Dev : \A n \in 1..made[d] : count[d][n] >= 1 \/ InQueue(d, n) \/ n \in dropped[d]

\* Making a batch never waits for the network: the trace is read on, whatever the server does.
NeverWaits == \A d \in Dev : made[d] < MaxB => ENABLED Produce(d)

\* When the browser shows a tail as running and the device is not tailing, the next answer will tell it.
TailAgrees == (srvTail > 0 /\ devTail = 0 /\ net["a"] # "respT") => (FixTailRepeat \/ ~srvTold)

(* ----------------------------- claims the design makes: must be reachable ----------------------------- *)
NeverStored            == \A d \in Dev : \A n \in Batches : count[d][n] = 0                       \* A batch reaches the server
NeverAllStored         == ~(\A d \in Dev : \A n \in Batches : count[d][n] = 1)                    \* With a good network, every batch of every device is stored
NeverRepeatIgnored     == ~dupSeen                                                               \* A batch sent twice is stored once
NeverDropped           == \A d \in Dev : dropped[d] = {}                                          \* With the server away, old batches are dropped and counted
NeverStoredAfterDrop   == ~(\E d \in Dev : \E m \in dropped[d] : \E n \in Batches : n > m /\ count[d][n] > 0)   \* After that, new batches arrive again
NeverTailed            == devTail = 0                                                            \* The device starts a tail
NeverTailEnded         == ~tailDone                                                              \* A tail ends by itself on the device
=============================================================================
