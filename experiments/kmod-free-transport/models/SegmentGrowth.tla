--------------------------- MODULE SegmentGrowth ---------------------------
EXTENDS Naturals, FiniteSets
CONSTANT Fault
ASSUME Fault \in {"none","barrier","move","noGrowth","lendSpare"}

\* Preserve the ReaderProgress writer, queues, borrowed offsets and returns.
\* The lowest-free allocation rule lets an inactive upper segment be hidden
\* simply by guarding Borrow. No descriptor moves when capacity increases.
VARIABLES current, stage, queue, held, done, used, segments, waiting
Q == INSTANCE ReaderProgress WITH SlotCount <- 4, Fault <- "none"
base == <<current,stage,queue,held,done,used>>
vars == <<current, stage, queue, held, done, used, segments, waiting>>
First == {1,2}
Second == {3,4}
Init == Q!Init /\ segments = First /\ waiting = FALSE

Grow ==
    /\ stage = "idle" /\ segments = First /\ First \subseteq Q!Occupied
    /\ Fault # "noGrowth"
    /\ segments' = IF Fault = "move" THEN Second ELSE First \cup Second
    /\ waiting' = (Fault = "barrier")
    /\ UNCHANGED base

\* The negative control requires a response from the other process.
\* That process may remain stopped. Its acknowledgement is not fair.
Ack == waiting /\ waiting' = FALSE /\ UNCHANGED <<base,segments>>

Produce ==
    \/ Grow
    \/ /\ waiting = FALSE
       /\ (stage # "idle" \/ (Q!Available \cap segments) # {})
       /\ Q!Produce
       /\ UNCHANGED <<segments,waiting>>

Service ==
    /\ \E r \in Q!Readers :
         Q!Take(r) \/ \E s \in Q!Slots : Q!Return(r,s) \/ Q!Collect(r,s)
    /\ UNCHANGED <<segments,waiting>>

\* Negative control. Growth also grants the slow reader one additional
\* borrow credit, leaving no room for a new loan behind a full queue.
ExtraTake ==
    /\ Fault = "lendSpare" /\ Second \subseteq segments
    /\ queue[2] # 0 /\ Cardinality(held[2]) = 2
    /\ held' = [held EXCEPT ![2] = @ \cup {queue[2]}]
    /\ queue' = [queue EXCEPT ![2] = 0]
    /\ UNCHANGED <<current,stage,done,used,segments,waiting>>

Safety == Init /\ [][Produce \/ Service \/ Ack \/ ExtraTake]_vars
\* Q!Take includes successful local resolution of a new descriptor's segment.
\* Only reader 1 has to do so. The writer can continue posting to reader 2.
Spec ==
    /\ Safety /\ WF_vars(Produce) /\ WF_base(Q!Take(1))
    /\ \A s \in Q!Slots : WF_base(Q!Return(1,s))
    /\ \A r \in Q!Readers, s \in Q!Slots : WF_base(Q!Collect(r,s))

Stable == (Q!Occupied \cup ({current} \ {0})) \subseteq segments
Owned == Q!Protected /\ Q!Accounting
Refines == Q!Refines
Progress == Q!Progress
=============================================================================
