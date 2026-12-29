---------------------------- MODULE ReaderProgress ----------------------------
EXTENDS Naturals, FiniteSets
CONSTANTS SlotCount, Fault
ASSUME SlotCount \in {3,4}
    /\ Fault \in {"none","evictAll","leak","block","noCollect"}
Slots == 1..SlotCount
Readers == {1,2}
Limit == 2

\* One writer, two independent connections. One reader must run.
\* Slot zero denotes no pending send or no queue entry.
VARIABLES current, stage, queue, held, done, used
vars == <<current, stage, queue, held, done, used>>
Occupied == used[1] \cup used[2]
Available == Slots \ (Occupied \cup {current})
Queued(r) == {queue[r]} \ {0}
Storage == [s \in Slots |-> IF s \in Available THEN "free"
                            ELSE IF current = s /\ stage = "writing" THEN "writing"
                            ELSE "sealed"]
\* The abstract claim starts at take. Protected checks the queue separately
\* since an atomic overwrite may exchange two queue entries in one step.
CPU == INSTANCE CpuOwnership WITH storage <- Storage, claims <- held
Refines == CPU!Safety

Init ==
    /\ current = 0 /\ stage = "idle"
    /\ queue = [r \in Readers |-> 0]
    /\ held = [r \in Readers |-> {}] /\ done = held /\ used = held

Borrow ==
    /\ stage = "idle" /\ Available # {}
    /\ current' = CHOOSE s \in Available : \A t \in Available : s <= t
    /\ stage' = "writing"
    /\ UNCHANGED <<queue, held, done, used>>

Seal ==
    /\ stage = "writing" /\ stage' = "first"
    /\ UNCHANGED <<current, queue, held, done, used>>

\* Mirror the writer's sequential fan-out. Send keeps the new slot
\* reserved across both calls even if reader 1 returns it immediately.
Send(r) ==
    /\ stage = (IF r = 1 THEN "first" ELSE "second")
    /\ Fault # "block" \/ queue[r] = 0
    /\ queue' = [queue EXCEPT ![r] = current]
    /\ used' = [p \in Readers |->
        LET drop == IF Fault = "evictAll" \/ (p = r /\ Fault # "leak")
                    THEN Queued(r) ELSE {}
        IN (used[p] \ drop) \cup (IF p = r THEN {current} ELSE {})]
    /\ stage' = IF r = 1 THEN "second" ELSE "idle"
    /\ current' = IF r = 1 THEN current ELSE 0
    /\ UNCHANGED <<held, done>>

Take(r) ==
    /\ queue[r] # 0 /\ Cardinality(held[r]) < Limit
    /\ held' = [held EXCEPT ![r] = @ \cup Queued(r)]
    /\ queue' = [queue EXCEPT ![r] = 0]
    /\ UNCHANGED <<current, stage, done, used>>

Return(r,s) ==
    /\ s \in held[r]
    /\ held' = [held EXCEPT ![r] = @ \ {s}]
    /\ done' = [done EXCEPT ![r] = @ \cup {s}]
    /\ UNCHANGED <<current, stage, queue, used>>

Collect(r,s) ==
    /\ s \in done[r] /\ (Fault # "noCollect" \/ r = 1)
    /\ done' = [done EXCEPT ![r] = @ \ {s}]
    /\ used' = [used EXCEPT ![r] = @ \ {s}]
    /\ UNCHANGED <<current, stage, queue, held>>

Produce == Borrow \/ Seal \/ Send(1) \/ Send(2)
Next ==
    \/ Produce
    \/ \E r \in Readers : Take(r) \/ \E s \in Slots : Return(r,s) \/ Collect(r,s)
    \/ UNCHANGED vars

Safety == Init /\ [][Next]_vars
Fair(fast) ==
    /\ Safety /\ WF_vars(Produce) /\ WF_vars(Take(fast))
    /\ \A s \in Slots : WF_vars(Return(fast,s))
    /\ \A r \in Readers, s \in Slots : WF_vars(Collect(r,s))

Spec == Fair(1)
Reverse == Fair(2)

Protected == \A r \in Readers : Queued(r) \cup held[r] \subseteq used[r]
Accounting == \A r \in Readers :
    /\ used[r] = Queued(r) \cup held[r] \cup done[r]
    /\ Cardinality(used[r]) = Cardinality(Queued(r)) + Cardinality(held[r]) + Cardinality(done[r])
    /\ Cardinality(held[r]) <= Limit

\* Only Take can empty a nonempty queue. Overflow replaces it atomically.
Receives(r) == []<>(queue[r] # 0) /\ []<>(queue[r] = 0)
Progress == Receives(1)
SecondProgress == Receives(2)
=============================================================================
