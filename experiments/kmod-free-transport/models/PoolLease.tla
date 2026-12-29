----------------------------- MODULE PoolLease -----------------------------
EXTENDS Naturals
CONSTANT Fault
ASSUME Fault \in {"none","dropLease","ignoreLease","noWake","waitWriter","wrongPool"}

\* One reader can overlap three successive writers using the same slot
\* offset. Two virtual ranges force reuse. A writer can exit at any step.
Writers == 1..3
Ranges == 1..2
VARIABLES latest, address, alive, leased, pos
vars == <<latest, address, alive, leased, pos>>
Init ==
    /\ latest = 0 /\ alive = {} /\ leased = {}
    /\ address = [i \in Writers |-> 0]
    /\ pos = [i \in Writers |-> "absent"]

Start(a) ==
    /\ latest < 3 /\ alive = {}
    /\ Fault = "ignoreLease" \/ a \notin {address[i] : i \in leased}
    /\ latest' = latest + 1 /\ alive' = {latest'}
    /\ address' = [address EXCEPT ![latest'] = a]
    /\ pos' = [pos EXCEPT ![latest'] = "local"]
    /\ UNCHANGED leased

\* The socket holds a duplicate of the file description even before recvmsg.
Offer(i) ==
    /\ i \in alive /\ pos[i] = "local"
    /\ leased' = leased \cup {i}
    /\ pos' = [pos EXCEPT ![i] = "offered"]
    /\ UNCHANGED <<latest,address,alive>>

Exit(i) ==
    /\ i \in alive /\ alive' = {}
    /\ leased' = IF Fault = "dropLease" THEN leased \ {i} ELSE leased
    /\ pos' = IF pos[i] = "local" THEN [pos EXCEPT ![i] = "absent"] ELSE pos
    /\ UNCHANGED <<latest,address>>

Move(i, before, after) ==
    /\ pos[i] = before /\ pos' = [pos EXCEPT ![i] = after]
    /\ UNCHANGED <<latest,address,alive,leased>>

Enqueue(i) == i \in alive /\ Move(i,"mapped","posted")

Service(i) ==
    \/ Move(i,"offered","mapped")
    \/ (i \in alive \/ Fault # "noWake") /\ Move(i,"posted","ready")
    \/ Move(i,"ready","held")
    \/ Move(i,"held","returned")

\* A reader can retire the dead writer's mapping without its cooperation.
\* The wrongPool control releases a replacement's lease for an old return.
Unmap(i) ==
    /\ i \notin alive
    /\ pos[i] = "mapped" \/ (pos[i] = "returned" /\ Fault # "waitWriter")
    /\ leased' = leased \ {IF Fault = "wrongPool" THEN latest ELSE i}
    /\ pos' = [pos EXCEPT ![i] = "absent"]
    /\ UNCHANGED <<latest,address,alive>>

Next ==
    \/ \E a \in Ranges : Start(a)
    \/ \E i \in Writers : Offer(i) \/ Exit(i) \/ Enqueue(i) \/ Service(i) \/ Unmap(i)
    \/ UNCHANGED vars
Safety == Init /\ [][Next]_vars
Spec == Safety
    /\ \A i \in Writers : WF_vars(Service(i)) /\ WF_vars(Unmap(i))

Reachable == {i \in Writers : pos[i] \notin {"local","absent"}}
MappingSafe == Reachable \subseteq leased
Exclusive == \A i,j \in (Reachable \cup alive) : i # j => address[i] # address[j]
Balanced == leased = Reachable
Delivered == \A i \in Writers : (pos[i] = "posted") ~> (pos[i] = "held")
Released == \A i \in Writers : (i \notin alive /\ i \in leased) ~> (i \notin leased)
=============================================================================
