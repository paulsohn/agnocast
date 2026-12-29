--------------------------- MODULE PilotLoans ---------------------------
EXTENDS Naturals, FiniteSets

CONSTANTS SlotCount, ReaderCount, Path, Fault
ASSUME /\ SlotCount \in Nat \ {0} /\ ReaderCount \in Nat \ {0}
       /\ Path \in {"typed", "view"}
       /\ Fault \in {"none", "mutable", "grant", "handoff", "callback",
                     "detach", "history", "leak"}

Slots == 1..SlotCount
Readers == 1..ReaderCount
Positions == {"flight", "queue", "taken", "callback", "kept"}
Empty == [k \in Positions |-> 0]

\* One registration per reader. pins are the driver's bits, held is
\* SampleQueue::held_ or the set of surviving Buffer view owners.
VARIABLES phase, writable, status, pos, held, pins, stopping
vars == <<phase, writable, status, pos, held, pins, stopping>>

Obligations(r) == {pos[r][k] : k \in Positions} \ {0}
Aliases(r) == {pos[r]["taken"], pos[r]["callback"], pos[r]["kept"]} \ {0}
Storage == [s \in Slots |-> IF phase[s] = "retired" THEN "sealed" ELSE phase[s]]
Claims == [r \in Readers |-> Obligations(r)]
CPU == INSTANCE CpuOwnership WITH storage <- Storage, claims <- Claims
Refines == CPU!Safety

Init ==
    /\ phase = [s \in Slots |-> "free"] /\ writable = {}
    /\ status = [r \in Readers |-> "live"]
    /\ pos = [r \in Readers |-> Empty]
    /\ held = [r \in Readers |-> {}] /\ pins = held
    /\ stopping = FALSE

Borrow(s) ==
    /\ ~stopping /\ phase[s] = "free"
    /\ phase' = [phase EXCEPT ![s] = "writing"]
    /\ writable' = writable \cup {s}
    /\ UNCHANGED <<status, pos, held, pins, stopping>>

Finish(s, publish) ==
    /\ phase[s] = "writing" /\ (publish => ~stopping)
    /\ phase' = [phase EXCEPT ![s] = IF publish THEN "sealed" ELSE "free"]
    /\ writable' = IF publish /\ Fault = "mutable" THEN writable ELSE writable \ {s}
    /\ UNCHANGED <<status, pos, held, pins, stopping>>

\* Sealed entries may be received independently. Close admission to an
\* entry before it can be reclaimed. Older loans survive writer retirement.
Retire(s) ==
    /\ phase[s] = "sealed"
    /\ phase' = [phase EXCEPT ![s] = "retired"]
    /\ UNCHANGED <<writable, status, pos, held, pins, stopping>>

Unpinned(s) == \A r \in Readers : s \notin pins[r]
Free(s) ==
    /\ phase[s] = "retired" /\ (Fault = "history" \/ Unpinned(s))
    /\ phase' = [phase EXCEPT ![s] = "free"]
    /\ UNCHANGED <<writable, status, pos, held, pins, stopping>>

