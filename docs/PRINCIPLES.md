# Architectural Principles

These eight principles govern every line of `reanimated-rewrite` — a clean-room, unified C++20 rewrite of `react-native-worklets` (0.14.0) and `react-native-reanimated` (4.8.0) with **Bundle Mode supported from day 1**.

Every principle names the rule, the failure class it prevents, and the check that enforces it.

---

## P1. Explicit, TLA+-verified state machines before code

**Rule.** Every component whose behavior depends on history or concurrent interleavings is one explicit state machine, specified in TLA+ (`specs/`) and verified with TLC (`specs/check.sh`, `-coverage 1`, zero dead actions) **before** its C++ is written:

- Runtime lifecycle & Bundle Mode initialization (`Created → LoadingBundle → Ready → Aborting → Destroyed`)
- Runtime ownership & reentry
- Release and wake queues
- Async cross-runtime calls
- Shareable hosts & synchronizables
- UI run loop and frame callbacks
- View props overlay (`Unmounted → Mounted → Dirty → Flushing → Settled`)
- Layout animation view ownership (`Unmounted → Entering → Active → Transitioning → Exiting → Detached → Removed`)
- Mapper lifecycle & fault isolation (`Idle → Dirty → Running → Faulted / Stopped`)
- CSS transition lifecycle & interruption

Concretely:
- **One `enum class` holds the state.** Derive predicates from it; never store independent boolean flags (`alive`, `aborted`, `loaded`, `stop`).
- **One transition function changes it** under one lock (or one atomic CAS for single-variable machines) and asserts that `(from, event) → to` is in the spec's legal-transition table.
- **Check-then-act is a single transition.** Unreachable states fail loudly.

**Enforced by:** `specs/check.sh`, C++ transition-table unit tests per machine, and seeded Deterministic Simulation Testing (DST) under TSan.

---

## P2. TigerStyle everywhere

**Rule.** Follow TigerStyle (see `docs/STYLE.md`) across every C++20 module, test, and harness:

1. **Priority order: Safety → Performance → Developer Experience.** Never trade an invariant for convenience.
2. **Paired assertions & negative-space invariants:** Assert preconditions, postconditions, bounds, handle generations, state-machine invariants, and "no lock held on JSI entry." Never silently continue in an impossible state.
3. **Explicit upper bounds on everything:** Every queue, cache, batch, frame payload, recursion depth, and loop has a named `constexpr` upper bound. No unbounded queues, registries, recursion, or loops.
4. **Zero-churn hot paths:** Prefer flat contiguous buffers, slab/arena allocation, and reusable per-frame batches over per-node heap allocation inside vsync ticks or commit hooks. Report native memory to Hermes via `setExternalMemoryPressure`.
5. **Small, explicit, compiler-checked code:** Keep functions focused (~70-line soft limit), flat control flow, fixed-width integers (`int32_t`, `uint32_t`, `uint64_t`) with explicit units (`timestampMs`, `byteOffset`, `budgetUs`), and exhaustive `switch` over every `enum class` (no catch-all `default:`).
6. **Strict compiler flags on every target** (desktop, iOS, Android):
   `-Wall -Wextra -Werror -Wthread-safety -Wswitch-enum -Wshadow -Wimplicit-fallthrough`.
7. **Deterministic Simulation Testing (DST):** Run a seeded C++ simulator that drives randomized interleavings of commits, native events, view unmounts, layout exits, mapper runs/faults, CSS interruptions, and cross-runtime/bundle-mode calls against the real C++ core — asserting every invariant after every step, reproducible from a single 64-bit seed.

**Enforced by:** compiler flags (`-Werror`), Clang TSA, C++ unit tests, and `host/` DST under Release, ASan+UBSan, and TSan.

---

## P3. Unified C++20 core, no raw runtime leaks

**Rule.** Build one unified native C++20 core (`packages/core/`) serving two drop-in JS packages (`packages/react-native-worklets/` and `packages/react-native-reanimated/`).

- Reanimated talks to the Worklets runtime through typed C++ core APIs, **never** by borrowing a raw `jsi::Runtime&`.
- Every `jsi::Runtime&` inside the core is guarded so no two threads can enter a runtime concurrently.
- A thin, guarded `StableApi.h` (`0.12.1`) shim may be exposed for third-party native consumers (such as Skia or VisionCamera), backed by the same guarded runtime guarantee.

