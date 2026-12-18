# Desktop Harness & Deterministic Simulation Testing (`host/`)

Fast C++20 desktop verification loop (Release, ASan+UBSan, TSan) with zero simulator overhead.

```bash
export PATH=$HOME/Library/Android/sdk/cmake/3.22.1/bin:$PATH
(cd host && cmake --preset release && cmake --build --preset release && ./build/release/reanimated-dst --seed 1 --steps 100000)
(cd host && cmake --preset asan    && cmake --build --preset asan    && ./build/asan/reanimated-dst --seed 1 --steps 50000)
(cd host && cmake --preset tsan    && cmake --build --preset tsan    && ./build/tsan/reanimated-dst --seed 1 --steps 50000)
```

## Hermes / JSI gates (`host-jsi-gates`)

Built when `hermesvm.framework` is available (`-DHERMES_DESTROOT=...`). Every gate enters
Hermes only through `reanimated_core::GuardedRuntime`, so no two threads can be inside one
runtime and no core lock is ever held across a JSI call (P3, P5).

| Gate | What it proves |
| --- | --- |
| `desktop/native-access-during-sync` | Two threads contend for one runtime: a `DetectingRuntime` records 0 overlaps; nested reentry works; two runtimes cross-acquired in the opposite order make the wait-for graph throw `std::runtime_error` instead of deadlocking |
| `desktop/bundle-mode-lifecycle` | `BundleModeLoader` + `GuardedRuntime` + Hermes: jobs queued in `LoadingBundle` never run before `Ready`, a reload drops them and reinstalls the bundle, destroy tears down the runtime-side bundle |
| `desktop/eager-prepared-fallback` | Non-bundle mode compiles eagerly through `prepareJavaScript` + `evaluatePreparedJavaScript` (never `evaluateJavaScript` per worklet) |

Sanitizer presets use Homebrew LLVM (`clang++` ≥ 23) with Apple `ar`/`ranlib` because Xcode ≤ 26.3 sanitizer runtimes break on macOS 26.4+.