\* A retained typed loan keeps the RMW subscription alive. A retained
\* Buffer can instead outlive the worker with only the registration.
Receiving(r) ==
    status[r] = "live" \/
    (Path = "typed" /\ status[r] = "closing" /\ held[r] # {})

Grant(r, s) ==
    /\ ~stopping /\ Receiving(r) /\ phase[s] = "sealed"
    /\ pos[r]["flight"] = 0 /\ s \notin pins[r]
    /\ pos' = [pos EXCEPT ![r]["flight"] = s]
    /\ pins' = IF Fault = "grant" THEN pins ELSE [pins EXCEPT ![r] = @ \cup {s}]
    /\ UNCHANGED <<phase, writable, status, held, stopping>>

Admit(r) ==
    /\ ~stopping /\ Receiving(r) /\ pos[r]["flight"] # 0
    /\ pos' = [pos EXCEPT ![r]["queue"] = pos[r]["flight"], ![r]["flight"] = 0]
    /\ pins' = [pins EXCEPT ![r] = @ \ {pos[r]["queue"]}]
    /\ UNCHANGED <<phase, writable, status, held, stopping>>

\* Rejection, failed mapping, expiry or worker teardown.
Discard(r, k) ==
    /\ status[r] \in {"live", "closing"} /\ pos[r][k] # 0
    /\ pins' = [pins EXCEPT ![r] = @ \ {pos[r][k]}]
    /\ pos' = [pos EXCEPT ![r][k] = 0]
    /\ UNCHANGED <<phase, writable, status, held, stopping>>

Take(r) ==
    LET s == pos[r]["queue"]
    IN  /\ ~stopping /\ status[r] = "live" /\ s # 0 /\ pos[r]["callback"] = 0
        /\ pos[r]["taken"] = 0
        /\ pos' = [pos EXCEPT ![r]["taken"] = s, ![r]["queue"] = 0]
        /\ held' = [held EXCEPT ![r] = @ \cup {s}]
        /\ pins' = IF Fault = "handoff" THEN [pins EXCEPT ![r] = @ \ {s}] ELSE pins
        /\ UNCHANGED <<phase, writable, status, stopping>>

\* Between RMW take and callback dispatch, the executor still owns
\* the subscription and the raw loan or restored message.
Dispatch(r) ==
    /\ ~stopping /\ status[r] \in {"live", "closing"} /\ pos[r]["taken"] # 0
    /\ pos' = [pos EXCEPT ![r]["callback"] = pos[r]["taken"], ![r]["taken"] = 0]
    /\ UNCHANGED <<phase, writable, status, held, pins, stopping>>

Keep(r) ==
    /\ ~stopping /\ status[r] \in {"live", "closing"}
    /\ pos[r]["callback"] # 0 /\ pos[r]["kept"] = 0
    /\ pos' = [pos EXCEPT ![r]["kept"] = pos[r]["callback"]]
    /\ UNCHANGED <<phase, writable, status, held, pins, stopping>>

\* Both local positions can share one control block. A different callback
\* may also be using the other slot at the time the retained copy drops.
Drop(r, k) ==
    LET s == pos[r][k]
        other == IF k = "callback" THEN "kept" ELSE "callback"
        last == s # pos[r][other] \/ (Fault = "callback" /\ k = "callback")
    IN  /\ status[r] \in {"live", "closing", "route"} /\ s # 0
        /\ pos' = [pos EXCEPT ![r][k] = 0]
        /\ held' = IF last THEN [held EXCEPT ![r] = @ \ {s}] ELSE held
        /\ pins' = IF last THEN [pins EXCEPT ![r] = @ \ {s}] ELSE pins
        /\ UNCHANGED <<phase, writable, status, stopping>>

Close(r) ==
    /\ status[r] = "live"
    /\ status' = [status EXCEPT ![r] = "closing"]
    /\ UNCHANGED <<phase, writable, pos, held, pins, stopping>>

\* The last shared Buffer may keep only a route and a sample after
\* reader teardown. A typed subscription loan still needs its RMW reader.
ReleaseReader(r) ==
    /\ Path = "view" /\ status[r] = "closing" /\ held[r] # {}
    /\ pos[r]["flight"] = 0 /\ pos[r]["queue"] = 0
    /\ pos[r]["taken"] = 0 /\ pos[r]["callback"] = 0
    /\ status' = [status EXCEPT ![r] = "route"]
    /\ UNCHANGED <<phase, writable, pos, held, pins, stopping>>

Detach(r) ==
    /\ status[r] \in {"closing", "route"} /\ pos[r]["queue"] = 0 /\ pos[r]["flight"] = 0
    /\ held[r] = {} \/ (Fault = "detach" /\ status[r] = "route")
    /\ status' = [status EXCEPT ![r] = "off"]
    /\ pins' = [pins EXCEPT ![r] = {}]
    /\ UNCHANGED <<phase, writable, pos, held, stopping>>

Crash(r) ==
    /\ ~stopping /\ status[r] \in {"live", "closing", "route"}
    /\ status' = [status EXCEPT ![r] = "dead"]
    /\ UNCHANGED <<phase, writable, pos, held, pins, stopping>>

Reap(r) ==
    /\ status[r] = "dead"
    /\ status' = [status EXCEPT ![r] = "off"]
    /\ pos' = [pos EXCEPT ![r] = Empty]
    /\ held' = [held EXCEPT ![r] = {}]
    /\ pins' = IF Fault = "leak" THEN pins ELSE [pins EXCEPT ![r] = {}]
    /\ UNCHANGED <<phase, writable, stopping>>

Restart(r) ==
    /\ ~stopping /\ status[r] = "off"
    /\ status' = [status EXCEPT ![r] = "live"]
    /\ UNCHANGED <<phase, writable, pos, held, pins, stopping>>

Stop ==
    /\ ~stopping /\ stopping' = TRUE
    /\ UNCHANGED <<phase, writable, status, pos, held, pins>>

Cleanup ==
    \/ \E r \in Readers : Close(r) \/ ReleaseReader(r) \/ Detach(r) \/ Reap(r)
    \/ \E r \in Readers, k \in {"flight", "queue"} : Discard(r, k)
    \/ \E r \in Readers, k \in {"taken", "callback", "kept"} : Drop(r, k)
    \/ \E s \in Slots : Finish(s, FALSE) \/ Retire(s) \/ Free(s)

Next ==
    \/ \E s \in Slots : Borrow(s) \/ Finish(s, TRUE)
    \/ \E r \in Readers, s \in Slots : Grant(r, s)
    \/ \E r \in Readers : Admit(r) \/ Take(r) \/ Dispatch(r) \/ Keep(r) \/ Crash(r) \/ Restart(r)
    \/ Stop \/ Cleanup
    \/ stopping /\ UNCHANGED vars

Shutdown == Init /\ [][Next]_vars /\ WF_vars(stopping /\ Cleanup)
ExitWorker == \A r \in Readers : WF_vars(Reap(r))
HistoryWorker == \A s \in Slots : WF_vars(Free(s))
Spec == Shutdown /\ ExitWorker /\ HistoryWorker
NoReap == Shutdown /\ HistoryWorker
NoFree == Shutdown /\ ExitWorker

TypeOK ==
    /\ phase \in [Slots -> {"free", "writing", "sealed", "retired"}]
    /\ writable \subseteq Slots /\ stopping \in BOOLEAN
    /\ status \in [Readers -> {"live", "closing", "route", "off", "dead"}]
    /\ pos \in [Readers -> [Positions -> 0..SlotCount]]
    /\ held \in [Readers -> SUBSET Slots] /\ pins \in [Readers -> SUBSET Slots]

Exclusive == writable = {s \in Slots : phase[s] = "writing"}
Protected == \A r \in Readers :
    /\ Obligations(r) \subseteq pins[r]
    /\ \A s \in Obligations(r) : phase[s] \in {"sealed", "retired"}
Registered == \A r \in Readers :
    /\ status[r] = "off" => Obligations(r) = {}
    /\ status[r] = "route" => (Path = "view" /\ Obligations(r) = Aliases(r))
Accounting == \A r \in Readers :
    /\ pins[r] = Obligations(r)
    /\ held[r] = Aliases(r)
    /\ Cardinality(pins[r]) = Cardinality(held[r]) +
         (IF pos[r]["flight"] = 0 THEN 0 ELSE 1) + (IF pos[r]["queue"] = 0 THEN 0 ELSE 1)

Reaped == \A r \in Readers : (status[r] = "dead") ~> (status[r] = "off")
Reclaimed == \A s \in Slots :
    (phase[s] = "retired" /\ (\A r \in Readers : s \notin pins[r] \/ status[r] = "dead"))
    ~> (phase[s] = "free")
Drains == stopping ~> ((\A r \in Readers : status[r] = "off") /\
                       (\A s \in Slots : phase[s] = "free"))
=============================================================================
