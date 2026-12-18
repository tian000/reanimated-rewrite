# Upstream Public-API Jest Suites (`compat/upstream-jest/`)

Runs the **35 public-API Jest test files** (31 Reanimated + 4 Worklets) directly from `third_party/reanimated` (tag `4.8.0`) without copying upstream files, mapping `react-native-worklets` and `react-native-reanimated` to either `baseline` or `rewrite`.

```bash
# List all 35 public-API upstream Jest test files
node compat/upstream-jest/run.mjs --list

# Run against our rewrite (requires device/app npm install for Jest + RN preset)
node compat/upstream-jest/run.mjs --impl rewrite --library all
node compat/upstream-jest/run.mjs --impl rewrite --library reanimated --only InterpolateColor
```

Tests that import private `../src/<internal>` files directly are excluded from `manifest.json` (`touches-internals`).
