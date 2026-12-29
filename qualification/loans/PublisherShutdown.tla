----------------------- MODULE PublisherShutdown -----------------------
EXTENDS Naturals
CONSTANTS AllowReturn, RememberOrigin, ReturnRejected, RetryError
ASSUME /\ AllowReturn \in BOOLEAN /\ RememberOrigin \in BOOLEAN
       /\ ReturnRejected \in BOOLEAN /\ RetryError \in BOOLEAN

\* One successful borrow. Publisher and originating allocator outlive the loan.
\* Support is stable until shutdown. The application never releases a raw loan.
VARIABLES origin, active, pc, moved, deleter, consumed, returned, deleted
vars == <<origin, active, pc, moved, deleter, consumed, returned, deleted>>
Init ==
    /\ origin \in {"rmw", "allocator"} /\ active = TRUE /\ pc = "held"
    /\ moved = FALSE /\ deleter = "unset"
    /\ consumed = 0 /\ returned = 0 /\ deleted = 0

CanLoan == active /\ origin = "rmw"
UseRmw == IF RememberOrigin THEN origin = "rmw" ELSE CanLoan
Shutdown ==
    /\ active /\ active' = FALSE
    /\ UNCHANGED <<origin, pc, moved, deleter, consumed, returned, deleted>>
Move ==
    /\ pc = "held" /\ ~moved /\ moved' = TRUE
    /\ UNCHANGED <<origin, active, pc, deleter, consumed, returned, deleted>>

\* The ordinary publish branch keeps the RAII object responsible for cleanup.
SelectPublish ==
    /\ pc = "held" /\ pc' = IF CanLoan THEN "selected" ELSE "destroy"
    /\ UNCHANGED <<origin, active, moved, deleter, consumed, returned, deleted>>
Destroy ==
    /\ pc \in {"held", "destroy"}
    /\ pc' = IF UseRmw THEN "return" ELSE "done"
    /\ deleted' = IF UseRmw THEN deleted ELSE deleted + 1
    /\ UNCHANGED <<origin, active, moved, deleter, consumed, returned>>
Release ==
    /\ pc = "selected" /\ pc' = "released"
    /\ deleter' = IF UseRmw THEN "noop" ELSE "allocator"
    /\ UNCHANGED <<origin, active, moved, consumed, returned, deleted>>

\* Separate rcl's validation point from RMW entry. After successful
\* validation shutdown can still race with the consuming RMW call.
Validate ==
    /\ pc = "released"
    /\ pc' = IF active THEN "accepted" ELSE IF ReturnRejected THEN "return" ELSE "dispose"
    /\ UNCHANGED <<origin, active, moved, deleter, consumed, returned, deleted>>
Submit(error) ==
    /\ pc = "accepted" /\ consumed' = consumed + 1
    /\ pc' = IF error /\ RetryError THEN "return" ELSE "dispose"
    /\ UNCHANGED <<origin, active, moved, deleter, returned, deleted>>
Return ==
    /\ pc = "return" /\ returned' = IF active \/ AllowReturn THEN returned + 1 ELSE returned
    /\ pc' = IF deleter = "unset" THEN "done" ELSE "dispose"
    /\ UNCHANGED <<origin, active, moved, deleter, consumed, deleted>>
Dispose ==
    /\ pc = "dispose" /\ pc' = "done"
    /\ deleted' = IF deleter = "allocator" THEN deleted + 1 ELSE deleted
    /\ UNCHANGED <<origin, active, moved, deleter, consumed, returned>>

Step == Move \/ SelectPublish \/ Destroy \/ Release \/ Validate
        \/ Submit(TRUE) \/ Submit(FALSE) \/ Return \/ Dispose
Next == Shutdown \/ Step \/ (pc = "done" /\ UNCHANGED vars)
Spec == Init /\ [][Next]_vars /\ WF_vars(Step)

\* Alternative application contract. The application drains this loan before
\* requesting shutdown. Require shutdown to occur so it cannot be skipped.
StrictShutdown == pc = "done" /\ Shutdown
StrictNext == Step \/ StrictShutdown \/ (~active /\ UNCHANGED vars)
StrictSpec == Init /\ [][StrictNext]_vars /\ WF_vars(Step) /\ WF_vars(StrictShutdown)
DrainedAtShutdown == ~active => pc = "done"
ShutsDown == <>(~active)

RightOwner == IF origin = "rmw" THEN deleted = 0 ELSE consumed + returned = 0
AtMostOnce == consumed + returned + deleted <= 1
Settled == pc = "done" => consumed + returned + deleted = 1
Completes == <>(pc = "done")
========================================================================
