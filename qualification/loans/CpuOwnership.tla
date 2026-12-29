-------------------------- MODULE CpuOwnership --------------------------
EXTENDS Naturals

\* A CPU reservation belongs to a reader and allocation, independent of
\* how many aliases of that reservation the reader currently holds.
CONSTANTS Slots, Readers
VARIABLES storage, claims
vars == <<storage, claims>>

Init ==
    /\ storage = [s \in Slots |-> "free"]
    /\ claims = [r \in Readers |-> {}]

Change(s, before, after) ==
    /\ storage[s] = before
    /\ storage' = [storage EXCEPT ![s] = after]
    /\ UNCHANGED claims

Acquire(r, s) ==
    /\ storage[s] = "sealed" /\ s \notin claims[r]
    /\ claims' = [claims EXCEPT ![r] = @ \cup {s}]
    /\ UNCHANGED storage

\* A single confirmed death can discharge several claims of that reader.
Release(r) ==
    /\ claims'[r] \subseteq claims[r]
    /\ \A other \in Readers \ {r} : claims'[other] = claims[other]
    /\ UNCHANGED storage

Next ==
    \/ \E s \in Slots :
         \/ Change(s, "free", "writing")
         \/ Change(s, "writing", "sealed")
         \/ Change(s, "writing", "free")
         \/ Change(s, "sealed", "free") /\ \A r \in Readers : s \notin claims[r]
    \/ \E r \in Readers : Release(r)
    \/ \E r \in Readers, s \in Slots : Acquire(r, s)

Safety == Init /\ [][Next]_vars
=============================================================================
