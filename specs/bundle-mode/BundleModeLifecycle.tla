------------------------ MODULE BundleModeLifecycle ------------------------
(* Explicit state machine for Bundle Mode runtime boot, job queuing, reload,
   and teardown (P1, P7).

   Guarantees:
   - No worklet or mapper job ever executes before the Hermes bytecode bundle
     is loaded and initialized (NoJobBeforeBundleReady).
   - Jobs queued during LoadingBundle are drained once Ready or discarded cleanly
     on load failure / teardown.
   - RN reload drains in-flight work, clears old bundle state, and transitions
     back to LoadingBundle cleanly without orphan executions.
   - Destroyed is terminal: no thread, no running jobs, no queued jobs. *)

EXTENDS Naturals

CONSTANTS MaxJobs

VARIABLES
  state,         \* "Created" | "LoadingBundle" | "Ready" | "Reloading" | "Destroyed"
  threadAlive,   \* BOOLEAN
  bundleLoaded,  \* BOOLEAN
  queuedJobs,    \* 0..MaxJobs
  runningJobs    \* 0..1 (single-threaded Hermes runtime)

vars == <<state, threadAlive, bundleLoaded, queuedJobs, runningJobs>>

States == {"Created", "LoadingBundle", "Ready", "Reloading", "Destroyed"}

TypeOK ==
  /\ state \in States
  /\ threadAlive \in BOOLEAN
  /\ bundleLoaded \in BOOLEAN
  /\ queuedJobs \in 0..MaxJobs
  /\ runningJobs \in 0..1

Init ==
  /\ state = "Created"
  /\ threadAlive = FALSE
  /\ bundleLoaded = FALSE
  /\ queuedJobs = 0
  /\ runningJobs = 0

\* Start runtime thread and begin loading the precompiled worklet bytecode bundle.
StartBundleLoad ==
  /\ state = "Created"
  /\ state' = "LoadingBundle"
  /\ threadAlive' = TRUE
  /\ UNCHANGED <<bundleLoaded, queuedJobs, runningJobs>>

\* Callers may enqueue jobs while the bundle is loading or once Ready.
EnqueueJob ==
  /\ state \in {"LoadingBundle", "Ready"}
  /\ queuedJobs < MaxJobs
  /\ queuedJobs' = queuedJobs + 1
  /\ UNCHANGED <<state, threadAlive, bundleLoaded, runningJobs>>

\* Bundle finished loading and initializing globals/module registry atomically.
BundleLoadSucceed ==
  /\ state = "LoadingBundle"
  /\ state' = "Ready"
  /\ bundleLoaded' = TRUE
  /\ UNCHANGED <<threadAlive, queuedJobs, runningJobs>>

\* Bundle failed to load: discard queued jobs and tear down cleanly.
BundleLoadFail ==
  /\ state = "LoadingBundle"
  /\ state' = "Destroyed"
  /\ threadAlive' = FALSE
  /\ bundleLoaded' = FALSE
  /\ queuedJobs' = 0
  /\ runningJobs' = 0

\* Begin running one queued job (only legal in Ready and when runtime is idle).
BeginJob ==
  /\ state = "Ready"
  /\ queuedJobs > 0
  /\ runningJobs = 0
  /\ queuedJobs' = queuedJobs - 1
  /\ runningJobs' = 1
  /\ UNCHANGED <<state, threadAlive, bundleLoaded>>

\* Finish the currently running job.
FinishJob ==
  /\ state \in {"Ready", "Reloading"}
  /\ runningJobs = 1
  /\ runningJobs' = 0
  /\ UNCHANGED <<state, threadAlive, bundleLoaded, queuedJobs>>

\* RN reload requested while Ready: reject new jobs, drain in-flight job.
BeginReload ==
  /\ state = "Ready"
  /\ state' = "Reloading"
  /\ queuedJobs' = 0
  /\ UNCHANGED <<threadAlive, bundleLoaded, runningJobs>>

\* Reload completes once in-flight job finishes: unload old bundle and reload.
CompleteReload ==
  /\ state = "Reloading"
  /\ runningJobs = 0
  /\ state' = "LoadingBundle"
  /\ bundleLoaded' = FALSE
  /\ UNCHANGED <<threadAlive, queuedJobs, runningJobs>>

\* Teardown requested from any live state when no job is mid-execution.
Destroy ==
  /\ state \in {"Created", "LoadingBundle", "Ready", "Reloading"}
  /\ runningJobs = 0
  /\ state' = "Destroyed"
  /\ threadAlive' = FALSE
  /\ bundleLoaded' = FALSE
  /\ queuedJobs' = 0
  /\ UNCHANGED <<runningJobs>>

Done ==
  /\ state = "Destroyed"
  /\ UNCHANGED vars

Next ==
  \/ StartBundleLoad
  \/ EnqueueJob
  \/ BundleLoadSucceed
  \/ BundleLoadFail
  \/ BeginJob
  \/ FinishJob
  \/ BeginReload
  \/ CompleteReload
  \/ Destroy
  \/ Done

Spec == Init /\ [][Next]_vars

\* --- Safety invariants ---

NoJobBeforeBundleReady ==
  runningJobs > 0 => (bundleLoaded /\ state \in {"Ready", "Reloading"})

BundleLoadedMatchesState ==
  bundleLoaded <=> (state \in {"Ready", "Reloading"})

NoOrphanAfterDestroy ==
  state = "Destroyed" => (~threadAlive /\ ~bundleLoaded /\ queuedJobs = 0 /\ runningJobs = 0)

ThreadAliveMatchesState ==
  threadAlive <=> (state \in {"LoadingBundle", "Ready", "Reloading"})

=============================================================================
