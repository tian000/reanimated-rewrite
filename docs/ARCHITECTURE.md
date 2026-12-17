# Unified Architecture & Build-Up Order

`reanimated-rewrite` implements both `react-native-worklets` (`0.14.0`) and `react-native-reanimated` (`4.8.0`) over **one unified C++20 core** (`packages/core/`) with **Bundle Mode supported from day 1**, governed by `docs/PRINCIPLES.md` (P1–P8) and `docs/STYLE.md`.

## 1. Package & Layer Architecture

```
JS App / Upstream ReJest Suites / Libraries (Gesture Handler, FlashList, etc.)
  ├── react-native-worklets       (packages/react-native-worklets: 92 exports, /plugin, /bundleMode, /mock)
  └── react-native-reanimated     (packages/react-native-reanimated: 299 exports, /mock, /jestUtils)
                 │                                       │
                 └───────────────┬───────────────────────┘
                                 ▼
              Unified C++20 Core (packages/core/)
  ├── StateMachines/   1:1 mirrors of all 12 TLA+ specs in specs/
  ├── Runtime/         GuardedRuntime, BundleModeLoader, RunLoop, ReleaseQueue, AsyncCall, HandleTable
  ├── Frame/           Immutable flat Frame codec, WorkletRegistry, Shareable/Synchronizable cells
  ├── Reanimated/      ViewOverlayStore, MapperRegistry, LayoutAnimationManager, CssEngine, GestureSignals
  ├── Adapter/         Narrow Fabric-only RNAdapter (RN 0.88+), optional StableApi.h 0.12.1 shim
  └── Platform/        iOS (CADisplayLink, Fabric/ObjC++) & Android (Choreographer, Fabric/JNI)
```

## 2. Build-Up Order & Gates

Every milestone ends with an objective gate. Do not advance to the next milestone until the previous gate is green.

| Step | What to build | Gate |
| --- | --- | --- |
| **0. Harness & Specs** | P1–P8 docs, clean-room/package checks, all 12 TLA+ specs (incl. `BundleModeLifecycle`), `packages/core` skeleton + TigerStyle flags, `react-native-worklets` & `react-native-reanimated` JS/native skeletons, `host/` DST + sanitizer presets | `npm test` green; `specs/check.sh` 12/12 green (0 dead actions); `host/` DST green under Release, ASan+UBSan, and TSan |
| **1. Core Runtime & Bundle Mode Boot** | `GuardedRuntime`, `BundleModeLoader` (Hermes bytecode bundle load + non-bundle eager fallback), `RunLoop`, `ReleaseQueue`, `HandleTable`, TurboModule install path | `host/` Bundle Mode + fallback tests green under ASan/TSan; ReJest runner boots on iOS & Android |
| **2. Cross-Runtime Frames & Memory** | Flat `Frame` codec, worklet closures, remote functions, errors, scoped ownership (P4), atomic/snapshot shared values, shareables, synchronizables | Worklets desktop gates (`native-access-during-sync`, `many-worklets`, `resend-shared-graph`, `long-session-retention`, `code-cache-after-gc`, `external-memory-pressure`, `large-data-tick-churn`) pass; Worklets ReJest suites pass on iOS & Android (including Bundle Mode tests) |
| **3. Reanimated Core Engine** | `ViewOverlayStore` (`(tag, generation)`), `MapperRegistry` (per-mapper fault isolation), `LayoutAnimationManager`, `CssEngine`, narrow Fabric `RNAdapter` | Reanimated desktop gates (`stale-view-flood`, `commit-lock-ordering`, `event-reentrancy`, `mapper-fault-isolation`, `layout-ownership`, `settled-recommit`, `css-interruption`) + 100k-step DST green under ASan & TSan |
| **4. Reanimated JS Hooks & Components** | `useSharedValue`, `useAnimatedStyle`, `useAnimatedProps`, `useDerivedValue`, `useFrameCallback`, `useAnimatedScrollHandler`, `Animated.*`, timing/spring/decay/sequence/delay/repeat, layout & CSS builders, Jest utils | All 320 upstream Reanimated ReJest tests pass with 0 failures on iOS & Android (both Bundle Mode on and off) |
| **5. Device Gates & Release Benchmarks** | Run all device gates + Release benchmarks vs published `worklets@0.14.0` + `reanimated@4.8.0` per `docs/PROTOCOL.md`; validate on physical device | All device gates PASS via `scripts/gates-compare.mjs`; Release physical-device benchmarks meet or beat baseline |
