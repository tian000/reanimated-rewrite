# `react-native-worklets` — Android native bridge

The Android half of the Worklets package: a clean-room C++20 JNI bridge that installs
`globalThis.__workletsModuleProxy` and owns real Hermes runtimes.

## What is here

| File | Role |
| --- | --- |
| `CMakeLists.txt` | TigerStyle flags, `find_package(hermes-engine CONFIG)` with `if(TARGET …)` for `hermes-engine::libhermes` / `hermes-engine::hermesvm`, prefab wiring. |
| `src/main/cpp/WorkletsCommon.*` | Upper bounds, logging, clock, JNI environment cache, and the two Android thread hops (main Looper, RN JS queue). |
| `src/main/cpp/WorkletsSerializable.*` | The native model of a serializable: one immutable core `Frame` plus the payload a frame cannot carry (worklet code, Shareable / Synchronizable cells, a remote function's owner). Generation-checked tables, never a strong JS reference (P4). |
| `src/main/cpp/WorkletsCodec.*` | `jsi::Value` ⇄ `Frame`. Encoding tries the core `JsiFrameBridge` first and falls back to a reference-aware walk; decoding is always a bounded walk that **materializes** references (a worklet becomes a callable, a Shareable becomes an object with accessors). |
| `src/main/cpp/WorkletsRuntime.*` | `UiRuntimeHost` (main thread, core `RunLoop`, Choreographer frame source) and `WorkerRuntimeHost` (one thread per runtime), both entering through `GuardedRuntime`. |
| `src/main/cpp/WorkletsEngine.*` | Every runtime, table and scheduling decision in one place; the `CodecHost` of the codec. |
| `src/main/cpp/WorkletsProxy.*` | The `HostObject` behind `__workletsModuleProxy`: one dispatch table with every published method. |
| `src/main/cpp/WorkletsJni.cpp` | JNI entry points (`nativeCreateEngine` → `nativeStartUIRuntime` → `nativeInstallProxy`, the two drains, teardown). |
| `src/main/java/.../WorkletsModule.java` | Library loading, the install path, and the two static thread hops C++ calls. |

## Install order

1. `nativeCreateEngine` (JS thread) — binds React Native's Hermes runtime; Bundle Mode is read
   from `globalThis.__WORKLETS_BUNDLE_MODE__`, the Java argument only adds to it.
2. `nativeStartUIRuntime` (main thread) — creates the UI Hermes runtime, its `GuardedRuntime`, its
   `RunLoop`, and installs the UI globals (`_WORKLET`, `__RUNTIME_KIND = 2`,
   `__WORKLETS_BUNDLE_MODE__`, `requestAnimationFrame`, `requestAnimationFrameFinalizer`,
   `queueMicrotask`, `performance.now`, `console`) plus a proxy instance for that runtime.
3. `nativeInstallProxy` (JS thread) — installs `globalThis.__workletsModuleProxy`.

The Java module runs the install from its constructor (a TurboModule is constructed on the JS thread
when the runtime asks the registry for it) and from `installTurboModule(boolean)`, so both call paths
work and both are idempotent.

## Threading rules

* A runtime is only ever entered through `GuardedRuntime::acquire()`; two threads can never be inside
  one Hermes runtime.
* No core lock is held across a JSI call: every queued task runs with the run loop's lock released.
* A synchronous cross-runtime call posts a job and waits on a bounded `SyncWaiter`
  (`kSyncWaitTimeoutMs`). A wait that would close a cycle between the UI and JS threads is refused
  with a JS error instead of hanging both (`beginWaitForUi` / `beginWaitForRn`).
* Worklet code is compiled once per runtime with `prepareJavaScript` +
  `evaluatePreparedJavaScript` (never a per-worklet `evaluateJavaScript`) and cached in a bounded
  per-runtime map; the code itself is registered in the core `WorkletRegistry`.

## Bounds (TigerStyle)

`kMaxWorkerRuntimes` 64, `kMaxSerializableRefs` 65536, `kMaxRemoteFunctions` 8192,
`kMaxCachedWorkletsPerRuntime` 1024, `kMaxMainQueueJobs` / `kMaxJsQueueJobs` / `kMaxWorkerQueueJobs`
4096, `kMaxDrainSteps` 4096, `kSyncWaitTimeoutMs` 5000.
