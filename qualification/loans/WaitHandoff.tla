---------------------------- MODULE WaitHandoff ----------------------------
EXTENDS Naturals
CONSTANTS Adaptive, Reuse, Fault
VARIABLES pc, sample, token, stopped, deadline, recent, cached, claims
vars == <<pc, sample, token, stopped, deadline, recent, cached, claims>>

\* One non-expiring sample, one worker and one competing wait. A caller
\* may have no deadline. A stale token can survive a previous wait.
Init ==
  /\ pc = "outside" /\ sample = "empty" /\ token \in BOOLEAN
  /\ stopped = FALSE /\ cached = FALSE /\ claims = 0
  /\ deadline \in {"none", "pending"}
  /\ recent \in (IF Adaptive THEN BOOLEAN ELSE {FALSE})

Ready == stopped \/ sample = "queued"
Locked == pc = "checked" /\ Fault # "unlock"
Waiting == pc \in {"poll", "recheck", "checked"}
Done == pc \in {"ok", "timeout"}

Publish ==
  /\ sample = "empty" /\ ~stopped /\ sample' = "route"
  /\ UNCHANGED <<pc, token, stopped, deadline, recent, cached, claims>>

\* The executor can be absent indefinitely. Admission itself needs the
\* context lock. A worker can acquire a route before it gets that lock.
Acquire ==
  /\ sample = "route" /\ (Fault # "dependent" \/ pc # "outside")
  /\ sample' = "worker" /\ claims' = claims + 1
  /\ UNCHANGED <<pc, token, stopped, deadline, recent, cached>>
Admit ==
  /\ sample = "worker" /\ ~Locked /\ sample' = "queued"
  /\ token' = (token \/ (Waiting /\ Fault # "silent"))
  /\ UNCHANGED <<pc, stopped, deadline, recent, cached, claims>>
Stop ==
  /\ ~Locked /\ ~stopped /\ stopped' = TRUE
  /\ token' = (token \/ (Waiting /\ Fault # "quietStop"))
  /\ UNCHANGED <<pc, sample, deadline, recent, cached, claims>>
Expire ==
  /\ deadline = "pending" /\ deadline' = "expired"
  /\ UNCHANGED <<pc, sample, token, stopped, recent, cached, claims>>

\* Registration, token drain and predicate check share the context lock.
Register ==
  /\ pc = "outside" /\ pc' = "checked" /\ cached' = Ready /\ token' = FALSE
  /\ UNCHANGED <<sample, stopped, deadline, recent, claims>>
Poll ==
  /\ pc = "checked" /\ pc' = "poll"
  /\ cached' = (IF Reuse THEN cached ELSE Ready)
  /\ UNCHANGED <<sample, token, stopped, deadline, recent, claims>>

\* A readable route may be won by either receiver. An executor doing
\* admission omits its own signal and must recheck before sleeping again.
Direct ==
  /\ pc = "poll"
  /\ (sample = "route" \/ (Fault = "double" /\ sample = "worker"))
  /\ sample' = "queued" /\ claims' = claims + 1 /\ pc' = "recheck"
  /\ UNCHANGED <<token, stopped, deadline, recent, cached>>
Wake ==
  /\ pc = "poll" /\ (cached \/ token \/ deadline = "expired" \/ recent)
  /\ pc' = IF Fault = "early" /\ recent THEN "timeout" ELSE "recheck"
  /\ token' = FALSE /\ UNCHANGED <<sample, stopped, deadline, recent, cached, claims>>
Cool ==
  /\ recent /\ recent' = FALSE
  /\ UNCHANGED <<pc, sample, token, stopped, deadline, cached, claims>>
Check ==
  /\ pc = "recheck" /\ cached' = Ready
  /\ pc' = IF Ready THEN "ok" ELSE IF deadline = "expired" THEN "timeout" ELSE "checked"
  /\ UNCHANGED <<sample, token, stopped, deadline, recent, claims>>

Executor == Poll \/ Direct \/ Wake \/ Check
Next == Publish \/ Acquire \/ Admit \/ Stop \/ Expire \/ Register \/ Executor \/ Cool
        \/ ((Done \/ stopped \/ pc = "outside") /\ UNCHANGED vars)
Spec == Init /\ [][Next]_vars /\ WF_vars(Acquire) /\ WF_vars(Admit)
             /\ WF_vars(Executor) /\ WF_vars(Cool) /\ WF_vars(Expire)

Fresh == (Reuse /\ pc = "checked") => cached = Ready
Once == claims <= 1
Deadline == pc = "timeout" => deadline = "expired"
Sound == pc = "ok" => Ready
Progress == (Waiting /\ sample = "queued") ~> (pc = "ok")
Shutdown == (Waiting /\ stopped) ~> (pc = "ok")
Independent == (sample = "route" /\ ~stopped) ~> (sample = "queued" \/ stopped)
Timed == (Waiting /\ deadline # "none") ~> Done
=============================================================================
