# Regression Gates

Upstream suites test features one at a time on a quiet app. Real apps fail on concurrency, memory pressure, mount churn, commit-hook deadlocks, stale view updates, and Bundle Mode reload races. Every gate below is implementation-agnostic and enforced via `compat/gates.json` and `scripts/gates-compare.mjs`.

## 1. Desktop Gates (`host/`, Release + ASan+UBSan + TSan)

### Worklets & Bundle Mode Gates
| Gate | Failure class caught | Pass criteria |
| --- | --- | --- |
| `desktop/native-access-during-sync` | Two threads inside one Hermes runtime (P3) | Zero overlaps detected by host wrapper; process alive |
| `desktop/bundle-mode-lifecycle` | Jobs/events racing bundle load, abort, or RN reload (P1, P7) | Zero jobs run before `Ready`; zero orphans after reload/teardown under TSan |
| `desktop/eager-prepared-fallback` | Per-worklet `evaluateJavaScript` instead of prepared compilation (P7) | Worklet executed via `prepareJavaScript` + `evaluatePreparedJavaScript`; 0 runtime overlaps |
| `desktop/many-worklets` | Per-worklet memory blow-up (lazy compile / `evaluateJavaScript`) | Post-GC process memory per worklet within baseline factor |
| `desktop/resend-shared-graph` | Rebuilding captured worklet graphs on every send | Target Hermes bytes allocated per resend vs fresh graph |
| `desktop/long-session-retention` | Unbounded heap/native growth in long sessions (P4) | Flat second-half UI live heap and native slope over 2,000 rounds |
| `desktop/code-cache-after-gc` | Weak-only compiled code eviction across remounts | Remount allocation and latency vs cold compile |
| `desktop/external-memory-pressure` | Missing `setExternalMemoryPressure` on native handles (P2) | Native memory reclaimed automatically without manual `gc()` |
| `desktop/large-data-tick-churn` | Per-node allocation churn on structured object arrays | Latency/tick, target bytes/tick, post-GC native retention |

### Reanimated Core & DST Gates
| Gate | Failure class caught | Pass criteria |
| --- | --- | --- |
| `desktop/reanimated-stale-view-flood` | Writing to unmounted views (#10280 log flood/ANR) | 0 crashes, 0 per-frame logs, stale updates dropped & counted |
| `desktop/reanimated-commit-lock-ordering` | Commit hook / settled-updates deadlock with Hermes lock (#11121, #8579, P5) | TSan clean; 0 lock-rank or JSI-entry lock violations |
| `desktop/reanimated-event-reentrancy` | Re-entrant view flush during native event callback (Glide) | 0 inline flushes during event dispatch; deferred to next frame |
| `desktop/reanimated-mapper-fault-isolation` | Uncaught worklet error killing UI runtime (#9524, P6) | Only throwing mapper transitions to `Faulted`; last good props preserved; siblings continue |
| `desktop/reanimated-layout-ownership` | Exiting view removed twice or use-after-remove (#8422, #7493) | Each detached view removed ≤ 1 time; TSan clean |
| `desktop/reanimated-settled-recommit` | Fabric re-commit resetting settled animation (#9635) | Settled value persists across subsequent React commits |
| `desktop/reanimated-css-interruption` | Interrupted CSS transition jumping to stale start value (P6) | Re-targeted transition interpolates from current displayed value |
| `desktop/dst-simulation` | Logic races across arbitrary interleavings (P2) | 100,000+ seeded deterministic simulation steps with 0 invariant violations (Release, ASan, TSan) |

## 2. Device Gates (`device/`, Release builds)

Measured from outside the app (Android `dumpsys meminfo` + `/proc/<pid>/task/*/stat`, iOS `footprint`) against published `react-native-worklets@0.14.0` + `react-native-reanimated@4.8.0`:

- `device/events-during-sync` — 45 s of native scroll events during `runOnUISync` loop.
- `device/many-worklets` — 1,500 distinct worklets (both Bundle Mode and fallback).
- `device/mount-churn` — 30 cycles × 200 animated rows (mount latency, CPU, native late slope).
- `device/live-data` — 20 views fed live arrays at 4 Hz with UI frame meter.
- `device/code-cache-after-gc` — unmount/GC/remount allocation & latency.
- `device/external-memory-pressure` — discarded native payloads without manual `gc()`.
- `device/large-data-tick-churn` — 20 views × 300 OHLCV candle objects every 250 ms.
- `device/warm-cache-and-roundtrip` — warm cache hit and UI↔RN round-trip latency.
- `device/reanimated-unmount-storm` — rapid mount/unmount of animated + exiting views under active animation.
- `device/reanimated-settled-recommit` — settled style persistence across React re-renders.
- `device/reanimated-css-transitions` — bulk CSS transitions + mid-flight interruptions (fps, p95 frame time, CPU).
