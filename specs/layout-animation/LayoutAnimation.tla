--------------------------- MODULE LayoutAnimation ---------------------------
(***************************************************************************)
(* Explicit layout-animation view lifecycle (docs/DESIGN.md §5.4).         *)
(*                                                                         *)
(* Prevents #8422 (NPE in dispatchGetDisplayList during exiting) and       *)
(* #7493 (entering crash) by making ownership of the native view explicit: *)
(* during Exiting and Detached, Reanimated exclusively owns the view until *)
(* removal completes; RN never double-removes or reads a removed view.     *)
(*                                                                         *)
(*   Unmounted -> Entering -> Active -> Transitioning -> Active            *)
(*   Unmounted -> Active                                                   *)
(*   Active -> Exiting -> Detached -> Removed                              *)
(*   Active -> Removed                                                     *)
(*   Entering -> Exiting -> Detached -> Removed                            *)
(*                                                                         *)
(* Expected result: TLC finds no violation; all actions covered.           *)
(***************************************************************************)
EXTENDS Naturals

VARIABLES
  state,    \* "Unmounted" | "Entering" | "Active" | "Transitioning" | "Exiting" | "Detached" | "Removed"
  owner,    \* "none" | "rn" | "reanimated"
  removed   \* 0..1 (counts removals; must never exceed 1)

vars == <<state, owner, removed>>

Init ==
  /\ state = "Unmounted"
  /\ owner = "none"
  /\ removed = 0

MountWithEntering ==
  /\ state = "Unmounted"
  /\ state' = "Entering"
  /\ owner' = "rn"
  /\ UNCHANGED removed

MountDirect ==
  /\ state = "Unmounted"
  /\ state' = "Active"
  /\ owner' = "rn"
  /\ UNCHANGED removed

EnteringFinish ==
  /\ state = "Entering"
  /\ state' = "Active"
  /\ UNCHANGED <<owner, removed>>

StartLayoutTransition ==
  /\ state = "Active"
  /\ state' = "Transitioning"
  /\ UNCHANGED <<owner, removed>>

FinishLayoutTransition ==
  /\ state = "Transitioning"
  /\ state' = "Active"
  /\ UNCHANGED <<owner, removed>>

StartExiting ==
  /\ state \in {"Entering", "Active", "Transitioning"}
  /\ state' = "Exiting"
  /\ owner' = "reanimated"
  /\ UNCHANGED removed

DetachExitedView ==
  /\ state = "Exiting"
  /\ owner = "reanimated"
  /\ state' = "Detached"
  /\ UNCHANGED <<owner, removed>>

RemoveDetachedView ==
  /\ state = "Detached"
  /\ owner = "reanimated"
  /\ removed = 0
  /\ state' = "Removed"
  /\ owner' = "none"
  /\ removed' = 1

RemoveDirect ==
  /\ state \in {"Active", "Transitioning"}
  /\ owner = "rn"
  /\ removed = 0
  /\ state' = "Removed"
  /\ owner' = "none"
  /\ removed' = 1

Done ==
  /\ state = "Removed"
  /\ owner = "none"
  /\ removed = 1
  /\ UNCHANGED vars

Next ==
  \/ MountWithEntering
  \/ MountDirect
  \/ EnteringFinish
  \/ StartLayoutTransition
  \/ FinishLayoutTransition
  \/ StartExiting
  \/ DetachExitedView
  \/ RemoveDetachedView
  \/ RemoveDirect
  \/ Done

Spec ==
  Init
  /\ [][Next]_vars
  /\ WF_vars(DetachExitedView)
  /\ WF_vars(RemoveDetachedView)

TypeOK ==
  /\ state \in {"Unmounted", "Entering", "Active", "Transitioning", "Exiting", "Detached", "Removed"}
  /\ owner \in {"none", "rn", "reanimated"}
  /\ removed \in 0..1

ExclusiveOwnership ==
  /\ (state \in {"Exiting", "Detached"}) => (owner = "reanimated")
  /\ (state \in {"Entering", "Active", "Transitioning"}) => (owner = "rn")
  /\ (state \in {"Unmounted", "Removed"}) => (owner = "none")

NeverRemovedTwice ==
  /\ (state = "Removed") <=> (removed = 1)

ExitingReachesRemoved ==
  (state = "Exiting") ~> (state = "Removed")

LegalTransitions ==
  [][ \/ state' = state
      \/ <<state, state'>> \in {
            <<"Unmounted", "Entering">>,
            <<"Unmounted", "Active">>,
            <<"Entering", "Active">>,
            <<"Entering", "Exiting">>,
            <<"Active", "Transitioning">>,
            <<"Active", "Exiting">>,
            <<"Active", "Removed">>,
            <<"Transitioning", "Active">>,
            <<"Transitioning", "Exiting">>,
            <<"Transitioning", "Removed">>,
            <<"Exiting", "Detached">>,
            <<"Detached", "Removed">>
          } ]_state
=============================================================================
