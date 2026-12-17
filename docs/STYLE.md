# TigerStyle C++20 & JSI Guide

Every C++20 file in `packages/core/` and `host/` follows TigerStyle (P2).

## Compiler Flags (mandatory on every target)

Desktop (`host/CMakeLists.txt`), core (`packages/core/CMakeLists.txt`), iOS (`*.podspec`), and Android (`android/CMakeLists.txt`) must compile with:

```
-Wall -Wextra -Werror -Wthread-safety -Wswitch-enum -Wshadow -Wimplicit-fallthrough
```

## Assertions & Invariants

- Use `RW_ASSERT(cond)` for preconditions, postconditions, bounds checks, handle-generation checks, and state-machine invariants.
- **Pair assertions:** validate invariants on both write/encode and read/decode sides.
- **Negative space:** assert what *cannot* happen (e.g., `RW_ASSERT(!isAnyCoreLockHeld())` on JSI entry; `RW_ASSERT(state != State::Removed)` before staging props).
- Never silence an unreachable state with a fallback `return {}` or `default:`.

## Explicit Upper Bounds

Every queue, cache, batch, frame, and recursion depth has a named `constexpr` cap in `CoreLimits.h`:

- `kMaxSerializeDepth`
- `kMaxFrameBytes`
- `kPropNameCacheMaxEntries`
- `kMaxMappersPerFrame`
- `kMaxOverlayBatchSize`
- `kMaxPendingEventsPerFrame`
- `kMaxLayoutTransitionsPerView`

No unbounded recursion, no unbounded queues, no unbounded `while` loops.

## Concurrency & JSI Rules

1. **Single-ownership & immutability first:** Per-runtime caches live on the runtime owner; cross-runtime frames and snapshots are immutable once published.
2. **Short mutexes for multi-field TLA+ state machines:** Annotate every guarded field with `RW_GUARDED_BY(mu_)` and every JSI-calling method with `RW_EXCLUDES(...)`.
3. **Never hold a lock across JSI (P5):** Copy under lock, release, then touch JSI.
4. **Never store strong `jsi::Value` / `jsi::Object` inside C++ `HostObject`s or cross-runtime containers (P4):** Use `jsi::WeakObject` or immutable encoded frames; clear per-runtime caches before runtime destruction.
5. **Return `jsi::PropNameID` by value** (never `const jsi::PropNameID&` into a mutable map that can rehash).
6. **Always call `setExternalMemoryPressure(rt, bytes)`** on native handles holding non-trivial native memory.

## Code Shape

- Target ~70 lines per function; split complex logic into small static helpers.
- Flat control flow (guard clauses / early returns).
- Fixed-width integers (`int32_t`, `uint32_t`, `uint64_t`, `size_t`) and explicit units in names (`timestampMs`, `byteOffset`, `budgetUs`).
- Exhaustive `switch` on every `enum class` (`-Wswitch-enum`, no `default:`).
- Focused single-subsystem translation units.

## Deterministic Simulation Testing (DST)

Every state machine and core coordinator must be testable in `host/src/dst_runner.cpp` with:
- A deterministic 64-bit seed (`--seed <N>`).
- Zero wall-clock or OS-scheduler nondeterminism (virtual monotonic clock in ms).
- Invariant checks executed after every simulated step.
