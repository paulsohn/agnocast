---------------------------- MODULE ReturnPressure ----------------------------
EXTENDS Naturals, FiniteSets, Sequences
CONSTANTS Fault, Width, Capacity
ASSUME Width \in {2,3} /\ Capacity \in {1,4}
       /\ Fault \in {"none","discard","double","lateArm","credit","alias","bypass","orphan"}

\* One live connection. Slots 1..Width and Width+1..2*Width have identical
\* offsets within different segments. Take abstracts allocation and delivery.
\* used is the writer's ledger. A pending return keeps its borrow credit.
VARIABLES size, used, held, pending, completed, worker, dead
vars == <<size, used, held, pending, completed, worker, dead>>
Slots == 1..(2*Width)
Items(seq) == {seq[i] : i \in DOMAIN seq}
Owed == Items(pending) \cup Items(completed)
Room == Len(completed) < Capacity
Init ==
    /\ size = Width /\ held = {} /\ used = {} /\ dead = FALSE
    /\ pending = <<>> /\ completed = <<>> /\ worker = "run"

Grow ==
    /\ ~dead /\ size = Width /\ used = 1..size
    /\ size' = 2*Width
    /\ UNCHANGED <<used, held, pending, completed, worker, dead>>

Take ==
    /\ ~dead /\ used # 1..size
    /\ Cardinality(held) + (IF Fault = "credit" THEN 0 ELSE Len(pending)) < 2
    /\ LET available == (1..size) \ used
           s == CHOOSE i \in available : \A j \in available : i <= j
       IN /\ used' = used \cup {s}
          /\ held' = held \cup {s}
    /\ UNCHANGED <<size, pending, completed, worker, dead>>

\* The application drops ownership without waiting. No later return may
\* overtake a queued retry. The private FIFO needs at most two entries.
Release(s) ==
    /\ ~dead /\ s \in held
    /\ held' = held \ {s}
    /\ IF Room /\ (pending = <<>> \/ Fault = "bypass")
       THEN /\ completed' = Append(completed,s) /\ UNCHANGED pending
       ELSE /\ pending' = IF Fault = "discard" THEN pending ELSE Append(pending,s)
            /\ UNCHANGED completed
    /\ UNCHANGED <<size, used, worker, dead>>

Retry ==
    /\ ~dead /\ worker = "run" /\ pending # <<>>
    /\ IF Room
       THEN /\ completed' = Append(completed,Head(pending))
            /\ pending' = IF Fault = "double" THEN pending ELSE Tail(pending)
            /\ UNCHANGED worker
       ELSE /\ worker' = "arming" /\ UNCHANGED <<completed,pending>>
    /\ UNCHANGED <<size, used, held, dead>>

\* Register interest and recheck space before sleeping. A collection
\* between Retry and Arm need not produce a second notification.
Arm ==
    /\ ~dead /\ worker = "arming"
    /\ worker' = IF Room /\ Fault # "lateArm" THEN "run" ELSE "sleep"
    /\ UNCHANGED <<size,used,held,pending,completed,dead>>

Collect ==
    /\ ~dead /\ completed # <<>>
    /\ LET s == Head(completed)
       IN used' = used \ {IF Fault = "alias" /\ s > Width THEN s-Width ELSE s}
    /\ completed' = Tail(completed)
    /\ worker' = IF worker = "sleep" THEN "run" ELSE worker
    /\ UNCHANGED <<size,held,pending,dead>>

Crash ==
    /\ ~dead /\ dead' = TRUE
    /\ UNCHANGED <<size,used,held,pending,completed,worker>>

\* Confirmed exit excludes further sends, retries and collection on this
\* connection. Recover from the writer's ledger, including pending offsets.
Reap ==
    /\ dead /\ used # {}
    /\ used' = IF Fault = "orphan" THEN Items(pending) ELSE {}
    /\ held' = {} /\ pending' = <<>> /\ completed' = <<>> /\ worker' = "run"
    /\ UNCHANGED <<size,dead>>

Next ==
    \/ Grow \/ Take \/ (\E s \in Slots : Release(s))
    \/ Retry \/ Arm \/ Collect \/ Crash \/ Reap \/ UNCHANGED vars
Safety == Init /\ [][Next]_vars
Spec ==
    /\ Safety /\ WF_vars(Retry) /\ WF_vars(Arm) /\ WF_vars(Collect) /\ WF_vars(Reap)

Protected == held \cup Owed \subseteq used
Accounting == used = held \cup Owed /\ used \subseteq 1..size
Unique == Cardinality(used) = Cardinality(held) + Len(pending) + Len(completed)
Bounded == Cardinality(held) + Len(pending) <= 2 /\ Len(completed) <= Capacity
Returned == \A s \in Slots : (s \in Owed) ~> (s \notin used)
Drained == dead ~> (used = {})
=============================================================================
