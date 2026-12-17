# Agent Guide: reanimated-rewrite

This repository is a **clean-room, unified C++20 rewrite** of both `react-native-worklets` (`0.14.0`) and `react-native-reanimated` (`4.8.0`), with **Bundle Mode supported from day 1**, **TigerStyle** engineering discipline, **TLA+-verified state machines**, and **outside-in gates & benchmarks**.

Read `docs/PRINCIPLES.md`, `docs/STYLE.md`, and `docs/ARCHITECTURE.md` before changing anything.

## Hard Rules

1. **Clean-room implementation, same public interface.**
   - Never copy, paste, translate, or read upstream implementation source in `third_party/reanimated/packages/` to write our implementation.
   - Public interfaces (exported names, TypeScript declarations, observable behavior) may match upstream; verify unknown behavior black-box against published packages.
   - Upstream **tests** in `third_party/reanimated/apps/` may be used with attribution.
   - `npm run check:clean-room` (part of `npm test`) enforces this mechanically. Never commit with it failing.
2. **Principles P1–P8 are non-negotiable (`docs/PRINCIPLES.md`).**
   - Specify concurrent/lifecycle protocols in TLA+ (`specs/`) and pass `specs/check.sh` (`-coverage 1`, zero dead actions) **before** writing C++.
   - Apply **TigerStyle** (`docs/STYLE.md`): paired assertions, explicit `constexpr` upper bounds, contiguous/arena hot paths, ~70-line functions, exhaustive `switch`, `-Wall -Wextra -Werror -Wthread-safety -Wswitch-enum -Wshadow -Wimplicit-fallthrough`, and seeded Deterministic Simulation Testing (DST).
   - Never hold a lock across a JSI call (P5).
   - Fabric-only (RN 0.88+), Bundle Mode supported from day 1 (P7).
3. **Compatibility before numbers.**
   - Benchmark results only count after passing `npm test`, `specs/check.sh`, desktop gates + DST (Release, ASan+UBSan, TSan), and upstream ReJest suites at `compat/BASELINE.md` counts with zero failures.
   - Follow `docs/PROTOCOL.md` for all benchmark reporting.

## Quick Verification Loop

```bash
# 1. Clean-room, package shape, API surfaces (92 Worklets + 299 Reanimated), Babel plugin tests
npm test

# 2. TLA+ protocol specs (12 specs, -coverage 1)
specs/check.sh

# 3. Desktop C++20 core tests + Deterministic Simulation Testing (Release, ASan+UBSan, TSan)
export PATH=$HOME/Library/Android/sdk/cmake/3.22.1/bin:$PATH
(cd host && cmake --preset release && cmake --build --preset release && ./build/release/reanimated-dst --seed 1 --steps 100000)
(cd host && cmake --preset asan    && cmake --build --preset asan    && ./build/asan/reanimated-dst --seed 1 --steps 50000)
(cd host && cmake --preset tsan    && cmake --build --preset tsan    && ./build/tsan/reanimated-dst --seed 1 --steps 50000)
```

## Layout

| Path | What |
| --- | --- |
| `docs/` | `PRINCIPLES.md` (P1–P8), `STYLE.md` (TigerStyle), `ARCHITECTURE.md`, `GATES.md`, `PROTOCOL.md`, `UPSTREAM-PIN.md`. |
| `specs/` | 12 TLA+ specs (Worklets + Bundle Mode + Reanimated) and `check.sh`. |
| `packages/core/` | Unified C++20 core (state machines, runtime, frame codec, view overlay, mappers, layout, CSS, Fabric `RNAdapter`). |
| `packages/react-native-worklets/` | Drop-in `react-native-worklets` package (JS surface, `/plugin`, `/bundleMode`, Podspec, Android Gradle/CMake). |
| `packages/react-native-reanimated/` | Drop-in `react-native-reanimated` package (JS surface, Podspec, Android Gradle/CMake). |
| `packages/worklets-api/` | Pinned `0.14.0` public TS declarations (92 exports) + `check-surface.ts`. |
| `packages/reanimated-api/` | Pinned `4.8.0` public TS declarations (299 exports) + `check-surface.ts`. |
| `packages/worklets-babel-plugin/` | Clean-room Worklets Babel plugin with Bundle Mode, React Compiler, and CJS support. |
| `host/` | Desktop C++20 harness, seeded DST simulator, Hermes/JSI gates, Release/ASan/TSan presets. |
| `compat/` | `BASELINE.md`, `exclusions.json`, `gates.json`, `runtime-test-observer/`. |
| `device/` | RN 0.88.1 Fabric test/gate/bench app and drivers (`run-suites.mjs`, `run-gates.mjs`, `run-bench.mjs`, `use-impl.mjs`). |
| `scripts/` | `check-clean-room.mjs`, `check-packages.mjs`, `gates-compare.mjs`. |
| `third_party/reanimated/` | Shallow submodule pinned at tag `4.8.0` (tests & interface reference only). |
