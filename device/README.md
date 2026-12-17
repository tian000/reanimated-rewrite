# Device Harness (`device/`)

React Native 0.88.1 Fabric test, regression-gate, and Release benchmark harness for `reanimated-rewrite`.

- Runs upstream ReJest runtime suites from `third_party/reanimated/apps/common-app` (Worklets + Bundle Mode + 320 Reanimated tests) using `compat/runtime-test-observer`.
- Runs outside-in device gates (`docs/GATES.md`) and Release benchmarks (`docs/PROTOCOL.md`) against published `react-native-worklets@0.14.0` + `react-native-reanimated@4.8.0`.
- Next step: wire `device/app/` (RN 0.88.1 Fabric app with `WORKLETS_BUNDLE_MODE=1` toggle) and `device/scripts/run-{suites,gates,bench}.mjs` + `use-impl.mjs`.
