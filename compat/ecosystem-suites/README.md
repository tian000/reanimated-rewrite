# Downstream Ecosystem Test Suites (`compat/ecosystem-suites/`)

Pinned compatibility verification against five real-world React Native ecosystem libraries that depend heavily on `react-native-worklets` and `react-native-reanimated`:

| ID | Package | Pinned Tag | Integration Seam Tested |
| --- | --- | --- | --- |
| `flash-list` | `@shopify/flash-list` | `v2.3.2` | Cell recycling, frozen `ref.current`, `useAnimatedStyle` |
| `screens` | `react-native-screens` | `4.30.1` | Native stack transitions, header/screen animation hooks |
| `freeze` | `react-freeze` | `v1.0.4` | Frozen Suspense subtrees, settled props reveal without mapper leaks |
| `skia` | `@shopify/react-native-skia` | `v2.9.1` | Shared/derived values + `useFrameCallback` + `StableApi.h` C++ interop |
| `gesture-handler` | `react-native-gesture-handler` | `v3.5.0` | Workletized `Gesture` callbacks, `usePanGesture`, `/src/mock`, UI-thread events |

## Usage

```bash
# List pinned ecosystem suites and fetch status
node compat/ecosystem-suites/run.mjs --list

# Shallow-clone all 5 pinned suites into .cache/ecosystem/ (gitignored)
node compat/ecosystem-suites/run.mjs --fetch

# Run suites against our rewrite (after installing deps in the fetched repos)
node compat/ecosystem-suites/run.mjs --run --impl rewrite --only gesture-handler,flash-list
```
