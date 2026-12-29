------------------------- MODULE BufferHandoff -------------------------
EXTENDS Naturals, FiniteSets
CONSTANT Fault
ASSUME Fault \in {"none", "trustHint", "charge", "alias", "ignoreHint"}

\* Two concurrent application loans on one writer. One unit of outstanding
\* staging capacity. A published frame has its own lifetime and budget.
Loans == 1..2
Blank == [stage |-> "new", reserved |-> FALSE, hinted |-> FALSE,
          same |-> FALSE, small |-> FALSE, path |-> "none"]
VARIABLES loan, charged
vars == <<loan, charged>>
Init == loan = [i \in Loans |-> Blank] /\ charged = {}

\* An automatic attempt or a subsequent explicit request. A refusal can
\* still leave a usable ordinary CPU vector. Only a verified pool allocation
\* enters charged. The application exclusively owns the attached field.
Reserve(i, explicit) ==
    /\ loan[i].stage = "new" /\ ~loan[i].reserved /\ charged = {}
    /\ loan' = [loan EXCEPT ![i].reserved = TRUE, ![i].same = TRUE,
                          ![i].hinted = explicit]
    /\ charged' = charged \cup {i}
Confirm(i) ==
    /\ loan[i].stage = "new" /\ loan[i].reserved /\ ~loan[i].hinted
    /\ loan' = [loan EXCEPT ![i].hinted = TRUE]
    /\ UNCHANGED charged

\* Growth, replacement or backend conversion can invalidate the reservation.
Fill(i, replace, small) ==
    /\ loan[i].stage = "new"
    /\ loan' = [loan EXCEPT ![i].stage = "filled", ![i].small = small,
                          ![i].same = @ /\ ~replace]
    /\ UNCHANGED charged

\* Extract under loan_mutex. No later request on this loan can succeed.
Extract(i, publish) ==
    /\ loan[i].stage = "filled" \/ (~publish /\ loan[i].stage = "new")
    /\ loan' = [loan EXCEPT ![i].stage = IF publish THEN "sending" ELSE "cleanup"]
    /\ charged' = IF Fault = "charge" THEN charged \ {i} ELSE charged

Send(i) ==
    LET x == loan[i]
        eligible == x.same \/ (Fault = "trustHint" /\ x.hinted)
        transfer == eligible /\ (~x.small \/ (x.hinted /\ Fault # "ignoreHint"))
    IN  /\ x.stage = "sending"
        /\ loan' = [loan EXCEPT ![i].stage = "cleanup",
                     ![i].path = IF transfer THEN "move" ELSE "copy",
                     ![i].same = x.same /\ (~transfer \/ Fault = "alias")]
        /\ UNCHANGED charged

\* Admission can fail before a frame reaches a reader.
Reject(i) ==
    /\ loan[i].stage = "sending"
    /\ loan' = [loan EXCEPT ![i].stage = "cleanup"]
    /\ UNCHANGED charged

Destroy(i) ==
    /\ loan[i].stage = "cleanup"
    /\ loan' = [loan EXCEPT ![i].stage = "done", ![i].same = FALSE]
    /\ charged' = charged \ {i}

Step == \E i \in Loans :
    \/ Confirm(i) \/ Send(i) \/ Reject(i) \/ Destroy(i)
    \/ \E b \in BOOLEAN : Reserve(i,b) \/ Extract(i,b)
    \/ \E a,b \in BOOLEAN : Fill(i,a,b)
Done == \A i \in Loans : loan[i].stage = "done"
Next == Step \/ (Done /\ UNCHANGED vars)
Spec == Init /\ [][Next]_vars /\ WF_vars(Step)

Budget == /\ Cardinality(charged) <= 1
          /\ charged = {i \in Loans : loan[i].reserved /\ loan[i].stage # "done"}
NoAlias == \A i \in Loans : loan[i].path = "move" => ~loan[i].same
\* Check the pre-state at the instant a frame acquires storage.
SafeMove == \A i \in Loans :
    (loan[i].stage = "sending" /\ loan'[i].path = "move") => loan[i].same
Faithful == \A i \in Loans :
    (loan[i].stage = "sending" /\ loan[i].same /\ loan[i].hinted) => loan'[i].path # "copy"
Provenance == [][SafeMove]_vars
HonorsHint == [][Faithful]_vars
Drains == <>(Done /\ charged = {})
========================================================================