**Enforced by:** `specs/runtime-ownership/`, `host/` concurrency detector (`desktop/native-access-during-sync`), and `device/events-during-sync`.

---

## P4. Scoped ownership & one-way references

**Rule.**
- Cross-runtime handles live in a generation-checked handle table and belong to an **ownership scope**:
  - component scopes (opened on hook mount, closed on unmount) deterministically release handles, mappers, and remote functions;
  - call scopes (closed on settlement);
  - explicit scopes for external libraries.
- **Edges point one way:** JS → native may be strong; native → JS is weak (`jsi::WeakObject`) unless exactly one owner outside JS holds it. Native state / host objects must never strongly retain the JS object that owns them.
- Per-runtime caches are always cleared before the underlying `jsi::Runtime` is destroyed.

**Enforced by:** per-kind retention checks, `desktop/long-session-retention`, `desktop/external-memory-pressure`, and `device/mount-churn` (late slope).

---

## P5. Never hold a lock across a JSI call

**Rule.** Copy what you need under a short lock, release the lock, then call into JSI or Hermes.

- Annotate mutex-guarded fields with Clang TSA (`RW_GUARDED_BY`) and JSI-calling functions with `RW_EXCLUDES(...)`.
- Rank locks and assert lock order + "no core lock held on JSI entry" in debug and sanitizer builds.
- Commit hooks only record diffs and enqueue work; they never lock registries, clone shadow trees, or allocate JSI values.

**Enforced by:** `-Wthread-safety -Werror`, debug lock-rank & JSI-entry assertions, TSan presets in `host/`, and `desktop/reanimated-commit-lock-ordering`.

---

## P6. Declarative-first zero-JS fast paths + contained failures

**Rule.**
- **Declarative-first:** Native C++ CSS transitions/animations (and closed-set native gesture/scroll bindings) execute without waking Hermes per frame, routing all prop writes through the single `ViewOverlayStore` with `(tag, generation)` handles, deferred event flushes, and settled writeback.
- **Contained failures:** Each UI mapper / frame callback runs inside a fault boundary. An uncaught worklet error transitions only that mapper to `Faulted`, preserves the view's last good props, and reports the error rather than killing the UI runtime — while preserving exact upstream error semantics where required by the compatibility suites.

**Enforced by:** `specs/css-transition/`, `specs/mapper-lifecycle/`, `specs/view-overlay/`, `desktop/reanimated-mapper-fault-isolation`, `desktop/reanimated-css-interruption`, and device CSS/scroll gates.

---

## P7. Narrow Fabric-only RN adapter + Bundle Mode from day 1

**Rule.**
- **Fabric-only (RN 0.88+):** Drop Legacy Paper architecture. Isolate all React Native / Fabric / ShadowNode / CommitHook internals behind one narrow `RNAdapter` interface (`packages/core/`).
- **Bundle Mode from day 1:** Bundle Mode is a first-class execution path — `packages/worklets-babel-plugin` + `react-native-worklets/bundleMode` Metro config compile worklets ahead-of-time into Hermes bytecode bundles loaded directly by UI and worker runtimes (`strictGlobal`, `importForwarding`). Non-bundle mode remains supported as a clean fallback (prepared + eager compilation, never `evaluateJavaScript` per worklet).

**Enforced by:** `specs/bundle-mode/`, `packages/worklets-babel-plugin` tests, `scripts/check-packages.mjs`, `host/` Bundle Mode + fallback tests, and Bundle Mode upstream suites on device.

---

## P8. Clean-room, outside-in gates & real-device proof

**Rule.**
- **Clean-room:** Zero upstream implementation code copied, translated, or read to implement. Automated enforcement via `scripts/check-clean-room.mjs`.
- **Compatibility before numbers:** Pass both public API surface checks (92 Worklets + 299 Reanimated exports), all TLA+ specs, desktop gates + DST (Release, ASan+UBSan, TSan), and upstream ReJest suites (Worklets incl. Bundle Mode + 320 Reanimated) with zero failures.
- **Outside-in measurement:** Judge performance by regression gates, allocations/memory, per-thread CPU, and Release physical-device numbers per `docs/PROTOCOL.md`.

**Enforced by:** `npm test`, `specs/check.sh`, `host/` gates + DST, `scripts/gates-compare.mjs`, and `device/scripts/run-{suites,gates,bench}.mjs`.
