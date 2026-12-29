------------------------- MODULE DescriptorHandoff -------------------------
EXTENDS Naturals
CONSTANTS ReaderCount, Fault
ASSUME ReaderCount \in {1,2}
    /\ Fault \in {"none","early","stale","fanout","noExit","noReturn","lostSocket"}

\* One reusable slot. A reader number is a service index, not a connection.
\* Two successive incarnations per index. No generation wraparound.
Readers == 1..ReaderCount
Slots == {1}
VARIABLES phase, todo, link, epoch, pos, owners, delayed
vars == <<phase, todo, link, epoch, pos, owners, delayed>>

Access == {"posted","ready","held"}
Storage == [s \in Slots |-> IF phase = "sending" THEN "sealed" ELSE phase]
Claims == [r \in Readers |-> IF pos[r] \in Access THEN Slots ELSE {}]
CPU == INSTANCE CpuOwnership WITH storage <- Storage, claims <- Claims
Refines == CPU!Safety

Init ==
    /\ phase = "free" /\ todo = {} /\ owners = {} /\ delayed = {}
    /\ link = [r \in Readers |-> "open"]
    /\ epoch = [r \in Readers |-> 1]
    /\ pos = [r \in Readers |-> "empty"]

Borrow ==
    /\ phase = "free"
    /\ phase' = "writing"
    /\ UNCHANGED <<todo, link, epoch, pos, owners, delayed>>

Seal ==
    /\ phase = "writing"
    /\ phase' = "sending" /\ todo' = Readers
    /\ UNCHANGED <<link, epoch, pos, owners, delayed>>

\* Each connection has an independent send. Skip closed endpoints.
Submit(r) ==
    /\ r \in todo
    /\ todo' = todo \ {r}
    /\ phase' = IF todo' = {} THEN "sealed" ELSE "sending"
    /\ IF link[r] = "open"
       THEN /\ pos' = [pos EXCEPT ![r] = "posted"]
            /\ owners' = owners \cup {r}
       ELSE UNCHANGED <<pos, owners, delayed>>
    /\ UNCHANGED <<link, epoch, delayed>>

Free ==
    /\ phase = "sealed" /\ owners = {}
    /\ phase' = "free"
    /\ UNCHANGED <<todo, link, epoch, pos, owners, delayed>>

\* Split queue operations from notification. "returned" still costs a
\* writer reference but the application has given up read access.
Advance(r, before, after) ==
    /\ link[r] \in {"open","draining"} /\ pos[r] = before
    /\ pos' = [pos EXCEPT ![r] = after]
    /\ owners' = IF after = "empty" THEN owners \ {r} ELSE owners
    \* Ghost state records which old returns could later be replayed.
    /\ delayed' = IF after = "returned" /\ epoch[r] = 1 THEN delayed \cup {r} ELSE delayed
    /\ UNCHANGED <<phase, todo, link, epoch>>

Serve(r) ==
    \/ Advance(r,"posted","ready")
    \/ Advance(r,"ready","held")
    \/ Advance(r,"held","returned")
    \/ ((Fault # "noReturn" \/ link[r] = "draining") /\ Advance(r,"returned","signaled"))
    \/ Advance(r,"signaled","empty")

Change(r, state) ==
    /\ link' = [link EXCEPT ![r] = state]
    /\ UNCHANGED <<phase, todo, epoch, pos, owners, delayed>>

Stop(r) ==
    /\ link[r] = "open" /\ Change(r,"draining")

\* Socket closure alone cannot authorize reaping. In the lostSocket
\* control a peer stays alive forever after abandoning its control channel.
Lose(r) ==
    /\ link[r] \in {"open","draining"}
    /\ Fault \in {"early","lostSocket"}
    /\ link' = [link EXCEPT ![r] = "silent"]
    /\ owners' = IF Fault = "early" THEN owners \ {r} ELSE owners
    /\ UNCHANGED <<phase, todo, epoch, pos, delayed>>

Crash(r) ==
    /\ link[r] \in {"open","draining","silent"} /\ Change(r,"dead")

Retire(r) ==
    /\ \/ link[r] = "draining" /\ pos[r] = "empty"
       \/ link[r] = "dead" /\ Fault # "noExit"
    /\ link' = [link EXCEPT ![r] = "gone"]
    /\ pos' = [pos EXCEPT ![r] = "empty"]
    /\ owners' = IF Fault = "fanout" /\ r \in owners THEN {} ELSE owners \ {r}
    /\ UNCHANGED <<phase, todo, epoch, delayed>>

Reconnect(r) ==
    /\ link[r] = "gone" /\ epoch[r] = 1
    /\ link' = [link EXCEPT ![r] = "open"]
    /\ epoch' = [epoch EXCEPT ![r] = 2]
    /\ UNCHANGED <<phase, todo, pos, owners, delayed>>

\* A delayed completion for incarnation 1 arrives at a reused index.
LateReturn(r) ==
    /\ epoch[r] = 2 /\ r \in delayed /\ r \in owners
    /\ owners' = IF Fault = "stale" THEN owners \ {r} ELSE owners
    /\ UNCHANGED <<phase, todo, link, epoch, pos, delayed>>

Next ==
    \/ Borrow \/ Seal \/ Free
    \/ \E r \in Readers : Submit(r) \/ Serve(r) \/ Stop(r) \/ Lose(r) \/
          Crash(r) \/ Retire(r) \/ Reconnect(r) \/ LateReturn(r)
    \/ UNCHANGED vars

Safety == Init /\ [][Next]_vars
Spec == Safety /\ WF_vars(Seal) /\ WF_vars(Free)
    /\ \A r \in Readers : WF_vars(Submit(r)) /\ WF_vars(Serve(r)) /\ WF_vars(Retire(r))

Protected == \A r \in Readers : pos[r] \in Access => (r \in owners /\ phase \in {"sending","sealed"})
Accounting == owners = {r \in Readers : pos[r] # "empty"}
IdleReturn == \A r \in Readers : (pos[r] = "returned") ~> (r \notin owners)
LostAfterTake == \A r \in Readers :
    (link[r] = "silent" /\ pos[r] = "held") ~> (r \notin owners)
Retired == \A r \in Readers : (link[r] \in {"draining","dead"}) ~> (link[r] = "gone")
EventuallyExits == \A r \in Readers : (link[r] = "silent") ~> (link[r] = "dead")
AfterExit == Spec /\ EventuallyExits
Reclaimed == (phase # "free") ~> (phase = "free")
=============================================================================
