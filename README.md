# reanimated-rewrite

A clean-room, unified C++20 rewrite of **`react-native-worklets` (0.14.0)** and **`react-native-reanimated` (4.8.0)** for React Native New Architecture (Fabric, 0.88+), with **Bundle Mode supported from day 1**.

## Principles (`docs/PRINCIPLES.md`)

1. **P1. Explicit, TLA+-verified state machines before code** (`specs/check.sh`, 12 specs, `-coverage 1`).
2. **P2. TigerStyle everywhere** (`docs/STYLE.md` — paired assertions, explicit `constexpr` bounds, zero-churn hot paths, strict warnings + Clang TSA, seeded Deterministic Simulation Testing).
3. **P3. Unified C++20 core, no raw runtime leaks** (`packages/core/` behind `react-native-worklets` + `react-native-reanimated`).
4. **P4. Scoped ownership & one-way references** (component-scoped release + weak native→JS edges).
5. **P5. Never hold a lock across a JSI call** (Clang TSA + lock-rank & JSI-entry assertions + TSan).
6. **P6. Declarative-first zero-JS fast paths + contained failures** (native C++ CSS/gesture path, single-writer overlay, per-mapper fault isolation).
7. **P7. Narrow Fabric-only RN adapter + Bundle Mode from day 1** (RN 0.88+ Fabric only; first-class Bundle Mode with eager non-bundle fallback).
8. **P8. Clean-room, outside-in gates & real-device proof** (`npm test`, desktop gates + DST, upstream ReJest suites, device gates, physical-device Release benchmarks).

## Quickstart

```bash
npm install
npm run submodules
npm test
specs/check.sh
```

See `AGENTS.md` and `docs/ARCHITECTURE.md` for full build, sanitizer, DST, and device test commands.
