--------------------------- MODULE MapperLifecycle ---------------------------
(***************************************************************************)
(* Explicit UI-thread mapper lifecycle with per-mapper fault isolation     *)
(* (docs/DESIGN.md §5.5 and docs/PRINCIPLES.md P1/P3).                     *)
(*                                                                         *)
(* Prevents:                                                               *)
(*  - Uncaught user worklet errors crashing the entire UI runtime (#9524)  *)
(*  - Stopped/unmounted mappers running or leaking                         *)
(*  - Re-entrant execution of the same mapper                              *)
(*                                                                         *)
(*   Registered --markDirty--> Dirty --beginRun--> Running                 *)
(*   Running --succeed--> Registered                                       *)
(*   Running --fault--> Faulted (disabled; keeps last good props)          *)
(*   Registered|Dirty|Faulted --stop--> Stopped                            *)
(*   Running --stopRequested--> Stopping --finish--> Stopped               *)
(*                                                                         *)
(* Expected result: TLC finds no violation; all actions covered.           *)
(***************************************************************************)
EXTENDS Naturals

CONSTANT MaxRuns

VARIABLES
  state,     \* "Registered" | "Dirty" | "Running" | "Stopping" | "Faulted" | "Stopped"
  runs,      \* 0..MaxRuns
  faults     \* 0..1

vars == <<state, runs, faults>>

Init ==
  /\ state = "Registered"
  /\ runs = 0
  /\ faults = 0

MarkDirty ==
  /\ state = "Registered"
  /\ runs < MaxRuns
  /\ state' = "Dirty"
  /\ UNCHANGED <<runs, faults>>

BeginRun ==
  /\ state = "Dirty"
  /\ runs < MaxRuns
  /\ state' = "Running"
  /\ runs' = runs + 1
  /\ UNCHANGED faults

RunSucceed ==
  /\ state = "Running"
  /\ state' = "Registered"
  /\ UNCHANGED <<runs, faults>>

RunFault ==
  /\ state = "Running"
  /\ faults = 0
  /\ state' = "Faulted"
  /\ faults' = 1
  /\ UNCHANGED runs

StopIdle ==
  /\ state \in {"Registered", "Dirty", "Faulted"}
  /\ state' = "Stopped"
  /\ UNCHANGED <<runs, faults>>

StopWhileRunning ==
  /\ state = "Running"
  /\ state' = "Stopping"
  /\ UNCHANGED <<runs, faults>>

FinishStopping ==
  /\ state = "Stopping"
  /\ state' = "Stopped"
  /\ UNCHANGED <<runs, faults>>

Done ==
  /\ state = "Stopped"
  /\ UNCHANGED vars

Next ==
  \/ MarkDirty
  \/ BeginRun
  \/ RunSucceed
  \/ RunFault
  \/ StopIdle
  \/ StopWhileRunning
  \/ FinishStopping
  \/ Done

Spec ==
  Init
  /\ [][Next]_vars
  /\ WF_vars(RunSucceed)
  /\ WF_vars(FinishStopping)

TypeOK ==
  /\ state \in {"Registered", "Dirty", "Running", "Stopping", "Faulted", "Stopped"}
  /\ runs \in 0..MaxRuns
  /\ faults \in 0..1

FaultedNeverRuns ==
  (faults = 1) => (state \in {"Faulted", "Stopped"})

StoppingCompletes ==
  (state = "Stopping") ~> (state = "Stopped")

LegalTransitions ==
  [][ \/ state' = state
      \/ <<state, state'>> \in {
            <<"Registered", "Dirty">>,
            <<"Registered", "Stopped">>,
            <<"Dirty", "Running">>,
            <<"Dirty", "Stopped">>,
            <<"Running", "Registered">>,
            <<"Running", "Faulted">>,
            <<"Running", "Stopping">>,
            <<"Stopping", "Stopped">>,
            <<"Faulted", "Stopped">>
          } ]_state
=============================================================================
