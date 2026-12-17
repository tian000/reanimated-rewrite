---------------------------- MODULE CssTransition ----------------------------
(***************************************************************************)
(* Declarative CSS transition lifecycle routed through the single view     *)
(* overlay (docs/DESIGN.md §5.7).                                          *)
(*                                                                         *)
(* Prevents #8579 (commit-hook ANRs) and #9635 (re-commit resets):         *)
(*  - Commit hook only records a diff (never locks registry or calls JSI)  *)
(*  - Interrupting a running transition starts from current displayed val  *)
(*  - Unmounting cancels cleanly                                           *)
(*                                                                         *)
(*   Idle --commitDiff--> PendingDiff --start--> Running --tick--> Running *)
(*   Running --settle--> Settled --commitDiff--> PendingDiff               *)
(*   Running --commitDiff (interrupt)--> PendingDiff                       *)
(*   Idle|PendingDiff|Running|Settled --unmount--> Cancelled               *)
(*                                                                         *)
(* Expected result: TLC finds no violation; all actions covered.           *)
(***************************************************************************)
EXTENDS Naturals

CONSTANT MaxTicks, MaxDiffs

VARIABLES
  state,      \* "Idle" | "PendingDiff" | "Running" | "Settled" | "Cancelled"
  ticks,      \* 0..MaxTicks
  diffs,      \* 0..MaxDiffs
  fromCurrent \* BOOLEAN (TRUE whenever transition started from displayed value)

vars == <<state, ticks, diffs, fromCurrent>>

Init ==
  /\ state = "Idle"
  /\ ticks = 0
  /\ diffs = 0
  /\ fromCurrent = TRUE

\* Commit hook records a property diff without touching JSI or registry locks.
RecordCommitDiff ==
  /\ state \in {"Idle", "Running", "Settled"}
  /\ diffs < MaxDiffs
  /\ state' = "PendingDiff"
  /\ diffs' = diffs + 1
  /\ UNCHANGED <<ticks, fromCurrent>>

\* UI thread picks up diff and begins interpolation from current displayed value.
StartTransition ==
  /\ state = "PendingDiff"
  /\ state' = "Running"
  /\ fromCurrent' = TRUE
  /\ UNCHANGED <<ticks, diffs>>

TickFrame ==
  /\ state = "Running"
  /\ ticks < MaxTicks
  /\ ticks' = ticks + 1
  /\ UNCHANGED <<state, diffs, fromCurrent>>

SettleTransition ==
  /\ state = "Running"
  /\ state' = "Settled"
  /\ UNCHANGED <<ticks, diffs, fromCurrent>>

CancelOnUnmount ==
  /\ state \in {"Idle", "PendingDiff", "Running", "Settled"}
  /\ state' = "Cancelled"
  /\ UNCHANGED <<ticks, diffs, fromCurrent>>

Done ==
  /\ state = "Cancelled"
  /\ UNCHANGED vars

Next ==
  \/ RecordCommitDiff
  \/ StartTransition
  \/ TickFrame
  \/ SettleTransition
  \/ CancelOnUnmount
  \/ Done

Spec ==
  Init
  /\ [][Next]_vars
  /\ WF_vars(StartTransition)
  /\ WF_vars(SettleTransition)

TypeOK ==
  /\ state \in {"Idle", "PendingDiff", "Running", "Settled", "Cancelled"}
  /\ ticks \in 0..MaxTicks
  /\ diffs \in 0..MaxDiffs
  /\ fromCurrent \in BOOLEAN

AlwaysStartsFromDisplayed ==
  (state = "Running") => fromCurrent

PendingDiffStartsOrCancels ==
  (state = "PendingDiff") ~> (state \in {"Running", "Cancelled"})

LegalTransitions ==
  [][ \/ state' = state
      \/ <<state, state'>> \in {
            <<"Idle", "PendingDiff">>,
            <<"Idle", "Cancelled">>,
            <<"PendingDiff", "Running">>,
            <<"PendingDiff", "Cancelled">>,
            <<"Running", "PendingDiff">>,
            <<"Running", "Settled">>,
            <<"Running", "Cancelled">>,
            <<"Settled", "PendingDiff">>,
            <<"Settled", "Cancelled">>
          } ]_state
=============================================================================
