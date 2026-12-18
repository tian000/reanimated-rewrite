# `react-native-reanimated` — Android native bridge

The Android half of the Reanimated package: a thin C++20 JNI layer over
`reanimated_core::reanimated::ReanimatedEngine`, installed as
`globalThis.__reanimatedModuleProxy`.

## What is here

| File | Role |
| --- | --- |
| `CMakeLists.txt` | TigerStyle flags, prefab wiring, optional `hermes-engine` link (this module creates no runtime of its own). |
| `src/main/cpp/ReanimatedPlatform.*` | Logging, clock, the JNI bridge to `ReanimatedModule` / `ReanimatedUiOperations`, and the bounded main-thread queue. |
| `src/main/cpp/ReanimatedProxy.*` | `FabricAdapter` (the narrow `RNAdapter`) and the `HostObject` behind `__reanimatedModuleProxy`. |
| `src/main/cpp/ReanimatedJni.cpp` | `nativeCreateEngine`, `nativeInstallProxy`, `nativeTeardown`, `nativeDrainMainQueue`. |
| `src/main/java/.../ReanimatedModule.java` | Library loading, install path, main-thread hop. |
| `src/main/java/.../ReanimatedUiOperations.java` | The Fabric view operations, through the public `UIManager` API on the UI thread. |

## Data flow

```
JS  ──__reanimatedModuleProxy.<method>──▶  ReanimatedProxy::dispatch
                                             │
                       ┌─────────────────────┴──────────────────────┐
                       ▼                                            ▼
        ReanimatedEngine (core, TLA+-verified)            FabricAdapter (RNAdapter)
   ViewOverlayStore · MapperRegistry · LayoutAnimation      │
   Manager · CssEngine                                      ▼
                                                    platform::MainQueue
                                                            │  (posted)
                                                            ▼
                                              ReanimatedUiOperations (Java, UI thread)
```

* `onFrameTick(nowMs)` is the single driver: it runs the dirty mappers, steps the CSS transitions,
  ticks the layout-animation timers and flushes the overlay batch (props, then detached-view
  removals), outside any core lock.
* Prop maps and command arguments cross to Java as bounded JSON strings, which keeps the JNI contract
  to primitives and makes it auditable.
* `measure` is the only synchronous Fabric operation: the JS thread waits (bounded) while the UI
  queue performs the measurement, so the UI thread is never the one blocking.

## Threading rules

* Every Fabric operation is posted to the main Looper; nothing touches a view from the JS thread.
* The engine tick is serialised by one ranked mutex whose rank is lower than every core lock, so the
  lock order can never invert, and it is never held across a JSI call.
* The proxy keeps no `jsi::Value` and no runtime pointer: event handlers, sensors, keyboard
  listeners and CSS keyframes are bounded native registries keyed by id.
