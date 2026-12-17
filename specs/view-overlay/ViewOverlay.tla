----------------------------- MODULE ViewOverlay -----------------------------
(***************************************************************************)
(* Single-writer animated props overlay with generation-checked view       *)
(* handles (docs/DESIGN.md §5.4).                                          *)
(*                                                                         *)
(* Prevents:                                                               *)
(*  - Writes to unmounted views (#10280 log flood / ANR)                   *)
(*  - Concurrent writes between React commit and direct UI flush           *)
(*  - Re-entrant view-tree flushes inside native event callbacks (Glide)   *)
(*  - Settled animated values reset by a later Fabric re-commit (#9635)    *)
(*                                                                         *)
(*   Unmounted --mount--> Mounted --stage--> Dirty --flush--> Mounted      *)
(*   Dirty --settle--> Settled --commitMerge--> Mounted                    *)
(*   Mounted|Dirty|Settled --unmount (gen++)--> Unmounted                  *)
(*                                                                         *)
(* Expected result: TLC finds no violation; all actions covered.           *)
(***************************************************************************)
EXTENDS Naturals

CONSTANT MaxGen, MaxEvents

VARIABLES
  state,          \* "Unmounted" | "Mounted" | "Dirty" | "Flushing" | "Settled"
  gen,            \* 0..MaxGen (bumped on each mount/unmount)
  stagedGen,      \* 0..MaxGen (generation of pending overlay update)
  writer,         \* "none" | "frame" | "commit"
  inEvent,        \* BOOLEAN (inside native event dispatch)
  events,         \* 0..MaxEvents (bounded event count)
  droppedStale    \* 0..MaxEvents (stale updates dropped cleanly)

vars == <<state, gen, stagedGen, writer, inEvent, events, droppedStale>>

Init ==
  /\ state = "Unmounted"
  /\ gen = 0
  /\ stagedGen = 0
  /\ writer = "none"
  /\ inEvent = FALSE
  /\ events = 0
  /\ droppedStale = 0

Mount ==
  /\ state = "Unmounted"
  /\ writer = "none"
  /\ gen < MaxGen
  /\ state' = "Mounted"
  /\ gen' = gen + 1
  /\ UNCHANGED <<stagedGen, writer, inEvent, events, droppedStale>>

\* Stage an overlay update (may happen during an event callback; never flushes inline).
StageUpdate ==
  /\ state \in {"Mounted", "Dirty", "Settled"}
  /\ writer = "none"
  /\ events < MaxEvents
  /\ events' = events + 1
  /\ state' = "Dirty"
  /\ stagedGen' = gen
  /\ UNCHANGED <<gen, writer, inEvent, droppedStale>>

\* Native event arrives on the UI thread (serialized with frame flushes; cannot flush inline).
EnterEvent ==
  /\ ~inEvent
  /\ writer = "none"
  /\ events < MaxEvents
  /\ inEvent' = TRUE
  /\ events' = events + 1
  /\ UNCHANGED <<state, gen, stagedGen, writer, droppedStale>>

ExitEvent ==
  /\ inEvent
  /\ inEvent' = FALSE
  /\ UNCHANGED <<state, gen, stagedGen, writer, events, droppedStale>>

\* Frame boundary flush: only when not in event callback and no other writer active.
BeginFrameFlush ==
  /\ state = "Dirty"
  /\ writer = "none"
  /\ ~inEvent
  /\ stagedGen = gen
  /\ state' = "Flushing"
  /\ writer' = "frame"
  /\ UNCHANGED <<gen, stagedGen, inEvent, events, droppedStale>>

CompleteFrameFlush ==
  /\ state = "Flushing"
  /\ writer = "frame"
  /\ state' = "Mounted"
  /\ writer' = "none"
  /\ UNCHANGED <<gen, stagedGen, inEvent, events, droppedStale>>

\* Animation settles: mark settled so commit merge writes final value back to React.
Settle ==
  /\ state = "Dirty"
  /\ writer = "none"
  /\ stagedGen = gen
  /\ state' = "Settled"
  /\ UNCHANGED <<gen, stagedGen, writer, inEvent, events, droppedStale>>

\* React commit merges settled overlay (single writer: commit).
CommitMerge ==
  /\ state = "Settled"
  /\ writer = "none"
  /\ state' = "Mounted"
  /\ UNCHANGED <<gen, stagedGen, writer, inEvent, events, droppedStale>>

\* Unmount view: bumps generation; any staged update for old generation becomes stale.
Unmount ==
  /\ state \in {"Mounted", "Dirty", "Settled"}
  /\ writer = "none"
  /\ gen < MaxGen
  /\ state' = "Unmounted"
  /\ gen' = gen + 1
  /\ UNCHANGED <<stagedGen, writer, inEvent, events, droppedStale>>

\* Stale update targeting an old generation is dropped and counted, never applied.
DropStale ==
  /\ state = "Unmounted"
  /\ stagedGen # gen
  /\ droppedStale < MaxEvents
  /\ droppedStale' = droppedStale + 1
  /\ stagedGen' = gen
  /\ UNCHANGED <<state, gen, writer, inEvent, events>>

Done ==
  /\ state = "Unmounted"
  /\ gen = MaxGen
  /\ ~inEvent
  /\ writer = "none"
  /\ UNCHANGED vars

Next ==
  \/ Mount
  \/ StageUpdate
  \/ EnterEvent
  \/ ExitEvent
  \/ BeginFrameFlush
  \/ CompleteFrameFlush
  \/ Settle
  \/ CommitMerge
  \/ Unmount
  \/ DropStale
  \/ Done

Spec == Init /\ [][Next]_vars /\ WF_vars(CompleteFrameFlush)

TypeOK ==
  /\ state \in {"Unmounted", "Mounted", "Dirty", "Flushing", "Settled"}
  /\ gen \in 0..MaxGen
  /\ stagedGen \in 0..MaxGen
  /\ writer \in {"none", "frame", "commit"}
  /\ inEvent \in BOOLEAN
  /\ events \in 0..MaxEvents
  /\ droppedStale \in 0..MaxEvents

NoWriteToUnmounted ==
  (state = "Flushing") => (writer = "frame" /\ stagedGen = gen)

NeverFlushInEvent ==
  (state = "Flushing") => ~inEvent

FlushCompletes ==
  (state = "Flushing") ~> (state = "Mounted")

LegalTransitions ==
  [][ \/ state' = state
      \/ <<state, state'>> \in {
            <<"Unmounted", "Mounted">>,
            <<"Mounted", "Dirty">>,
            <<"Mounted", "Unmounted">>,
            <<"Dirty", "Flushing">>,
            <<"Dirty", "Settled">>,
            <<"Dirty", "Unmounted">>,
            <<"Flushing", "Mounted">>,
            <<"Settled", "Dirty">>,
            <<"Settled", "Mounted">>,
            <<"Settled", "Unmounted">>
          } ]_state
=============================================================================
