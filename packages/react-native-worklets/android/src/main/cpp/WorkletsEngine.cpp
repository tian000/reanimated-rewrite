#include "WorkletsEngine.h"

#include <dlfcn.h>
#include <algorithm>
#include <cstring>
#include <unordered_set>
#include <utility>

#include "WorkletsProxy.h"

namespace rnw {

namespace {

namespace jsi = facebook::jsi;

// The static flag names of the pinned declarations, in StaticFlag order.
constexpr const char* kStaticFlagNames[kStaticFlagCount] = {
    "RUNTIME_TEST_FLAG",
    "IOS_DYNAMIC_FRAMERATE_ENABLED",
    "ENABLE_CROSS_RUNTIME_STACK_TRACES",
};

constexpr const char* kExampleDynamicFlag = "EXAMPLE_DYNAMIC_FLAG";

// A descriptor of what the engine needs when it installs the proxy in a runtime.
constexpr const char* kProxyProperty = "__workletsModuleProxy";

// Bounded number of jobs one JS-queue drain runs, so a job that schedules another
// job cannot starve the JS thread forever.
constexpr uint32_t kMaxJsDrainJobs = 4096;

std::string stringOf(jsi::Runtime& runtime, const jsi::Value& value) {
  if (value.isString()) {
    return value.getString(runtime).utf8(runtime);
  }
  const jsi::Function toText = runtime.global().getPropertyAsFunction(runtime, "String");
  const jsi::Value text = toText.call(runtime, value);
  return text.isString() ? text.getString(runtime).utf8(runtime) : std::string();
}

}  // namespace

bool parseStaticFlag(const std::string& name, StaticFlag& out) noexcept {
  for (uint8_t index = 0; index < kStaticFlagCount; ++index) {
    if (name == kStaticFlagNames[index]) {
      out = static_cast<StaticFlag>(index);
      return true;
    }
  }
  return false;
}

const char* staticFlagName(StaticFlag flag) noexcept {
  const auto index = static_cast<uint8_t>(flag);
  RW_ASSERT(index < kStaticFlagCount);
  return kStaticFlagNames[index];
}

WorkletsEngine::WorkletsEngine() = default;

WorkletsEngine::~WorkletsEngine() {
  // The JNI layer tears the engine down explicitly (on the main thread for the UI
  // half); a destructor call here therefore only drops what is left.
  serializables_.clear();
  remoteFunctions_.clear();
  workletRegistry_.clear();
}

bool WorkletsEngine::attachRnRuntime(jsi::Runtime& runtime, bool bundleModeEnabled) {
  std::lock_guard<std::mutex> guard(lifecycleMu_);
  if (rn_.valid()) {
    // A second install on the same runtime is a reload of the JS context: the
    // caller tears the old engine down first.
    return false;
  }
  rn_.runtimeId = kRnRuntimeId;
  rn_.kind = reanimated_core::sm::RuntimeKind::RN;
  rn_.runtime = &runtime;
  rnThreadId_ = std::this_thread::get_id();
  // The Bundle Mode polyfill sets `globalThis.__WORKLETS_BUNDLE_MODE__` before this
  // package is imported, so the runtime itself is the authority; the Java argument
  // can only add to it (a host that installs the module eagerly).
  const jsi::Value bundleFlag = runtime.global().getProperty(runtime, "__WORKLETS_BUNDLE_MODE__");
  bundleModeEnabled_ = bundleModeEnabled || (bundleFlag.isBool() && bundleFlag.getBool());
  if (bundleModeEnabled_ && bundleBuffer_ == nullptr) {
    std::vector<uint8_t> bytes;
    if (android::JavaBridge::shared().readBundleAsset(bytes) && !bytes.empty()) {
      class VectorBuffer final : public jsi::Buffer {
       public:
        explicit VectorBuffer(std::vector<uint8_t> data) : data_(std::move(data)) {}
        size_t size() const override { return data_.size(); }
        const uint8_t* data() const override { return data_.data(); }
       private:
        std::vector<uint8_t> data_;
      };
      bundleBuffer_ = std::make_shared<VectorBuffer>(std::move(bytes));
      android::logInfo("loaded Bundle Mode asset (%zu bytes)", bundleBuffer_->size());
    }
  }
  const jsi::Value dev = runtime.global().getProperty(runtime, "__DEV__");
  devMode_ = !dev.isBool() || dev.getBool();
  android::logInfo("attached the React Native runtime (bundle mode %s)",
                   bundleModeEnabled_ ? "on" : "off");
  return true;
}

bool WorkletsEngine::startUiRuntime() {
  uiThreadId_ = std::this_thread::get_id();
  ui_ = std::make_shared<UiRuntimeHost>();
  std::weak_ptr<WorkletsEngine> weak = weak_from_this();
  const bool started = ui_->start([weak](jsi::Runtime&) {
    const std::shared_ptr<WorkletsEngine> engine = weak.lock();
    if (engine == nullptr) {
      return;
    }
    engine->installRuntimeGlobals(engine->ui_->context(), true);
  });
  if (!started) {
    ui_.reset();
    return false;
  }
  return true;
}

bool WorkletsEngine::installProxyInRnRuntime() {
  if (!rn_.valid()) {
    return false;
  }
  installProxyObject(rn_);
  installed_ = true;
  return true;
}

void WorkletsEngine::detachRnRuntime() {
  if (!rn_.valid()) {
    return;
  }
  if (std::this_thread::get_id() != rnThreadId_) {
    // Wrong thread: releasing the cached handles here could touch a dead runtime.
    // The caller posts the detach to the JS thread; this is the last-resort path.
    android::logWarn("detachRnRuntime called off the JS thread: abandoning the RN caches");
    rn_.runtime = nullptr;
    return;
  }
  rn_.reset();
  installed_ = false;
}

void WorkletsEngine::teardown() {
  std::vector<std::shared_ptr<WorkerEntry>> workersToStop;
  {
    std::lock_guard<std::mutex> guard(workersMu_);
    workersToStop.swap(workers_);
  }
  for (const std::shared_ptr<WorkerEntry>& entry : workersToStop) {
    if (entry->host != nullptr) {
      (void)entry->host->abort();
    }
  }
  workersToStop.clear();
  if (ui_ != nullptr) {
    ui_->stop();
    ui_.reset();
  }
  {
    std::lock_guard<std::mutex> guard(rnQueueMu_);
    rnQueue_.clear();
  }
  serializables_.clear();
  remoteFunctions_.clear();
  workletRegistry_.clear();
  detachRnRuntime();
  installed_ = false;
  android::logInfo("engine torn down");
}

RuntimeContext* WorkletsEngine::contextOf(uint32_t runtimeId) noexcept {
  if (runtimeId == kRnRuntimeId) {
    return rn_.valid() ? &rn_ : nullptr;
  }
  if (runtimeId == kUiRuntimeId) {
    return ui_ != nullptr ? &ui_->context() : nullptr;
  }
  std::lock_guard<std::mutex> guard(workersMu_);
  for (const std::shared_ptr<WorkerEntry>& entry : workers_) {
    if (entry->runtimeId == runtimeId && entry->host != nullptr) {
      return &entry->host->context();
    }
  }
  return nullptr;
}

std::shared_ptr<NativeSerializable> WorkletsEngine::lookupSerializable(uint32_t slot,
                                                                     uint32_t generation) {
  return serializables_.find(slot, generation);
}

// --- global installation ----------------------------------------------------

void WorkletsEngine::installRuntimeGlobals(RuntimeContext& context,
                                           bool isUiRuntime,
                                           bool enableEventLoop,
                                           bool enableNetworking) {
  jsi::Runtime& runtime = *context.runtime;
  jsi::Object global = runtime.global();
  // The three globals the JS layer reads before it does anything else.
  global.setProperty(runtime, "_WORKLET", jsi::Value(true));
  global.setProperty(runtime, "_WORKLET_RUNTIME_ID",
                     jsi::Value(static_cast<double>(context.runtimeId)));
  global.setProperty(runtime, "__RUNTIME_KIND",
                     jsi::Value(static_cast<double>(isUiRuntime ? kUiRuntimeId
                                                                : kWorkerRuntimeKind)));
  global.setProperty(runtime, "__WORKLETS_BUNDLE_MODE__", jsi::Value(bundleModeEnabled_));
  global.setProperty(runtime, "__DEV__", jsi::Value(devMode_));
  // Some bundles reference `global`; Hermes only provides `globalThis`.
  global.setProperty(runtime, "global", jsi::Value(runtime, global));
  installConsoleGlobals(context);
  // `performance.now()` is always available even when `enableEventLoop` is false.
  {
    jsi::Object performance(runtime);
    performance.setProperty(
        runtime, "now",
        jsi::Function::createFromHostFunction(
            runtime, jsi::PropNameID::forAscii(runtime, "now"), 0,
            [](jsi::Runtime&, const jsi::Value&, const jsi::Value*, size_t) {
              return jsi::Value(android::nowMs());
            }));
    global.setProperty(runtime, "performance", std::move(performance));
  }
  global.setProperty(
      runtime, "_getTimerTimestamp",
      jsi::Function::createFromHostFunction(
          runtime, jsi::PropNameID::forAscii(runtime, "_getTimerTimestamp"), 0,
          [](jsi::Runtime&, const jsi::Value&, const jsi::Value*, size_t) {
            return jsi::Value(android::nowMs());
          }));
  {
    RuntimeContext* ctxPtr = &context;
    global.setProperty(
        runtime, "__getRootTaskId",
        jsi::Function::createFromHostFunction(
            runtime, jsi::PropNameID::forAscii(runtime, "__getRootTaskId"), 0,
            [ctxPtr](jsi::Runtime&, const jsi::Value&, const jsi::Value*, size_t) {
              return jsi::Value(
                  static_cast<double>(ctxPtr->rootTaskId.load(std::memory_order_acquire)));
            }));
  }
  if (enableEventLoop) {
    installFrameGlobals(context);
  }
  if (bundleModeEnabled_ && enableEventLoop && enableNetworking) {
    installNetworkingGlobals(context);
  }
  {
    std::lock_guard<std::mutex> guard(unpackersMu_);
    if (!unpackerSources_.empty()) {
      jsi::Object unpackers(runtime);
      for (const auto& entry : unpackerSources_) {
        unpackers.setProperty(runtime, entry.first.c_str(),
                              jsi::String::createFromUtf8(runtime, entry.second));
      }
      global.setProperty(runtime, "__WORKLETS_UNPACKERS__", std::move(unpackers));
    }
  }
  installProxyObject(context);
  if (bundleModeEnabled_ && bundleBuffer_ != nullptr) {
    global.setProperty(runtime, "__WORKLETS_LOADING_BUNDLE__", jsi::Value(true));
    try {
      (void)runtime.evaluateJavaScript(bundleBuffer_, "index.android.bundle");
    } catch (const jsi::JSError& err) {
      android::logError("Bundle Mode eval error on runtime %u: %s", context.runtimeId,
                        err.getMessage().c_str());
    } catch (const std::exception& err) {
      android::logError("Bundle Mode eval error on runtime %u: %s", context.runtimeId, err.what());
    }
    global.setProperty(runtime, "__WORKLETS_LOADING_BUNDLE__", jsi::Value(false));
  }
  if (isUiRuntime) {
    using InstallUiFn = void (*)(void*);
    void* reanimLib = dlopen("librnreanimated.so", RTLD_NOLOAD | RTLD_NOW);
    InstallUiFn installFn = nullptr;
    if (reanimLib != nullptr) {
      installFn = reinterpret_cast<InstallUiFn>(dlsym(reanimLib, "rnreanimated_install_on_ui"));
    }
    if (installFn == nullptr) {
      installFn = reinterpret_cast<InstallUiFn>(dlsym(RTLD_DEFAULT, "rnreanimated_install_on_ui"));
    }
    if (installFn != nullptr) {
      installFn(static_cast<void*>(context.runtime));
    }
  }
  android::logInfo("installed globals in runtime %u (%s)", context.runtimeId,
                   isUiRuntime ? "UI" : "worker");
}

void WorkletsEngine::installConsoleGlobals(RuntimeContext& context) {
  jsi::Runtime& runtime = *context.runtime;
  jsi::Object console(runtime);
  const auto install = [&runtime, &console](const char* name, int level) {
    console.setProperty(
        runtime, name,
        jsi::Function::createFromHostFunction(
            runtime, jsi::PropNameID::forAscii(runtime, name), 1,
            [level](jsi::Runtime& rt, const jsi::Value&, const jsi::Value* args, size_t count) {
              std::string line;
              for (size_t index = 0; index < count; ++index) {
                if (index != 0) {
                  line += ' ';
                }
                line += stringOf(rt, args[index]);
              }
              if (level >= 2) {
                android::logError("[js] %s", line.c_str());
              } else {
                android::logInfo("[js] %s", line.c_str());
              }
              return jsi::Value::undefined();
            }));
  };
  install("log", 1);
  install("info", 1);
  install("debug", 0);
  install("warn", 1);
  install("error", 2);
  install("trace", 0);
  runtime.global().setProperty(runtime, "console", std::move(console));
}

void WorkletsEngine::installFrameGlobals(RuntimeContext& context) {
  jsi::Runtime& runtime = *context.runtime;
  jsi::Object global = runtime.global();

  // performance.now(): the monotonic clock the core uses, in milliseconds.
  jsi::Object performance(runtime);
  performance.setProperty(
      runtime, "now",
      jsi::Function::createFromHostFunction(
          runtime, jsi::PropNameID::forAscii(runtime, "now"), 0,
          [](jsi::Runtime&, const jsi::Value&, const jsi::Value*, size_t) {
            return jsi::Value(android::nowMs());
          }));
  global.setProperty(runtime, "performance", std::move(performance));

  std::weak_ptr<WorkletsEngine> weak = weak_from_this();
  const uint32_t runtimeId = context.runtimeId;

  // requestAnimationFrame / requestAnimationFrameFinalizer / queueMicrotask all
  // funnel into the run loop of the runtime that owns them, so a callback runs at
  // the same boundary React Native's own frame callbacks run at.
  auto nextRafHandle = std::make_shared<std::atomic<uint32_t>>(1);
  auto cancelledRafMu = std::make_shared<std::mutex>();
  auto cancelledRaf = std::make_shared<std::unordered_set<uint32_t>>();

  // Shared frame timestamp + Worker rAF batching: every rAF callback running
  // in the same frame iteration receives the exact same timestamp, and Worker
  // rAF callbacks registered in the same turn execute in strict FIFO order.
  auto currentFrameTs = std::make_shared<std::atomic<double>>(0.0);
  struct WorkerRafBatch {
    std::mutex mu;
    std::vector<std::function<void(jsi::Runtime&, double)>> pending;
    bool armed{false};
  };
  auto workerRaf = std::make_shared<WorkerRafBatch>();

  auto frameNotifyArmed = std::make_shared<std::atomic<bool>>(false);
  if (runtimeId == kUiRuntimeId) {
    // Expose `__nativeRequestAnimationFrame` on the UI runtime so ReJest's
    // `countNativeFrameRequests` and `mockAnimationTimer` can observe native
    // Choreographer frame requests (coalesced to one per frame).
    global.setProperty(
        runtime, "__nativeRequestAnimationFrame",
        jsi::Function::createFromHostFunction(
            runtime, jsi::PropNameID::forAscii(runtime, "__nativeRequestAnimationFrame"), 1,
            [weak, runtimeId, currentFrameTs](jsi::Runtime& rt, const jsi::Value&,
                                              const jsi::Value* args, size_t count) {
              const std::shared_ptr<WorkletsEngine> engine = weak.lock();
              if (engine == nullptr || count < 1 || !args[0].isObject() ||
                  !args[0].getObject(rt).isFunction(rt)) {
                return jsi::Value::undefined();
              }
              auto cb = std::make_shared<jsi::Function>(args[0].getObject(rt).getFunction(rt));
              (void)engine->postScheduled(
                  runtimeId, TaskSlot::Frame,
                  [cb, currentFrameTs](jsi::Runtime& target) {
                    const double now = android::nowMs();
                    currentFrameTs->store(now, std::memory_order_release);
                    const jsi::Value ts(now);
                    (void)cb->call(target, &ts, static_cast<size_t>(1));
                    (void)target.drainMicrotasks();
                  });
              return jsi::Value::undefined();
            }));
  }

  const auto installScheduler = [&runtime, &global, weak, runtimeId, nextRafHandle,
                                 cancelledRafMu, cancelledRaf, frameNotifyArmed, currentFrameTs,
                                 workerRaf](const char* name, TaskSlot slot) {
    global.setProperty(
        runtime, name,
        jsi::Function::createFromHostFunction(
            runtime, jsi::PropNameID::forAscii(runtime, name), 1,
            [weak, runtimeId, slot, nextRafHandle, cancelledRafMu, cancelledRaf, frameNotifyArmed,
             currentFrameTs, workerRaf](
                jsi::Runtime& rt, const jsi::Value&, const jsi::Value* args, size_t count) {
              const std::shared_ptr<WorkletsEngine> engine = weak.lock();
              if (engine == nullptr || count < 1 || !args[0].isObject() ||
                  !args[0].getObject(rt).isFunction(rt)) {
                return jsi::Value::undefined();
              }
              auto callback =
                  std::make_shared<jsi::Function>(args[0].getObject(rt).getFunction(rt));
              const uint32_t handle = nextRafHandle->fetch_add(1, std::memory_order_acq_rel);
              const bool isFrame = (slot == TaskSlot::Frame);
              if (isFrame && runtimeId != kUiRuntimeId) {
                bool shouldStart = false;
                {
                  std::lock_guard<std::mutex> guard(workerRaf->mu);
                  workerRaf->pending.push_back(
                      [callback, handle, cancelledRafMu, cancelledRaf](jsi::Runtime& target,
                                                                       double frameTs) {
                        {
                          std::lock_guard<std::mutex> cguard(*cancelledRafMu);
                          if (cancelledRaf->erase(handle) > 0) {
                            return;
                          }
                        }
                        const jsi::Value ts(frameTs);
                        (void)callback->call(target, &ts, static_cast<size_t>(1));
                        (void)target.drainMicrotasks();
                      });
                  if (!workerRaf->armed) {
                    workerRaf->armed = true;
                    shouldStart = true;
                  }
                }
                if (shouldStart) {
                  std::thread([weak, runtimeId, workerRaf]() {
                    std::this_thread::sleep_for(std::chrono::milliseconds(16));
                    const std::shared_ptr<WorkletsEngine> eng = weak.lock();
                    if (eng == nullptr || !eng->isRuntimeAlive(runtimeId)) {
                      std::lock_guard<std::mutex> guard(workerRaf->mu);
                      workerRaf->pending.clear();
                      workerRaf->armed = false;
                      return;
                    }
                    (void)eng->postToRuntime(runtimeId, [workerRaf](jsi::Runtime& target) {
                      std::vector<std::function<void(jsi::Runtime&, double)>> batch;
                      {
                        std::lock_guard<std::mutex> guard(workerRaf->mu);
                        batch.swap(workerRaf->pending);
                        workerRaf->armed = false;
                      }
                      const double frameTs = android::nowMs();
                      for (auto& fn : batch) {
                        fn(target, frameTs);
                      }
                    });
                  }).detach();
                }
                return jsi::Value(static_cast<double>(handle));
              }
              const bool isUiFrameSlot =
                  (runtimeId == kUiRuntimeId) &&
                  (slot == TaskSlot::Frame || slot == TaskSlot::FrameFinalizer);
              if (isUiFrameSlot && !frameNotifyArmed->exchange(true, std::memory_order_acq_rel)) {
                const jsi::Value nativeRaf =
                    rt.global().getProperty(rt, "__nativeRequestAnimationFrame");
                if (nativeRaf.isObject() && nativeRaf.getObject(rt).isFunction(rt)) {
                  jsi::Function noop = jsi::Function::createFromHostFunction(
                      rt, jsi::PropNameID::forAscii(rt, "_frameTick"), 1,
                      [frameNotifyArmed, currentFrameTs](jsi::Runtime&, const jsi::Value&,
                                                         const jsi::Value* tickArgs,
                                                         size_t tickCount) {
                        frameNotifyArmed->store(false, std::memory_order_release);
                        if (tickCount >= 1 && tickArgs[0].isNumber()) {
                          currentFrameTs->store(tickArgs[0].getNumber(), std::memory_order_release);
                        }
                        return jsi::Value::undefined();
                      });
                  (void)nativeRaf.getObject(rt).getFunction(rt).call(rt, std::move(noop));
                } else {
                  frameNotifyArmed->store(false, std::memory_order_release);
                }
              }
              const bool posted = engine->postScheduled(
                  runtimeId, slot,
                  [weak, runtimeId, callback, handle, isFrame, cancelledRafMu, cancelledRaf,
                   frameNotifyArmed, isUiFrameSlot](jsi::Runtime& target) {
                    if (isUiFrameSlot) {
                      frameNotifyArmed->store(false, std::memory_order_release);
                    }
                    if (isFrame) {
                      {
                        std::lock_guard<std::mutex> guard(*cancelledRafMu);
                        if (cancelledRaf->erase(handle) > 0) {
                          return;
                        }
                      }
                      double frameTs = 0.0;
                      if (const std::shared_ptr<WorkletsEngine> eng = weak.lock()) {
                        if (RuntimeContext* ctx = eng->contextOf(runtimeId)) {
                          frameTs = ctx->frameTimestampMs.load(std::memory_order_acquire);
                        }
                      }
                      if (frameTs <= 0.0) {
                        frameTs = android::nowMs();
                      }
                      const jsi::Value ts(frameTs);
                      (void)callback->call(target, &ts, static_cast<size_t>(1));
                      (void)target.drainMicrotasks();
                      return;
                    }
                    (void)callback->call(target);
                    (void)target.drainMicrotasks();
                  });
              return jsi::Value(static_cast<double>(posted ? handle : 0));
            }));
  };
  if (runtimeId == kUiRuntimeId) {
    // Direct native frame scheduler: posts straight to UiRuntimeHost::postFrame
    // without recursing into `__nativeRequestAnimationFrame`, so ReJest's
    // `mockAnimationTimer` advances the mock clock by +16ms exactly once per frame.
    auto nextNativeRafHandle = std::make_shared<std::atomic<uint32_t>>(1);
    global.setProperty(
        runtime, "__nativeRequestAnimationFrame",
        jsi::Function::createFromHostFunction(
            runtime, jsi::PropNameID::forAscii(runtime, "__nativeRequestAnimationFrame"), 1,
            [weak, runtimeId, nextNativeRafHandle, cancelledRafMu, cancelledRaf](
                jsi::Runtime& rt, const jsi::Value&, const jsi::Value* args, size_t count) {
              const std::shared_ptr<WorkletsEngine> engine = weak.lock();
              if (engine == nullptr || count < 1 || !args[0].isObject() ||
                  !args[0].getObject(rt).isFunction(rt)) {
                return jsi::Value(0);
              }
              auto callback = std::make_shared<jsi::Function>(args[0].getObject(rt).getFunction(rt));
              const uint32_t handle = nextNativeRafHandle->fetch_add(1, std::memory_order_acq_rel);
              const bool posted = engine->postScheduled(
                  runtimeId, TaskSlot::Frame,
                  [weak, runtimeId, callback, handle, cancelledRafMu, cancelledRaf](
                      jsi::Runtime& target) {
                    {
                      std::lock_guard<std::mutex> guard(*cancelledRafMu);
                      if (cancelledRaf->erase(handle) > 0) {
                        return;
                      }
                    }
                    double frameTs = 0.0;
                    if (const std::shared_ptr<WorkletsEngine> eng = weak.lock()) {
                      if (RuntimeContext* ctx = eng->contextOf(runtimeId)) {
                        frameTs = ctx->frameTimestampMs.load(std::memory_order_acquire);
                      }
                    }
                    if (frameTs <= 0.0) {
                      frameTs = android::nowMs();
                    }
                    const jsi::Value ts(frameTs);
                    (void)callback->call(target, &ts, static_cast<size_t>(1));
                    (void)target.drainMicrotasks();
                  });
              return jsi::Value(static_cast<double>(posted ? handle : 0));
            }));
  }
  installScheduler("requestAnimationFrame", TaskSlot::Frame);
  if (runtimeId == kUiRuntimeId) {
    installScheduler("requestAnimationFrameFinalizer", TaskSlot::FrameFinalizer);
  }
  // Route `queueMicrotask` through Hermes's native microtask queue so it
  // interleaves in strict FIFO order with Promise reactions.
  global.setProperty(
      runtime, "queueMicrotask",
      jsi::Function::createFromHostFunction(
          runtime, jsi::PropNameID::forAscii(runtime, "queueMicrotask"), 1,
          [](jsi::Runtime& rt, const jsi::Value&, const jsi::Value* args, size_t count) {
            if (count < 1 || !args[0].isObject() || !args[0].getObject(rt).isFunction(rt)) {
              return jsi::Value::undefined();
            }
            const jsi::Function promise = rt.global().getPropertyAsFunction(rt, "Promise");
            const jsi::Value resolved =
                promise.getPropertyAsFunction(rt, "resolve").callWithThis(rt, promise);
            const jsi::Object resolvedObj = resolved.getObject(rt);
            (void)resolvedObj.getPropertyAsFunction(rt, "then")
                .callWithThis(rt, resolvedObj, args[0]);
            return jsi::Value::undefined();
          }));
  global.setProperty(
      runtime, "cancelAnimationFrame",
      jsi::Function::createFromHostFunction(
          runtime, jsi::PropNameID::forAscii(runtime, "cancelAnimationFrame"), 1,
          [cancelledRafMu, cancelledRaf](jsi::Runtime&, const jsi::Value&,
                                         const jsi::Value* args, size_t count) {
            if (count >= 1 && args[0].isNumber()) {
              const uint32_t handle = static_cast<uint32_t>(args[0].getNumber());
              std::lock_guard<std::mutex> guard(*cancelledRafMu);
              cancelledRaf->insert(handle);
            }
            return jsi::Value::undefined();
          }));

  // Single ordered timer scheduler per runtime: eliminates per-timer thread
  // races and guarantees strict `(deadline, seq)` FIFO execution order across
  // `setImmediate`, `setTimeout`, and `setInterval`.
  struct TimerItem {
    uint64_t deadlineUs;
    uint64_t seq;
    uint32_t handle;
    uint32_t intervalUs;
    bool repeating;
    std::shared_ptr<jsi::Function> callback;
    std::shared_ptr<std::vector<jsi::Value>> extraArgs;
  };
  struct TimerScheduler {
    std::mutex mu;
    std::condition_variable cv;
    std::vector<TimerItem> queue;
    std::unordered_set<uint32_t> active;
    uint64_t nextSeq{1};
    std::atomic<uint32_t> nextHandle{1};
    bool started{false};

    static uint64_t nowUs() noexcept {
      return static_cast<uint64_t>(android::nowMs() * 1000.0);
    }

    void ensureThread(const std::shared_ptr<TimerScheduler>& self,
                      std::weak_ptr<WorkletsEngine> weakEngine,
                      uint32_t targetRuntimeId) {
      if (started) {
        return;
      }
      started = true;
      std::thread([self, weakEngine, targetRuntimeId]() {
        for (;;) {
          TimerItem due;
          bool hasDue = false;
          {
            std::unique_lock<std::mutex> lock(self->mu);
            for (;;) {
              const std::shared_ptr<WorkletsEngine> eng = weakEngine.lock();
              if (eng == nullptr || !eng->isRuntimeAlive(targetRuntimeId)) {
                self->queue.clear();
                self->active.clear();
                return;
              }
              if (targetRuntimeId == kUiRuntimeId && eng->isUiPaused()) {
                self->cv.wait_for(lock, std::chrono::milliseconds(16));
                continue;
              }
              if (self->queue.empty()) {
                self->cv.wait_for(lock, std::chrono::milliseconds(50));
                continue;
              }
              // Find the earliest `(deadlineUs, seq)` item.
              size_t bestIdx = 0;
              for (size_t i = 1; i < self->queue.size(); ++i) {
                const TimerItem& a = self->queue[i];
                const TimerItem& b = self->queue[bestIdx];
                if (a.deadlineUs < b.deadlineUs ||
                    (a.deadlineUs == b.deadlineUs && a.seq < b.seq)) {
                  bestIdx = i;
                }
              }
              const uint64_t now = nowUs();
              if (self->queue[bestIdx].deadlineUs > now) {
                const uint64_t waitUs =
                    std::min<uint64_t>(self->queue[bestIdx].deadlineUs - now, 50000u);
                self->cv.wait_for(lock, std::chrono::microseconds(waitUs));
                continue;
              }
              due = self->queue[bestIdx];
              self->queue.erase(self->queue.begin() + static_cast<ptrdiff_t>(bestIdx));
              if (self->active.count(due.handle) == 0) {
                continue;
              }
              if (due.repeating) {
                TimerItem next = due;
                next.deadlineUs = now + std::max<uint32_t>(due.intervalUs, 1000u);
                next.seq = self->nextSeq++;
                self->queue.push_back(std::move(next));
              }
              hasDue = true;
              break;
            }
          }
          if (!hasDue) {
            continue;
          }
          const std::shared_ptr<WorkletsEngine> eng = weakEngine.lock();
          if (eng == nullptr || !eng->isRuntimeAlive(targetRuntimeId)) {
            return;
          }
          (void)eng->postToRuntime(
              targetRuntimeId,
              [cb = std::move(due.callback), extra = std::move(due.extraArgs),
               handle = due.handle, repeating = due.repeating, self](jsi::Runtime& target) {
                {
                  std::lock_guard<std::mutex> guard(self->mu);
                  if (repeating) {
                    if (self->active.count(handle) == 0) {
                      return;
                    }
                  } else {
                    if (self->active.erase(handle) == 0) {
                      return;
                    }
                  }
                }
                if (extra->empty()) {
                  (void)cb->call(target);
                } else {
                  (void)cb->call(target, static_cast<const jsi::Value*>(extra->data()),
                                 extra->size());
                }
                (void)target.drainMicrotasks();
              });
        }
      }).detach();
    }
  };
  auto scheduler = std::make_shared<TimerScheduler>();

  const auto scheduleTimer = [weak, runtimeId, scheduler, frameNotifyArmed](
                                 jsi::Runtime& rt,
                                 const jsi::Value* args,
                                 size_t count,
                                 size_t firstExtraArg,
                                 uint32_t delayMs,
                                 bool repeating) -> jsi::Value {
    const std::shared_ptr<WorkletsEngine> engine = weak.lock();
    if (engine == nullptr || count < 1 || !args[0].isObject() ||
        !args[0].getObject(rt).isFunction(rt)) {
      return jsi::Value(0);
    }
    auto callback = std::make_shared<jsi::Function>(args[0].getObject(rt).getFunction(rt));
    auto extraArgs = std::make_shared<std::vector<jsi::Value>>();
    for (size_t i = firstExtraArg; i < count; ++i) {
      extraArgs->emplace_back(rt, args[i]);
    }
    const uint32_t handle = scheduler->nextHandle.fetch_add(1, std::memory_order_acq_rel);
    bool inUiFrame = false;
    if (runtimeId == kUiRuntimeId) {
      if (RuntimeContext* ctx = engine->contextOf(kUiRuntimeId)) {
        inUiFrame = ctx->frameTimestampMs.load(std::memory_order_acquire) > 0.0;
      }
    }
    const uint32_t effectiveDelayMs =
        (runtimeId == kUiRuntimeId && delayMs == 0)
            ? (inUiFrame ? 28u
                         : (frameNotifyArmed->load(std::memory_order_acquire) ? 22u : 0u))
            : delayMs;
    const uint32_t delayUs = effectiveDelayMs * 1000u;
    {
      std::lock_guard<std::mutex> guard(scheduler->mu);
      scheduler->active.insert(handle);
      scheduler->queue.push_back(TimerItem{
          TimerScheduler::nowUs() + delayUs,
          scheduler->nextSeq++,
          handle,
          delayUs,
          repeating,
          std::move(callback),
          std::move(extraArgs),
      });
      scheduler->ensureThread(scheduler, weak, runtimeId);
    }
    scheduler->cv.notify_one();
    return jsi::Value(static_cast<double>(handle));
  };

  global.setProperty(
      runtime, "setImmediate",
      jsi::Function::createFromHostFunction(
          runtime, jsi::PropNameID::forAscii(runtime, "setImmediate"), 1,
          [scheduleTimer](jsi::Runtime& rt, const jsi::Value&, const jsi::Value* args,
                          size_t count) {
            return scheduleTimer(rt, args, count, 1, 0u, false);
          }));

  const auto installTimer = [&runtime, &global, scheduleTimer](const char* name, bool repeating) {
    global.setProperty(
        runtime, name,
        jsi::Function::createFromHostFunction(
            runtime, jsi::PropNameID::forAscii(runtime, name), 2,
            [scheduleTimer, repeating](jsi::Runtime& rt, const jsi::Value&, const jsi::Value* args,
                                       size_t count) {
              const double rawDelay = (count >= 2 && args[1].isNumber()) ? args[1].getNumber() : 0.0;
              const uint32_t delayMs =
                  rawDelay > 0.0 ? static_cast<uint32_t>(std::min(rawDelay, 60000.0)) : 0u;
              return scheduleTimer(rt, args, count, 2, delayMs, repeating);
            }));
  };
  installTimer("setTimeout", false);
  installTimer("setInterval", true);

  const auto installClearTimer = [&runtime, &global, scheduler](const char* name) {
    global.setProperty(
        runtime, name,
        jsi::Function::createFromHostFunction(
            runtime, jsi::PropNameID::forAscii(runtime, name), 1,
            [scheduler](jsi::Runtime&, const jsi::Value&, const jsi::Value* args, size_t count) {
              if (count >= 1 && args[0].isNumber()) {
                const uint32_t handle = static_cast<uint32_t>(args[0].getNumber());
                std::lock_guard<std::mutex> guard(scheduler->mu);
                scheduler->active.erase(handle);
              }
              return jsi::Value::undefined();
            }));
  };
  installClearTimer("clearTimeout");
  installClearTimer("clearInterval");
  installClearTimer("clearImmediate");
}

void WorkletsEngine::installNetworkingGlobals(RuntimeContext& context) {
  jsi::Runtime& runtime = *context.runtime;
  jsi::Object global = runtime.global();
  std::weak_ptr<WorkletsEngine> weak = weak_from_this();
  const uint32_t runtimeId = context.runtimeId;

  global.setProperty(
      runtime, "__workletsHttpSend",
      jsi::Function::createFromHostFunction(
          runtime, jsi::PropNameID::forAscii(runtime, "__workletsHttpSend"), 5,
          [weak, runtimeId](jsi::Runtime& rt, const jsi::Value&, const jsi::Value* args,
                            size_t count) {
            const std::shared_ptr<WorkletsEngine> engine = weak.lock();
            if (engine == nullptr || count < 5 || !args[4].isObject() ||
                !args[4].getObject(rt).isFunction(rt)) {
              return jsi::Value::undefined();
            }
            const std::string method =
                args[0].isString() ? args[0].getString(rt).utf8(rt) : std::string("GET");
            const std::string url = args[1].isString() ? args[1].getString(rt).utf8(rt) : std::string();
            const std::string headersJson =
                args[2].isString() ? args[2].getString(rt).utf8(rt) : std::string("{}");
            std::vector<uint8_t> bodyBytes;
            if (args[3].isString()) {
              const std::string s = args[3].getString(rt).utf8(rt);
              bodyBytes.assign(s.begin(), s.end());
            } else if (args[3].isObject()) {
              jsi::Object bObj = args[3].getObject(rt);
              if (bObj.isArrayBuffer(rt)) {
                jsi::ArrayBuffer ab = bObj.getArrayBuffer(rt);
                const size_t n = ab.size(rt);
                bodyBytes.resize(n);
                if (n > 0) {
                  std::memcpy(bodyBytes.data(), ab.data(rt), n);
                }
              } else if (bObj.isTypedArray(rt)) {
                jsi::TypedArray ta = bObj.getTypedArray(rt);
                jsi::ArrayBuffer ab = ta.buffer(rt);
                const size_t off = ta.byteOffset(rt);
                const size_t n = ta.byteLength(rt);
                if (n > 0 && off + n <= ab.size(rt)) {
                  bodyBytes.resize(n);
                  std::memcpy(bodyBytes.data(), ab.data(rt) + off, n);
                }
              }
            }
            uint64_t cbId = 0;
            if (RuntimeContext* callerCtx = engine->contextOf(runtimeId)) {
              cbId = callerCtx->nextAsyncCallbackId++;
              callerCtx->asyncCallbacks[cbId] =
                  std::make_shared<jsi::Function>(args[4].getObject(rt).getFunction(rt));
            }
            std::thread([weak, runtimeId, method, url, headersJson,
                         bodyBytes = std::move(bodyBytes), cbId]() {
              android::JavaBridge::HttpResponse resp =
                  android::JavaBridge::shared().httpRequest(method, url, headersJson, bodyBytes);
              const std::shared_ptr<WorkletsEngine> eng = weak.lock();
              if (eng == nullptr || !eng->isRuntimeAlive(runtimeId)) {
                return;
              }
              auto sharedResp = std::make_shared<android::JavaBridge::HttpResponse>(std::move(resp));
              (void)eng->postToRuntime(runtimeId, [weak, runtimeId, cbId, sharedResp](jsi::Runtime& target) {
                const std::shared_ptr<WorkletsEngine> live = weak.lock();
                if (live == nullptr) {
                  return;
                }
                RuntimeContext* targetCtx = live->contextOf(runtimeId);
                if (targetCtx == nullptr || targetCtx->runtime != &target) {
                  return;
                }
                auto it = targetCtx->asyncCallbacks.find(cbId);
                if (it == targetCtx->asyncCallbacks.end() || it->second == nullptr) {
                  return;
                }
                std::shared_ptr<jsi::Function> onDone = std::move(it->second);
                targetCtx->asyncCallbacks.erase(it);
                jsi::Object res(target);
                res.setProperty(target, "status", jsi::Value(sharedResp->status));
                res.setProperty(target, "statusText",
                                jsi::String::createFromUtf8(target, sharedResp->statusText));
                res.setProperty(target, "headersJson",
                                jsi::String::createFromUtf8(target, sharedResp->headersJson));
                res.setProperty(target, "url",
                                jsi::String::createFromUtf8(target, sharedResp->finalUrl));
                res.setProperty(
                    target, "decodedText",
                    jsi::String::createFromUtf8(
                        target, reinterpret_cast<const uint8_t*>(sharedResp->decodedText.data()),
                        sharedResp->decodedText.size()));
                res.setProperty(target, "error",
                                jsi::String::createFromUtf8(target, sharedResp->error));
                const jsi::Value abCtor = target.global().getProperty(target, "ArrayBuffer");
                if (abCtor.isObject() && abCtor.getObject(target).isFunction(target)) {
                  jsi::Value bufVal =
                      abCtor.getObject(target).getFunction(target).callAsConstructor(
                          target, jsi::Value(static_cast<double>(sharedResp->body.size())));
                  if (bufVal.isObject()) {
                    jsi::ArrayBuffer ab = bufVal.getObject(target).getArrayBuffer(target);
                    if (!sharedResp->body.empty()) {
                      std::memcpy(ab.data(target), sharedResp->body.data(),
                                  sharedResp->body.size());
                    }
                    res.setProperty(target, "body", std::move(bufVal));
                  }
                }
                const jsi::Value arg(target, res);
                (void)onDone->call(target, &arg, static_cast<size_t>(1));
                (void)target.drainMicrotasks();
              });
            }).detach();
            return jsi::Value::undefined();
          }));

  static std::atomic<int32_t> sNextWsId{1};
  global.setProperty(
      runtime, "__workletsWsOpen",
      jsi::Function::createFromHostFunction(
          runtime, jsi::PropNameID::forAscii(runtime, "__workletsWsOpen"), 3,
          [weak, runtimeId](jsi::Runtime& rt, const jsi::Value&, const jsi::Value* args,
                            size_t count) {
            if (count < 3 || !args[0].isString() || !args[2].isObject() ||
                !args[2].getObject(rt).isFunction(rt)) {
              return jsi::Value(0);
            }
            const std::string url = args[0].getString(rt).utf8(rt);
            const std::string protocols = args[1].isString() ? args[1].getString(rt).utf8(rt) : "";
            const std::shared_ptr<WorkletsEngine> engine = weak.lock();
            if (engine == nullptr) {
              return jsi::Value(0);
            }
            uint64_t wsCbId = 0;
            if (RuntimeContext* callerCtx = engine->contextOf(runtimeId)) {
              wsCbId = callerCtx->nextAsyncCallbackId++;
              callerCtx->asyncCallbacks[wsCbId] =
                  std::make_shared<jsi::Function>(args[2].getObject(rt).getFunction(rt));
            }
            const int32_t wsId = sNextWsId.fetch_add(1, std::memory_order_acq_rel);
            android::JavaBridge::shared().registerWsHandler(
                wsId, [weak, runtimeId, wsCbId](int32_t kind, int32_t code,
                                                const std::string& text,
                                                const std::vector<uint8_t>& binary) {
                  const std::shared_ptr<WorkletsEngine> eng = weak.lock();
                  if (eng == nullptr || !eng->isRuntimeAlive(runtimeId)) {
                    return;
                  }
                  (void)eng->postToRuntime(
                      runtimeId, [weak, runtimeId, wsCbId, kind, code, text,
                                  binary](jsi::Runtime& target) {
                        const std::shared_ptr<WorkletsEngine> live = weak.lock();
                        if (live == nullptr) {
                          return;
                        }
                        RuntimeContext* targetCtx = live->contextOf(runtimeId);
                        if (targetCtx == nullptr || targetCtx->runtime != &target) {
                          return;
                        }
                        auto it = targetCtx->asyncCallbacks.find(wsCbId);
                        if (it == targetCtx->asyncCallbacks.end() || it->second == nullptr) {
                          return;
                        }
                        std::shared_ptr<jsi::Function> callback = it->second;
                        if (kind == 4) {
                          targetCtx->asyncCallbacks.erase(it);
                        }
                        jsi::Object ev(target);
                        ev.setProperty(target, "kind", jsi::Value(kind));
                        ev.setProperty(target, "code", jsi::Value(code));
                        if (kind == 1) {
                          ev.setProperty(
                              target, "text",
                              jsi::String::createFromUtf8(target, binary.data(), binary.size()));
                        } else {
                          ev.setProperty(target, "text", jsi::String::createFromUtf8(target, text));
                        }
                        if (kind == 2) {
                          const jsi::Function abCtor =
                              target.global().getPropertyAsFunction(target, "ArrayBuffer");
                          jsi::Value abVal = abCtor.callAsConstructor(
                              target, jsi::Value(static_cast<double>(binary.size())));
                          if (abVal.isObject() && abVal.getObject(target).isArrayBuffer(target)) {
                            jsi::ArrayBuffer ab = abVal.getObject(target).getArrayBuffer(target);
                            if (!binary.empty()) {
                              std::memcpy(ab.data(target), binary.data(), binary.size());
                            }
                            ev.setProperty(target, "binary", std::move(abVal));
                          }
                        }
                        const jsi::Value evVal(std::move(ev));
                        (void)callback->call(target, &evVal, static_cast<size_t>(1));
                        (void)target.drainMicrotasks();
                      });
                });
            android::JavaBridge::shared().wsConnect(wsId, url, protocols);
            return jsi::Value(wsId);
          }));
  global.setProperty(
      runtime, "__workletsWsSend",
      jsi::Function::createFromHostFunction(
          runtime, jsi::PropNameID::forAscii(runtime, "__workletsWsSend"), 2,
          [](jsi::Runtime& rt, const jsi::Value&, const jsi::Value* args, size_t count) {
            if (count < 2 || !args[0].isNumber()) {
              return jsi::Value(false);
            }
            const int32_t wsId = static_cast<int32_t>(args[0].getNumber());
            if (args[1].isString()) {
              return jsi::Value(
                  android::JavaBridge::shared().wsSendText(wsId, args[1].getString(rt).utf8(rt)));
            }
            if (args[1].isObject()) {
              jsi::Object obj = args[1].getObject(rt);
              if (obj.isArrayBuffer(rt)) {
                jsi::ArrayBuffer ab = obj.getArrayBuffer(rt);
                const size_t n = ab.size(rt);
                std::vector<uint8_t> bytes(n);
                if (n > 0) {
                  std::memcpy(bytes.data(), ab.data(rt), n);
                }
                return jsi::Value(android::JavaBridge::shared().wsSendBinary(wsId, bytes));
              }
              if (obj.isTypedArray(rt)) {
                jsi::TypedArray ta = obj.getTypedArray(rt);
                jsi::ArrayBuffer ab = ta.buffer(rt);
                const size_t off = ta.byteOffset(rt);
                const size_t len = ta.byteLength(rt);
                std::vector<uint8_t> bytes(len);
                if (len > 0) {
                  std::memcpy(bytes.data(), ab.data(rt) + off, len);
                }
                return jsi::Value(android::JavaBridge::shared().wsSendBinary(wsId, bytes));
              }
            }
            return jsi::Value(false);
          }));
  global.setProperty(
      runtime, "__workletsWsClose",
      jsi::Function::createFromHostFunction(
          runtime, jsi::PropNameID::forAscii(runtime, "__workletsWsClose"), 3,
          [](jsi::Runtime& rt, const jsi::Value&, const jsi::Value* args, size_t count) {
            if (count < 1 || !args[0].isNumber()) {
              return jsi::Value::undefined();
            }
            const int32_t wsId = static_cast<int32_t>(args[0].getNumber());
            const int32_t code =
                (count >= 2 && args[1].isNumber()) ? static_cast<int32_t>(args[1].getNumber()) : 1000;
            const std::string reason =
                (count >= 3 && args[2].isString()) ? args[2].getString(rt).utf8(rt) : "";
            android::JavaBridge::shared().wsClose(wsId, code, reason);
            return jsi::Value::undefined();
          }));

  // Clean-room Web networking APIs for Worklet Runtimes in Bundle Mode.
  static constexpr const char* kNetworkingShim = R"JS(
(function(g) {
  function utf8Decode(bytes) {
    var out = '';
    var i = 0;
    var n = bytes.length;
    while (i < n) {
      var c = bytes[i++];
      if (c < 0x80) {
        out += String.fromCharCode(c);
      } else if ((c & 0xe0) === 0xc0 && i < n) {
        var c2 = bytes[i++];
        if ((c2 & 0xc0) === 0x80) {
          var cp = ((c & 0x1f) << 6) | (c2 & 0x3f);
          out += cp >= 0x80 ? String.fromCharCode(cp) : '\uFFFD';
        } else { out += '\uFFFD'; i--; }
      } else if ((c & 0xf0) === 0xe0 && i + 1 < n) {
        var b2 = bytes[i++], b3 = bytes[i++];
        if ((b2 & 0xc0) === 0x80 && (b3 & 0xc0) === 0x80) {
          var cp3 = ((c & 0x0f) << 12) | ((b2 & 0x3f) << 6) | (b3 & 0x3f);
          out += (cp3 >= 0x800 && (cp3 < 0xd800 || cp3 > 0xdfff)) ? String.fromCharCode(cp3) : '\uFFFD';
        } else { out += '\uFFFD'; }
      } else if ((c & 0xf8) === 0xf0 && i + 2 < n) {
        var d2 = bytes[i++], d3 = bytes[i++], d4 = bytes[i++];
        if ((d2 & 0xc0) === 0x80 && (d3 & 0xc0) === 0x80 && (d4 & 0xc0) === 0x80) {
          var cp4 = ((c & 0x07) << 18) | ((d2 & 0x3f) << 12) | ((d3 & 0x3f) << 6) | (d4 & 0x3f);
          if (cp4 >= 0x10000 && cp4 <= 0x10ffff) {
            cp4 -= 0x10000;
            out += String.fromCharCode(0xd800 + (cp4 >> 10), 0xdc00 + (cp4 & 0x3ff));
          } else { out += '\uFFFD'; }
        } else { out += '\uFFFD'; }
      } else {
        out += '\uFFFD';
      }
    }
    return out;
  }
  function utf8Encode(str) {
    var out = [];
    for (var i = 0; i < str.length; i++) {
      var c = str.charCodeAt(i);
      if (c < 0x80) out.push(c);
      else if (c < 0x800) out.push(0xc0 | (c >> 6), 0x80 | (c & 0x3f));
      else if (c >= 0xd800 && c <= 0xdbff && i + 1 < str.length) {
        var lo = str.charCodeAt(++i);
        var cp = 0x10000 + (((c - 0xd800) << 10) | (lo - 0xdc00));
        out.push(0xf0 | (cp >> 18), 0x80 | ((cp >> 12) & 0x3f), 0x80 | ((cp >> 6) & 0x3f), 0x80 | (cp & 0x3f));
      } else {
        out.push(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f));
      }
    }
    return new Uint8Array(out);
  }
  function AbortSignal() {
    this.aborted = false;
    this.reason = undefined;
    this.onabort = null;
    this._listeners = [];
  }
  AbortSignal.prototype.addEventListener = function(type, fn) {
    if (type === 'abort' && typeof fn === 'function') this._listeners.push(fn);
  };
  AbortSignal.prototype.removeEventListener = function(type, fn) {
    if (type === 'abort') this._listeners = this._listeners.filter(function(f) { return f !== fn; });
  };
  AbortSignal.prototype._trigger = function(reason) {
    if (this.aborted) return;
    this.aborted = true;
    var defaultReason = new Error('The operation was aborted.');
    defaultReason.name = 'AbortError';
    this.reason = reason !== undefined ? reason : defaultReason;
    if (typeof this.onabort === 'function') this.onabort({ type: 'abort' });
    for (var i = 0; i < this._listeners.length; i++) this._listeners[i]({ type: 'abort' });
  };
  function AbortController() {
    this.signal = new AbortSignal();
  }
  AbortController.prototype.abort = function(reason) { this.signal._trigger(reason); };

  function Headers(init) {
    this._map = {};
    if (init instanceof Headers) {
      var self = this;
      init.forEach(function(v, k) { self.append(k, v); });
    } else if (Array.isArray(init)) {
      for (var i = 0; i < init.length; i++) this.append(init[i][0], init[i][1]);
    } else if (init && typeof init === 'object') {
      var ks = Object.keys(init);
      for (var j = 0; j < ks.length; j++) this.set(ks[j], init[ks[j]]);
    }
  }
  Headers.prototype.append = function(k, v) {
    var key = String(k).toLowerCase();
    this._map[key] = this._map[key] !== undefined ? this._map[key] + ', ' + String(v) : String(v);
  };
  Headers.prototype.set = function(k, v) { this._map[String(k).toLowerCase()] = String(v); };
  Headers.prototype.get = function(k) { var v = this._map[String(k).toLowerCase()]; return v === undefined ? null : v; };
  Headers.prototype.has = function(k) { return this._map[String(k).toLowerCase()] !== undefined; };
  Headers.prototype.delete = function(k) { delete this._map[String(k).toLowerCase()]; };
  Headers.prototype.forEach = function(cb) {
    var ks = Object.keys(this._map);
    for (var i = 0; i < ks.length; i++) cb(this._map[ks[i]], ks[i], this);
  };

  function Blob(parts, opts) {
    var chunks = [];
    var total = 0;
    if (Array.isArray(parts)) {
      for (var i = 0; i < parts.length; i++) {
        var p = parts[i];
        var u8;
        if (p instanceof Blob) u8 = p._bytes;
        else if (p instanceof ArrayBuffer) u8 = new Uint8Array(p);
        else if (ArrayBuffer.isView(p)) u8 = new Uint8Array(p.buffer, p.byteOffset, p.byteLength);
        else u8 = utf8Encode(String(p));
        chunks.push(u8);
        total += u8.byteLength;
      }
    }
    var merged = new Uint8Array(total);
    var off = 0;
    for (var j = 0; j < chunks.length; j++) { merged.set(chunks[j], off); off += chunks[j].byteLength; }
    this._bytes = merged;
    this.size = total;
    this.type = opts && opts.type ? String(opts.type).toLowerCase() : '';
  }
  Blob.prototype.__getBytes = function() { return this._bytes; };
  Blob.prototype.arrayBuffer = function() {
    var copy = this._bytes.slice().buffer;
    return Promise.resolve(copy);
  };
  Blob.prototype.text = function() {
    return Promise.resolve(utf8Decode(this._bytes));
  };

  function FileReader() {
    this.readyState = 0;
    this.result = null;
    this.error = null;
    this.onload = null;
    this.onloadend = null;
    this.onerror = null;
    this._listeners = {};
  }
  FileReader.EMPTY = 0; FileReader.LOADING = 1; FileReader.DONE = 2;
  FileReader.prototype.addEventListener = function(t, fn) {
    if (!this._listeners[t]) this._listeners[t] = [];
    this._listeners[t].push(fn);
  };
  FileReader.prototype._emit = function(t) {
    var ev = { type: t, target: this };
    if (typeof this['on' + t] === 'function') this['on' + t](ev);
    var ls = this._listeners[t] || [];
    for (var i = 0; i < ls.length; i++) ls[i](ev);
  };
  FileReader.prototype.readAsText = function(blob) {
    var self = this;
    this.readyState = 1;
    setTimeout(function() {
      self.result = blob && blob._bytes ? utf8Decode(blob._bytes) : '';
      self.readyState = 2;
      self._emit('load');
      self._emit('loadend');
    }, 0);
  };
  FileReader.prototype.readAsArrayBuffer = function(blob) {
    var self = this;
    this.readyState = 1;
    setTimeout(function() {
      self.result = blob && blob._bytes ? blob._bytes.slice().buffer : new ArrayBuffer(0);
      self.readyState = 2;
      self._emit('load');
      self._emit('loadend');
    }, 0);
  };

  function XhrEventTarget() {
    this._listeners = {};
    this.onprogress = null; this.onload = null; this.onerror = null;
    this.onabort = null; this.ontimeout = null; this.onloadend = null;
  }
  XhrEventTarget.prototype.addEventListener = function(type, fn) {
    if (typeof fn !== 'function') return;
    if (!this._listeners[type]) this._listeners[type] = [];
    this._listeners[type].push(fn);
  };
  XhrEventTarget.prototype.removeEventListener = function(type, fn) {
    if (!this._listeners[type]) return;
    this._listeners[type] = this._listeners[type].filter(function(f) { return f !== fn; });
  };
  XhrEventTarget.prototype._emit = function(type, ev) {
    var e = ev || { type: type };
    var h = this['on' + type];
    if (typeof h === 'function') h.call(this, e);
    var ls = this._listeners[type];
    if (ls) for (var i = 0; i < ls.length; i++) ls[i].call(this, e);
  };

  function XMLHttpRequest() {
    this.readyState = 0;
    this.status = 0;
    this.statusText = '';
    this.responseType = '';
    this.responseText = '';
    this.response = '';
    this.responseURL = '';
    this.timeout = 0;
    this.withCredentials = false;
    this.upload = new XhrEventTarget();
    this.onreadystatechange = null;
    this.onload = null;
    this.onloadend = null;
    this.onerror = null;
    this.onabort = null;
    this.onprogress = null;
    this._method = 'GET';
    this._url = '';
    this._reqHeaders = {};
    this._respHeaders = {};
    this._aborted = false;
    this._listeners = {};
  }
  XMLHttpRequest.UNSENT = 0; XMLHttpRequest.OPENED = 1; XMLHttpRequest.HEADERS_RECEIVED = 2;
  XMLHttpRequest.LOADING = 3; XMLHttpRequest.DONE = 4;
  XMLHttpRequest.prototype.UNSENT = 0; XMLHttpRequest.prototype.OPENED = 1;
  XMLHttpRequest.prototype.HEADERS_RECEIVED = 2; XMLHttpRequest.prototype.LOADING = 3;
  XMLHttpRequest.prototype.DONE = 4;
  XMLHttpRequest.prototype.addEventListener = function(t, fn) {
    if (!this._listeners[t]) this._listeners[t] = [];
    this._listeners[t].push(fn);
  };
  XMLHttpRequest.prototype.removeEventListener = function(t, fn) {
    if (this._listeners[t]) this._listeners[t] = this._listeners[t].filter(function(f) { return f !== fn; });
  };
  XMLHttpRequest.prototype._emit = function(t, ev) {
    var e = ev || { type: t, target: this };
    if (typeof this['on' + t] === 'function') this['on' + t](e);
    var ls = this._listeners[t] || [];
    for (var i = 0; i < ls.length; i++) ls[i](e);
  };
  XMLHttpRequest.prototype.open = function(method, url) {
    var m = String(method || 'GET').toUpperCase();
    var u = String(url || '');
    if (m === 'TRACE' || m === 'TRACK' || m === 'CONNECT') {
      throw new Error('SecurityError: forbidden HTTP method ' + m);
    }
    if (!u || !/^https?:\/\//i.test(u)) {
      throw new Error('SyntaxError: unsupported URL ' + u);
    }
    this._method = m;
    this._url = u;
    this._reqHeaders = {};
    this._aborted = false;
    this.readyState = 1;
    this._emit('readystatechange');
  };
  XMLHttpRequest.prototype.setRequestHeader = function(k, v) {
    if (this.readyState !== 1) {
      throw new Error('InvalidStateError: setRequestHeader requires OPENED state');
    }
    var rawK = String(k);
    var rawV = String(v);
    if (!rawK || /[\r\n:\s]/.test(rawK) || /[\r\n]/.test(rawV)) {
      throw new Error('SyntaxError: invalid header');
    }
    var key = rawK.toLowerCase();
    this._reqHeaders[key] = this._reqHeaders[key] ? this._reqHeaders[key] + ', ' + rawV : rawV;
  };
  XMLHttpRequest.prototype.getResponseHeader = function(k) {
    var v = this._respHeaders[String(k).toLowerCase()];
    return v === undefined ? null : v;
  };
  XMLHttpRequest.prototype.getAllResponseHeaders = function() {
    var ks = Object.keys(this._respHeaders);
    var lines = [];
    for (var i = 0; i < ks.length; i++) lines.push(ks[i] + ': ' + this._respHeaders[ks[i]]);
    return lines.length ? lines.join('\r\n') + '\r\n' : '';
  };
  var xhrCookieJar = {};
  XMLHttpRequest.prototype.abort = function() {
    if (this.readyState === 0) return;
    if (this.readyState === 4) {
      this.readyState = 0;
      return;
    }
    this._aborted = true;
    this.readyState = 0;
    this._emit('abort');
    this._emit('loadend');
  };
  XMLHttpRequest.prototype.send = function(body) {
    if (this.readyState !== 1) {
      throw new Error('InvalidStateError: send requires OPENED state');
    }
    var self = this;
    var payload;
    if (body == null) {
      payload = '';
    } else if (body instanceof FormData || (typeof body === 'object' && Array.isArray(body._parts))) {
      var boundary = '----WorkletsFormBoundary7MA4YWxkTrZu0gW';
      var out = '';
      var parts = body._parts;
      for (var pi = 0; pi < parts.length; pi++) {
        var name = String(parts[pi][0]);
        var val = parts[pi][1];
        var fname = parts[pi][2];
        out += '--' + boundary + '\r\n';
        out += 'Content-Disposition: form-data; name="' + name + '"' + (fname ? '; filename="' + String(fname) + '"' : '') + '\r\n\r\n';
        out += (val instanceof Blob ? utf8Decode(val._bytes) : String(val)) + '\r\n';
      }
      out += '--' + boundary + '--\r\n';
      this._reqHeaders['content-type'] = 'multipart/form-data; boundary=' + boundary;
      payload = out;
    } else if (body instanceof Blob) {
      payload = body._bytes;
    } else if (ArrayBuffer.isView(body)) {
      payload = new Uint8Array(body.buffer, body.byteOffset, body.byteLength);
    } else {
      payload = body;
      if (typeof payload === 'string' && payload.length > 0 && !this._reqHeaders['content-type']) {
        this._reqHeaders['content-type'] = 'text/plain;charset=UTF-8';
      }
    }
    if (this._method === 'POST' && payload === '' && !this._reqHeaders['content-length']) {
      this._reqHeaders['content-length'] = '0';
    }
    if (this.withCredentials) {
      var ckKeys = Object.keys(xhrCookieJar);
      if (ckKeys.length > 0 && !this._reqHeaders['cookie']) {
        var pairs = [];
        for (var cki = 0; cki < ckKeys.length; cki++) pairs.push(ckKeys[cki] + '=' + xhrCookieJar[ckKeys[cki]]);
        this._reqHeaders['cookie'] = pairs.join('; ');
      }
    }
    var uploadTotal = typeof payload === 'string' ? utf8Encode(payload).byteLength : (payload && payload.byteLength ? payload.byteLength : 0);
    var timeoutId = null;
    if (this.timeout > 0) {
      timeoutId = setTimeout(function() {
        if (self._aborted || self.readyState === 4) return;
        self._aborted = true;
        self.readyState = 4;
        self._emit('readystatechange');
        self._emit('timeout');
        self._emit('loadend');
      }, this.timeout);
    }
    g.__workletsHttpSend(this._method, this._url, JSON.stringify(this._reqHeaders), payload, function(res) {
      if (timeoutId !== null) { clearTimeout(timeoutId); timeoutId = null; }
      if (self._aborted) return;
      if (uploadTotal > 0 && self.upload && typeof self.upload._emit === 'function') {
        self.upload._emit('progress', { type: 'progress', loaded: uploadTotal, total: uploadTotal, lengthComputable: true });
        self.upload._emit('load', { type: 'load', loaded: uploadTotal, total: uploadTotal, lengthComputable: true });
        self.upload._emit('loadend', { type: 'loadend', loaded: uploadTotal, total: uploadTotal, lengthComputable: true });
      }
      if (res.error) {
        self.readyState = 4;
        self._emit('readystatechange');
        self._emit('error');
        self._emit('loadend');
        return;
      }
      self.status = res.status;
      self.statusText = res.statusText || '';
      self.responseURL = res.url || self._url;
      try { self._respHeaders = JSON.parse(res.headersJson || '{}'); } catch (e) { self._respHeaders = {}; }
      if (self.withCredentials && self._respHeaders['set-cookie']) {
        var sc = String(self._respHeaders['set-cookie']).split(';')[0];
        var eq = sc.indexOf('=');
        if (eq > 0) xhrCookieJar[sc.slice(0, eq).trim()] = sc.slice(eq + 1).trim();
      }
      self.readyState = 2;
      self._emit('readystatechange');
      self.readyState = 3;
      self._emit('readystatechange');
      var buf = res.body || new ArrayBuffer(0);
      var bytes = new Uint8Array(buf);
      var clHeader = self.getResponseHeader('content-length');
      var hasCl = clHeader !== null && clHeader !== '' && !isNaN(Number(clHeader));
      var totalLen = hasCl ? Number(clHeader) : 0;
      if (bytes.byteLength >= 65536) {
        self._emit('progress', { type: 'progress', loaded: bytes.byteLength >> 1, total: totalLen, lengthComputable: hasCl });
      }
      self._emit('progress', { type: 'progress', loaded: bytes.byteLength, total: totalLen, lengthComputable: hasCl });
      if (self.responseType === 'arraybuffer') {
        self.response = buf;
      } else if (self.responseType === 'blob') {
        self.response = new Blob([buf], { type: self.getResponseHeader('content-type') || '' });
      } else {
        var text = typeof res.decodedText === 'string' ? res.decodedText : utf8Decode(bytes);
        self.responseText = text;
        self.response = self.responseType === 'json' ? (function() { try { return JSON.parse(text); } catch (e) { return null; } })() : text;
      }
      self.readyState = 4;
      self._emit('readystatechange');
      self._emit('load', { type: 'load', loaded: bytes.byteLength, total: totalLen, lengthComputable: hasCl });
      self._emit('loadend', { type: 'loadend', loaded: bytes.byteLength, total: totalLen, lengthComputable: hasCl });
    });
  };

  function Request(input, init) {
    this.url = typeof input === 'string' ? input : (input && input.url ? input.url : '');
    this.method = (init && init.method ? init.method : (input && input.method ? input.method : 'GET')).toUpperCase();
    this.headers = new Headers(init && init.headers ? init.headers : (input && input.headers ? input.headers : undefined));
    this.body = init && init.body !== undefined ? init.body : (input && input.body !== undefined ? input.body : null);
    this.signal = init && init.signal ? init.signal : null;
  }
  function Response(body, init) {
    this.status = init && init.status !== undefined ? init.status : 200;
    this.statusText = init && init.statusText !== undefined ? init.statusText : '';
    this.ok = this.status >= 200 && this.status < 300;
    this.headers = new Headers(init && init.headers);
    this.url = init && init.url ? init.url : '';
    this._body = body instanceof ArrayBuffer ? new Uint8Array(body) : (body instanceof Blob ? body._bytes : utf8Encode(body == null ? '' : String(body)));
  }
  Response.prototype.text = function() { return Promise.resolve(utf8Decode(this._body)); };
  Response.prototype.json = function() { return this.text().then(function(t) { return JSON.parse(t); }); };
  Response.prototype.arrayBuffer = function() { return Promise.resolve(this._body.slice().buffer); };
  Response.prototype.blob = function() { return Promise.resolve(new Blob([this._body], { type: this.headers.get('content-type') || '' })); };

  function fetch(input, init) {
    var req = input instanceof Request ? input : new Request(input, init);
    return new Promise(function(resolve, reject) {
      if (req.signal && req.signal.aborted) { reject(req.signal.reason || new Error('Aborted')); return; }
      var xhr = new XMLHttpRequest();
      xhr.responseType = 'arraybuffer';
      xhr.open(req.method, req.url);
      req.headers.forEach(function(v, k) { xhr.setRequestHeader(k, v); });
      if (req.signal) {
        req.signal.addEventListener('abort', function() { xhr.abort(); reject(req.signal.reason || new Error('Aborted')); });
      }
      xhr.onload = function() {
        resolve(new Response(xhr.response, { status: xhr.status, statusText: xhr.statusText, headers: xhr._respHeaders, url: xhr.responseURL }));
      };
      xhr.onerror = function() { reject(new TypeError('Network request failed')); };
      xhr.send(req.body);
    });
  }

  fetch.polyfill = true;

  function WebSocket(url, protocols) {
    this.url = String(url || '');
    this.protocol = '';
    this.extensions = '';
    this.bufferedAmount = 0;
    this.binaryType = 'blob';
    this.readyState = 0;
    this.onopen = null; this.onmessage = null; this.onerror = null; this.onclose = null;
    this._listeners = {};
    var protoHeader = Array.isArray(protocols) ? protocols.join(', ') : (protocols ? String(protocols) : '');
    var self = this;
    this._id = g.__workletsWsOpen(this.url, protoHeader, function(ev) {
      if (ev.kind === 0) {
        if (self.readyState !== 0) return;
        self.readyState = 1;
        self.protocol = ev.text || '';
        self._emit('open', { type: 'open' });
      } else if (ev.kind === 1) {
        if (self.readyState !== 1) return;
        self._emit('message', { type: 'message', data: ev.text });
      } else if (ev.kind === 2) {
        if (self.readyState !== 1) return;
        var ab = ev.binary || new ArrayBuffer(0);
        var data;
        if (self.binaryType === 'arraybuffer') {
          data = ab;
        } else {
          var BlobCtor = typeof g.Blob === 'function' ? g.Blob : Blob;
          try {
            data = new BlobCtor([ab]);
          } catch (_) {
            data = new Blob([ab]);
            if (typeof g.Blob === 'function' && g.Blob.prototype) {
              try { Object.setPrototypeOf(data, g.Blob.prototype); } catch (_e) {}
            }
          }
          if (typeof g.Blob === 'function' && !(data instanceof g.Blob) && g.Blob.prototype) {
            try { Object.setPrototypeOf(data, g.Blob.prototype); } catch (_e2) {}
          }
          if (typeof data.__getBytes !== 'function') {
            var copyBytes = new Uint8Array(ab);
            data.__getBytes = function() { return copyBytes; };
          }
        }
        self._emit('message', { type: 'message', data: data });
      } else if (ev.kind === 3) {
        self._emit('error', { type: 'error', message: ev.text || 'WebSocket error' });
      } else if (ev.kind === 4) {
        if (self.readyState === 3) return;
        self.readyState = 3;
        var closeCode = self._closedWithoutCode && (!ev.code || ev.code === 1000) ? 1005 : (ev.code || 1000);
        self._emit('close', { type: 'close', code: closeCode, reason: ev.text || '', wasClean: closeCode !== 1006 });
      }
    });
  }
  WebSocket.CONNECTING = 0; WebSocket.OPEN = 1; WebSocket.CLOSING = 2; WebSocket.CLOSED = 3;
  WebSocket.prototype.CONNECTING = 0; WebSocket.prototype.OPEN = 1; WebSocket.prototype.CLOSING = 2; WebSocket.prototype.CLOSED = 3;
  WebSocket.prototype.addEventListener = function(type, fn) {
    if (typeof fn !== 'function') return;
    if (!this._listeners[type]) this._listeners[type] = [];
    this._listeners[type].push(fn);
  };
  WebSocket.prototype.removeEventListener = function(type, fn) {
    if (!this._listeners[type]) return;
    this._listeners[type] = this._listeners[type].filter(function(f) { return f !== fn; });
  };
  WebSocket.prototype._emit = function(type, ev) {
    var h = this['on' + type];
    if (typeof h === 'function') h.call(this, ev);
    var ls = this._listeners[type];
    if (ls) for (var i = 0; i < ls.length; i++) ls[i].call(this, ev);
  };
  WebSocket.prototype.send = function(data) {
    if (this.readyState !== 1) throw new Error('WebSocket is not open');
    if (data instanceof Blob) {
      g.__workletsWsSend(this._id, data._bytes);
    } else if (data instanceof ArrayBuffer || ArrayBuffer.isView(data)) {
      g.__workletsWsSend(this._id, data);
    } else {
      g.__workletsWsSend(this._id, String(data));
    }
  };
  WebSocket.prototype.close = function(code, reason) {
    if (this.readyState === 2 || this.readyState === 3) return;
    var wasConnecting = this.readyState === 0;
    this._closedWithoutCode = code === undefined;
    this.readyState = 2;
    g.__workletsWsClose(this._id, code !== undefined ? Number(code) : 0, reason !== undefined ? String(reason) : '');
    if (wasConnecting) {
      // Rfc6455Conn.closeFromClient emits error + close(1006) immediately.
    }
  };

  function FormData() {
    this._parts = [];
  }
  FormData.prototype.append = function(k, v, filename) { this._parts.push([String(k), v, filename]); };
  FormData.prototype.getParts = function() { return this._parts.slice(); };

  g.AbortSignal = AbortSignal;
  g.AbortController = AbortController;
  g.Headers = Headers;
  g.Blob = Blob;
  g.FormData = FormData;
  g.FileReader = FileReader;
  g.XMLHttpRequest = XMLHttpRequest;
  g.Request = Request;
  g.Response = Response;
  g.fetch = fetch;
  g.WebSocket = WebSocket;
})(globalThis);
)JS";
  try {
    (void)runtime.evaluateJavaScript(
        std::make_shared<jsi::StringBuffer>(kNetworkingShim), "worklets-networking.js");
  } catch (const jsi::JSError& err) {
    android::logError("installNetworkingGlobals failed: %s", err.getMessage().c_str());
  }
}

void WorkletsEngine::installProxyObject(RuntimeContext& context) {
  jsi::Runtime& runtime = *context.runtime;
  const std::shared_ptr<WorkletsEngine> self = shared_from_this();
  auto proxy = std::make_shared<WorkletsProxy>(self, context.runtimeId);
  runtime.global().setProperty(
      runtime, kProxyProperty,
      jsi::Object::createFromHostObject(runtime, std::move(proxy)));
}

// --- minting ----------------------------------------------------------------

std::shared_ptr<NativeSerializable> WorkletsEngine::mintEmpty(SerializableKind kind) {
  auto payload = std::make_shared<NativeSerializable>(kind);
  uint32_t slot = 0;
  uint32_t generation = 0;
  if (!serializables_.add(payload, slot, generation)) {
    // The bounded table is full: refuse loudly instead of dropping the value.
    refusals_.fetch_add(1, std::memory_order_acq_rel);
    return nullptr;
  }
  return payload;
}

std::shared_ptr<NativeSerializable> WorkletsEngine::mintValueFrame(
    RuntimeContext& context, std::shared_ptr<const reanimated_core::Frame> frame) {
  if (frame == nullptr) {
    return nullptr;
  }
  std::shared_ptr<NativeSerializable> payload = mintEmpty(SerializableKind::Value);
  if (payload == nullptr) {
    return nullptr;
  }
  payload->setPayload(std::move(frame));
  (void)context;
  return payload;
}

std::shared_ptr<NativeSerializable> WorkletsEngine::encodeValue(RuntimeContext& context,
                                                               const jsi::Value& value) {
  std::vector<std::pair<uint32_t, uint32_t>> childRefs;
  std::shared_ptr<const reanimated_core::Frame> frame = codec_.encode(context, value, &childRefs);
  if (frame == nullptr) {
    android::logWarn("could not encode a value of runtime %u", context.runtimeId);
    refusals_.fetch_add(1, std::memory_order_acq_rel);
    return nullptr;
  }
  std::shared_ptr<NativeSerializable> payload = mintValueFrame(context, std::move(frame));
  if (payload != nullptr && !childRefs.empty()) {
    payload->adoptChildRefs(weak_from_this(), &serializables_, std::move(childRefs));
  }
  return payload;
}

std::shared_ptr<NativeSerializable> WorkletsEngine::encodeEphemeralValue(
    RuntimeContext& context, const jsi::Value& value) {
  std::vector<std::pair<uint32_t, uint32_t>> childRefs;
  std::shared_ptr<const reanimated_core::Frame> frame = codec_.encode(context, value, &childRefs);
  if (frame == nullptr) {
    return nullptr;
  }
  auto payload = std::make_shared<NativeSerializable>(SerializableKind::Value);
  payload->setPayload(std::move(frame));
  if (!childRefs.empty()) {
    payload->adoptChildRefs(weak_from_this(), &serializables_, std::move(childRefs));
  }
  return payload;
}

std::shared_ptr<NativeSerializable> WorkletsEngine::encodePlainNative(
    RuntimeContext& context, const jsi::Value& value, bool shouldPersistRemote) {
  reanimated_core::assertNoCoreLockHeldForJsi();
  RW_ASSERT(context.runtime != nullptr);
  std::optional<reanimated_core::Frame> frame = context.bridge.encode(*context.runtime, value);
  if (!frame.has_value()) {
    return nullptr;
  }
  std::shared_ptr<NativeSerializable> payload =
      mintValueFrame(context, std::make_shared<const reanimated_core::Frame>(std::move(*frame)));
  if (payload != nullptr) {
    payload->setShouldPersistRemote(shouldPersistRemote);
  }
  return payload;
}

jsi::Value WorkletsEngine::makeReference(RuntimeContext& context,
                                         const std::shared_ptr<NativeSerializable>& payload) {
  jsi::Runtime& runtime = *context.runtime;
  RW_ASSERT(payload != nullptr);
  RW_ASSERT(payload->hasHandle());
  // Every JS reference, parent NativeSerializable (adoptChildRefs), and
  // materialized WorkletPin holds +1 on `serializables_`, so a slot is recycled
  // if and only if every JS and native owner has dropped it (P4).
  serializables_.retainRef(payload->handleSlot(), payload->handleGeneration());
  auto host = std::make_shared<SerializableRefHostObject>(
      payload->handleSlot(), payload->handleGeneration(), payload->kind(), payload->retainedBytes(),
      std::weak_ptr<void>(weak_from_this()), &serializables_);
  jsi::Object object = runtime.createObject(std::move(host));
  // P2: the native bytes this reference stands for are reported to Hermes, so the
  // payload is reclaimed under memory pressure instead of waiting for a gc().
  const size_t pressure = std::max<size_t>(payload->retainedBytes(), 512u);
  object.setExternalMemoryPressure(runtime, pressure);
  return jsi::Value(std::move(object));
}

std::shared_ptr<NativeSerializable> WorkletsEngine::mintWorklet(RuntimeContext& context,
                                                               const jsi::Object& props,
                                                               bool persistRemote) {
  jsi::Runtime& runtime = *context.runtime;
  // The hash and the code have to be plain native values: every receiving runtime
  // compiles the code itself. Both arrive as serializable references, because the
  // JS clone wraps every property of a worklet, so they are resolved here.
  const double hashNumber = numericOf(context, props.getProperty(runtime, "__workletHash"));
  const uint64_t hash = hashNumber > 0.0 ? static_cast<uint64_t>(hashNumber) : 0;
  std::string code;
  const jsi::Value initDataValue = props.getProperty(runtime, "__initData");
  if (initDataValue.isObject()) {
    // A live worklet function carries its init data directly; a serialized clone
    // carries a reference to it. Both are accepted here.
    const jsi::Value direct = initDataValue.getObject(runtime).getProperty(runtime, "code");
    if (direct.isString()) {
      code = direct.getString(runtime).utf8(runtime);
    }
  }
  if (code.empty()) {
    const std::shared_ptr<NativeSerializable> initPayload = resolveReference(context, initDataValue);
    if (initPayload != nullptr && initPayload->payload() != nullptr) {
      bool decoded = false;
      const jsi::Value init = codec_.decode(context, *initPayload->payload(), decoded);
      if (decoded && init.isObject()) {
        const jsi::Value codeValue = init.getObject(runtime).getProperty(runtime, "code");
        if (codeValue.isString()) {
          code = codeValue.getString(runtime).utf8(runtime);
        }
      }
    }
  }
  if (hash == 0 || (code.empty() && !bundleModeEnabled_)) {
    android::logWarn("a worklet arrived without a hash or without code; it cannot run");
    refusals_.fetch_add(1, std::memory_order_acq_rel);
    return nullptr;
  }
  // Only the closure crosses with the payload: everything else is rebuilt from the
  // code, which is what keeps a worklet's frame small.
  std::shared_ptr<const reanimated_core::Frame> closureFrame =
      WorkletsCodec::encodeUndefined();
  std::vector<std::pair<uint32_t, uint32_t>> childRefs;
  const jsi::Value closureValue = props.getProperty(runtime, "__closure");
  if (closureValue.isObject()) {
    std::shared_ptr<const reanimated_core::Frame> encoded =
        codec_.encode(context, closureValue, &childRefs);
    if (encoded == nullptr) {
      android::logWarn("could not encode the closure of worklet %llu",
                       static_cast<unsigned long long>(hash));
      refusals_.fetch_add(1, std::memory_order_acq_rel);
      return nullptr;
    }
    closureFrame = std::move(encoded);
  }
  std::shared_ptr<NativeSerializable> payload = mintEmpty(SerializableKind::Worklet);
  if (payload == nullptr) {
    return nullptr;
  }
  payload->setPayload(std::move(closureFrame));
  payload->setWorklet(hash, std::move(code));
  if (!childRefs.empty()) {
    payload->adoptChildRefs(weak_from_this(), &serializables_, std::move(childRefs));
  }
  reanimated_core::WorkletMetadata metadata;
  metadata.workletHash = hash;
  metadata.sourceBytes = static_cast<uint32_t>(
      std::min<size_t>(payload->code().size(), static_cast<size_t>(0xFFFFFFFFu)));
  metadata.kind = reanimated_core::WorkletCompileKind::Prepared;
  metadata.flags = persistRemote ? 1 : 0;
  (void)workletRegistry_.registerMetadata(metadata);
  return payload;
}

std::shared_ptr<NativeSerializable> WorkletsEngine::resolveReference(RuntimeContext& context,
                                                                    const jsi::Value& value) {
  if (!value.isObject()) {
    return nullptr;
  }
  jsi::Runtime& runtime = *context.runtime;
  const jsi::Object object = value.getObject(runtime);
  const jsi::Value wSlot = object.getProperty(runtime, "__reanimatedWorkletSlot");
  const jsi::Value wGen = object.getProperty(runtime, "__reanimatedWorkletGen");
  if (wSlot.isNumber() && wGen.isNumber()) {
    return lookupSerializable(static_cast<uint32_t>(wSlot.getNumber()),
                              static_cast<uint32_t>(wGen.getNumber()));
  }
  const SerializableRefHostObject* reference = nullptr;
  if (object.isHostObject(runtime)) {
    const std::shared_ptr<jsi::HostObject> host = object.getHostObject(runtime);
    reference = dynamic_cast<const SerializableRefHostObject*>(host.get());
  } else {
    const jsi::Value handle = object.getProperty(runtime, kNativeHandleProperty);
    if (handle.isObject() && handle.getObject(runtime).isHostObject(runtime)) {
      const std::shared_ptr<jsi::HostObject> host =
          handle.getObject(runtime).getHostObject(runtime);
      reference = dynamic_cast<const SerializableRefHostObject*>(host.get());
    }
  }
  if (reference == nullptr) {
    return nullptr;
  }
  return serializables_.find(reference->slot(), reference->generation());
}

double WorkletsEngine::numericOf(RuntimeContext& context, const jsi::Value& value) {
  if (value.isNumber()) {
    return value.getNumber();
  }
  const std::shared_ptr<NativeSerializable> payload = resolveReference(context, value);
  if (payload == nullptr || payload->payload() == nullptr) {
    return 0.0;
  }
  bool decoded = false;
  const jsi::Value resolved = codec_.decode(context, *payload->payload(), decoded);
  return decoded && resolved.isNumber() ? resolved.getNumber() : 0.0;
}

std::shared_ptr<NativeSerializable> WorkletsEngine::serializableForRemotePlaceholder(
    uint32_t ownerRuntimeId, uint32_t remoteId) {
  std::shared_ptr<NativeSerializable> existing = mintEmpty(SerializableKind::RemoteFunction);
  if (existing == nullptr) {
    return nullptr;
  }
  std::string remoteName;
  RemoteFunctionTable::Info info;
  if (remoteFunctions_.info(remoteId, info)) {
    remoteName = info.name;
  }
  existing->setRemote(ownerRuntimeId, remoteId, std::move(remoteName));
  return existing;
}

std::shared_ptr<NativeSerializable> WorkletsEngine::serializableForFunction(
    RuntimeContext& context, const jsi::Function& function, const std::string& name) {
  jsi::Runtime& runtime = *context.runtime;
  const jsi::Value wSlot = function.getProperty(runtime, "__reanimatedWorkletSlot");
  const jsi::Value wGen = function.getProperty(runtime, "__reanimatedWorkletGen");
  if (wSlot.isNumber() && wGen.isNumber()) {
    std::shared_ptr<NativeSerializable> existing = lookupSerializable(
        static_cast<uint32_t>(wSlot.getNumber()), static_cast<uint32_t>(wGen.getNumber()));
    if (existing != nullptr) {
      return existing;
    }
  }
  // A materialized Remote Function crossing a second runtime boundary keeps its
  // original NativeSerializable (and remoteId / ownerRuntimeId) alive.
  const jsi::Value isRemote = function.getProperty(runtime, "__remoteFunction");
  const jsi::Value remoteIdVal = function.getProperty(runtime, "__remoteFunctionId");
  const jsi::Value remoteRtVal = function.getProperty(runtime, "__remoteRuntimeId");
  if (isRemote.isBool() && isRemote.getBool() && remoteIdVal.isNumber() && remoteRtVal.isNumber()) {
    const jsi::Value rSlot = function.getProperty(runtime, "__reanimatedRemoteSlot");
    const jsi::Value rGen = function.getProperty(runtime, "__reanimatedRemoteGen");
    if (rSlot.isNumber() && rGen.isNumber()) {
      std::shared_ptr<NativeSerializable> original = serializables_.find(
          static_cast<uint32_t>(rSlot.getNumber()), static_cast<uint32_t>(rGen.getNumber()));
      if (original != nullptr) {
        return original;
      }
    }
    std::shared_ptr<NativeSerializable> existing = mintEmpty(SerializableKind::RemoteFunction);
    if (existing != nullptr) {
      const uint32_t remoteId = static_cast<uint32_t>(remoteIdVal.getNumber());
      const uint32_t ownerRuntimeId = static_cast<uint32_t>(remoteRtVal.getNumber());
      std::string remoteName = name;
      RemoteFunctionTable::Info info;
      if (remoteName.empty() && remoteFunctions_.info(remoteId, info)) {
        remoteName = info.name;
      }
      existing->setRemote(ownerRuntimeId, remoteId, std::move(remoteName));
      return existing;
    }
  }
  // A worklet that is already compiled keeps its identity: the hash is the only
  // reliable marker of a worklet at run time.
  const jsi::Value hashValue = function.getProperty(runtime, "__workletHash");
  const jsi::Value initValue = function.getProperty(runtime, "__initData");
  if (hashValue.isNumber() && (initValue.isObject() || bundleModeEnabled_)) {
    std::shared_ptr<NativeSerializable> worklet =
        mintWorklet(context, function, false);
    if (worklet != nullptr) {
      return worklet;
    }
  }
  std::string resolvedName = name;
  if (resolvedName.empty()) {
    const jsi::Value nameValue = function.getProperty(runtime, "name");
    if (nameValue.isString()) {
      resolvedName = nameValue.getString(runtime).utf8(runtime);
    }
  }
  return mintRemoteFunction(context, function, resolvedName);
}

std::shared_ptr<NativeSerializable> WorkletsEngine::mintRemoteFunction(
    RuntimeContext& context, const jsi::Function& function, const std::string& name) {
  jsi::Runtime& runtime = *context.runtime;
  uint32_t remoteId = 0;
  // Keep the remote callable alive until runtime teardown (cleared in tearDown).
  jsi::Value fnVal(runtime, function);
  if (!remoteFunctions_.add(context.runtimeId, fnVal.getObject(runtime), name, remoteId)) {
    refusals_.fetch_add(1, std::memory_order_acq_rel);
    return nullptr;
  }
  std::shared_ptr<NativeSerializable> payload = mintEmpty(SerializableKind::RemoteFunction);
  if (payload == nullptr) {
    return nullptr;
  }
  payload->setRemote(context.runtimeId, remoteId, name);
  const uint32_t ownerRuntimeId = context.runtimeId;
  std::weak_ptr<WorkletsEngine> weak = weak_from_this();
  payload->setOnDestroy([weak, ownerRuntimeId, remoteId]() {
    const std::shared_ptr<WorkletsEngine> eng = weak.lock();
    if (eng == nullptr) {
      return;
    }
    if (ownerRuntimeId == kRnRuntimeId) {
      (void)eng->scheduleRnJob(
          RnJob{RnJobKind::ReleaseRemote, nullptr, nullptr, remoteId, nullptr, nullptr, nullptr});
    } else {
      (void)eng->postToRuntime(ownerRuntimeId, [weak, remoteId](jsi::Runtime&) {
        if (const std::shared_ptr<WorkletsEngine> live = weak.lock()) {
          live->remoteFunctions_.remove(remoteId);
        }
      });
    }
  });
  (void)runtime;
  return payload;
}

std::shared_ptr<NativeSerializable> WorkletsEngine::serializableForBigInt(
    RuntimeContext& context, const jsi::Value& value) {
  jsi::Runtime& runtime = *context.runtime;
  const jsi::Function bigIntToString =
      runtime.global().getPropertyAsFunction(runtime, "String");
  const jsi::Value text = bigIntToString.call(runtime, value);
  if (!text.isString()) {
    return nullptr;
  }
  std::shared_ptr<NativeSerializable> payload = mintEmpty(SerializableKind::BigInt);
  if (payload == nullptr) {
    return nullptr;
  }
  payload->setPayload(WorkletsCodec::encodeString(text.getString(runtime).utf8(runtime)));
  return payload;
}

std::shared_ptr<NativeSerializable> WorkletsEngine::mintOpaque(RuntimeContext& context,
                                                              const jsi::Object& object) {
  std::shared_ptr<NativeSerializable> payload = mintEmpty(SerializableKind::OpaqueObject);
  if (payload == nullptr) {
    return nullptr;
  }
  payload->setOpaque(context.runtimeId, jsi::WeakObject(*context.runtime, object));
  return payload;
}

std::shared_ptr<NativeSerializable> WorkletsEngine::mintHostObject(
    RuntimeContext& context, std::shared_ptr<jsi::HostObject> hostObject) {
  (void)context;
  if (hostObject == nullptr) {
    return nullptr;
  }
  std::shared_ptr<NativeSerializable> payload = mintEmpty(SerializableKind::HostObject);
  if (payload == nullptr) {
    return nullptr;
  }
  payload->setHostObject(std::move(hostObject));
  return payload;
}

std::shared_ptr<NativeSerializable> WorkletsEngine::mintHostFunction(
    RuntimeContext& context, jsi::HostFunctionType hostFunction, std::string name) {
  (void)context;
  std::shared_ptr<NativeSerializable> payload = mintEmpty(SerializableKind::HostFunction);
  if (payload == nullptr) {
    return nullptr;
  }
  payload->setHostFunction(std::move(hostFunction), std::move(name));
  return payload;
}

std::shared_ptr<NativeSerializable> WorkletsEngine::mintArrayBufferView(
    RuntimeContext& context,
    std::string typeName,
    std::vector<uint8_t> bufferBytes,
    size_t byteOffset,
    size_t length) {
  (void)context;
  std::shared_ptr<NativeSerializable> payload = mintEmpty(SerializableKind::ArrayBufferView);
  if (payload == nullptr) {
    return nullptr;
  }
  payload->setArrayBufferView(std::move(typeName), std::move(bufferBytes), byteOffset, length);
  return payload;
}

std::shared_ptr<NativeSerializable> WorkletsEngine::mintTurboModuleLike(
    RuntimeContext& context, const jsi::Value& props, const jsi::Value& proto) {
  jsi::Runtime& runtime = *context.runtime;
  std::vector<std::pair<uint32_t, uint32_t>> childRefs;
  std::shared_ptr<const reanimated_core::Frame> frame = codec_.encode(context, props, &childRefs);
  if (frame == nullptr) {
    return nullptr;
  }
  std::shared_ptr<NativeSerializable> payload = mintEmpty(SerializableKind::TurboModuleLike);
  if (payload == nullptr) {
    return nullptr;
  }
  payload->setPayload(std::move(frame));
  if (proto.isObject() && proto.getObject(runtime).isHostObject(runtime)) {
    payload->setHostObject(proto.getObject(runtime).getHostObject(runtime));
  }
  if (!childRefs.empty()) {
    payload->adoptChildRefs(weak_from_this(), &serializables_, std::move(childRefs));
  }
  return payload;
}

bool WorkletsEngine::scheduleOnRNDirect(RuntimeContext& caller,
                                        const jsi::Value& callee,
                                        const jsi::Value* args,
                                        size_t count) {
  jsi::Runtime& runtime = *caller.runtime;
  if (!callee.isObject()) {
    android::logWarn("scheduleOnRNDirect: callee is not an object");
    return false;
  }
  const jsi::Object obj = callee.getObject(runtime);
  const jsi::Value idVal = obj.getProperty(runtime, "__remoteFunctionId");
  const jsi::Value rtVal = obj.getProperty(runtime, "__remoteRuntimeId");
  if (!idVal.isNumber() || !rtVal.isNumber()) {
    android::logWarn("scheduleOnRNDirect: missing __remoteFunctionId or __remoteRuntimeId");
    return false;
  }
  const uint32_t remoteId = static_cast<uint32_t>(idVal.getNumber());
  const uint32_t ownerRuntimeId = static_cast<uint32_t>(rtVal.getNumber());
  std::shared_ptr<NativeSerializable> keepAlive;
  const jsi::Value rSlot = obj.getProperty(runtime, "__reanimatedRemoteSlot");
  const jsi::Value rGen = obj.getProperty(runtime, "__reanimatedRemoteGen");
  if (rSlot.isNumber() && rGen.isNumber()) {
    keepAlive = serializables_.find(static_cast<uint32_t>(rSlot.getNumber()),
                                    static_cast<uint32_t>(rGen.getNumber()));
  }
  dispatchRemoteCall(ownerRuntimeId, remoteId, encodeArgs(caller, args, count),
                     std::move(keepAlive));
  return true;
}

std::shared_ptr<NativeSerializable> WorkletsEngine::mintCustom(RuntimeContext& context,
                                                             const jsi::Value& data,
                                                             uint32_t typeId) {
  std::vector<std::pair<uint32_t, uint32_t>> childRefs;
  std::shared_ptr<const reanimated_core::Frame> frame = codec_.encode(context, data, &childRefs);
  if (frame == nullptr) {
    return nullptr;
  }
  std::shared_ptr<NativeSerializable> payload = mintEmpty(SerializableKind::Custom);
  if (payload == nullptr) {
    return nullptr;
  }
  payload->setPayload(std::move(frame));
  payload->setCustomTypeId(typeId);
  if (!childRefs.empty()) {
    payload->adoptChildRefs(weak_from_this(), &serializables_, std::move(childRefs));
  }
  return payload;
}

// --- materialization --------------------------------------------------------

jsi::Value WorkletsEngine::materializeSerializable(
    RuntimeContext& context, const std::shared_ptr<NativeSerializable>& serializable) {
  reanimated_core::assertNoCoreLockHeldForJsi();
  RW_ASSERT(context.runtime != nullptr);
  if (serializable == nullptr) {
    return jsi::Value::undefined();
  }
  switch (serializable->kind()) {
    case SerializableKind::Value: {
      if (serializable->payload() == nullptr) {
        return jsi::Value::undefined();
      }
      const bool cacheable = serializable->shouldPersistRemote();
      const uint64_t cacheKey =
          cacheable
              ? ((static_cast<uint64_t>(serializable->handleSlot()) << 32) |
                 static_cast<uint64_t>(serializable->handleGeneration()))
              : 0;
      if (cacheKey != 0) {
        auto it = context.unpackedCache.find(cacheKey);
        if (it != context.unpackedCache.end() && it->second != nullptr) {
          jsi::Value cached = it->second->lock(*context.runtime);
          if (!cached.isUndefined()) {
            return cached;
          }
          context.unpackedCache.erase(it);
        }
      }
      bool decoded = false;
      jsi::Value value = codec_.decode(context, *serializable->payload(), decoded);
      if (!decoded) {
        failedJobs_.fetch_add(1, std::memory_order_acq_rel);
        return jsi::Value::undefined();
      }
      if (cacheKey != 0 && value.isObject()) {
        if (context.unpackedCache.size() > 4096) {
          context.unpackedCache.clear();
        }
        context.unpackedCache[cacheKey] =
            std::make_shared<jsi::WeakObject>(*context.runtime, value.getObject(*context.runtime));
      }
      return value;
    }
    case SerializableKind::Worklet:
      return materializeWorkletFunction(context, serializable);
    case SerializableKind::RemoteFunction:
      return materializeRemoteFunction(context, serializable);
    case SerializableKind::Shareable:
      return materializeShareable(context, serializable);
    case SerializableKind::Synchronizable:
      return materializeSynchronizable(context, serializable);
    case SerializableKind::Custom:
      return materializeCustom(context, serializable);
    case SerializableKind::BigInt:
      return materializeBigInt(context, serializable);
    case SerializableKind::OpaqueObject:
      return materializeOpaque(context, serializable);
    case SerializableKind::HostObject:
      return materializeHostObject(context, serializable);
    case SerializableKind::HostFunction:
      return materializeHostFunction(context, serializable);
    case SerializableKind::ArrayBufferView:
      return materializeArrayBufferView(context, serializable);
    case SerializableKind::TurboModuleLike:
      return materializeTurboModuleLike(context, serializable);
  }
  RW_UNREACHABLE();
}

jsi::Value WorkletsEngine::materializeWorkletFunction(
    RuntimeContext& context, const std::shared_ptr<NativeSerializable>& serializable) {
  jsi::Runtime& runtime = *context.runtime;
  // Fast path: a non-Bundle-Mode worklet whose code never reads `this.__closure`
  // or `_recur` can return its cached compiled JS function directly.
  const bool usesRecur = serializable->usesRecur();
  const bool usesClosure = serializable->usesClosure();
  if (!serializable->code().empty() && !usesRecur && !usesClosure &&
      serializable->workletHash() != 0) {
    return jsi::Value(runtime, compiledWorklet(context, *serializable));
  }
  std::weak_ptr<WorkletsEngine> weak = weak_from_this();
  const uint32_t slot = serializable->handleSlot();
  const uint32_t generation = serializable->handleGeneration();
  const uint32_t runtimeId = context.runtimeId;
  // Pin the worklet payload (and transitively its closure HandleRefs) for as
  // long as this materialized JS callable is alive on the target runtime (P4).
  // Holds no jsi::Value, so Hermes GC can collect bound functions cycle-free.
  struct WorkletPin final : public jsi::HostObject {
    std::weak_ptr<WorkletsEngine> owner;
    uint32_t pinSlot;
    uint32_t pinGen;
    WorkletPin(std::weak_ptr<WorkletsEngine> o, uint32_t s, uint32_t g)
        : owner(std::move(o)), pinSlot(s), pinGen(g) {}
    WorkletPin(const WorkletPin&) = delete;
    WorkletPin& operator=(const WorkletPin&) = delete;
    ~WorkletPin() override {
      if (const std::shared_ptr<WorkletsEngine> eng = owner.lock()) {
        eng->serializables_.releaseRef(pinSlot, pinGen);
      }
    }
  };
  const uint64_t handleKey =
      (static_cast<uint64_t>(slot) << 32) | static_cast<uint64_t>(generation);
  bool alreadyMaterializing = false;
  for (uint64_t active : context.materializingWorklets) {
    if (active == handleKey) {
      alreadyMaterializing = true;
      break;
    }
  }
  if (!alreadyMaterializing && context.runtimeId != kRnRuntimeId &&
      serializable->workletHash() != 0 && context.materializingWorklets.size() < 32) {
    struct MaterializingGuard {
      std::vector<uint64_t>& stack;
      explicit MaterializingGuard(std::vector<uint64_t>& s, uint64_t key) : stack(s) {
        stack.push_back(key);
      }
      ~MaterializingGuard() { stack.pop_back(); }
    };
    MaterializingGuard guard(context.materializingWorklets, handleKey);
    jsi::Function function = compiledWorklet(context, *serializable);
    if (serializable->code().empty() && bundleModeEnabled_) {
      if (function.hasProperty(runtime, "__workletHash")) {
        return jsi::Value(runtime, function);
      }
      jsi::Value closure = jsi::Value::undefined();
      if (serializable->payload() != nullptr) {
        bool decoded = false;
        closure = codec_.decode(context, *serializable->payload(), decoded);
        if (!decoded) {
          closure = jsi::Value::undefined();
        }
      }
      if (!closure.isObject()) {
        closure = jsi::Value(jsi::Array(runtime, 0));
      }
      jsi::Value built = function.call(runtime, std::move(closure));
      if (built.isObject() && built.getObject(runtime).isFunction(runtime)) {
        jsi::Object builtObj = built.getObject(runtime);
        serializables_.retainRef(slot, generation);
        auto pin = std::make_shared<WorkletPin>(weak, slot, generation);
        builtObj.setProperty(runtime, "__reanimatedWorkletSlot",
                             jsi::Value(static_cast<double>(slot)));
        builtObj.setProperty(runtime, "__reanimatedWorkletGen",
                             jsi::Value(static_cast<double>(generation)));
        builtObj.setProperty(runtime, "__reanimatedWorkletPin",
                             jsi::Object::createFromHostObject(runtime, std::move(pin)));
        return jsi::Value(std::move(builtObj));
      }
    } else if (!serializable->code().empty()) {
      jsi::Object thisObject(runtime);
      jsi::Value closure = jsi::Value::undefined();
      if (usesClosure && serializable->payload() != nullptr) {
        bool decoded = false;
        closure = codec_.decode(context, *serializable->payload(), decoded);
        if (!decoded) {
          closure = jsi::Value::undefined();
          failedJobs_.fetch_add(1, std::memory_order_acq_rel);
        }
      }
      if (!closure.isObject()) {
        closure = jsi::Value(jsi::Array(runtime, 0));
      }
      thisObject.setProperty(runtime, "__closure", std::move(closure));
      jsi::Function bindFn = function.getPropertyAsFunction(runtime, "bind");
      jsi::Value boundVal =
          bindFn.callWithThis(runtime, function, jsi::Value(runtime, thisObject));
      jsi::Object boundObj = boundVal.asObject(runtime);
      if (usesRecur) {
        thisObject.setProperty(runtime, "_recur", jsi::Value(runtime, boundObj));
      }
      serializables_.retainRef(slot, generation);
      auto pin = std::make_shared<WorkletPin>(weak, slot, generation);
      boundObj.setProperty(runtime, "__reanimatedWorkletSlot",
                           jsi::Value(static_cast<double>(slot)));
      boundObj.setProperty(runtime, "__reanimatedWorkletGen",
                           jsi::Value(static_cast<double>(generation)));
      boundObj.setProperty(runtime, "__reanimatedWorkletPin",
                           jsi::Object::createFromHostObject(runtime, std::move(pin)));
      return jsi::Value(std::move(boundObj));
    }
  }
  serializables_.retainRef(slot, generation);
  auto pin = std::make_shared<WorkletPin>(weak, slot, generation);
  jsi::Function fn = jsi::Function::createFromHostFunction(
      runtime, jsi::PropNameID::forAscii(runtime, "worklet"), 0,
      [weak, slot, generation, runtimeId, pin](jsi::Runtime& rt, const jsi::Value&,
                                               const jsi::Value* args, size_t count) {
        (void)pin;
        const std::shared_ptr<WorkletsEngine> engine = weak.lock();
        if (engine == nullptr) {
          throw jsi::JSError(rt, "the Worklets engine is gone");
        }
        RuntimeContext* context = engine->contextOf(runtimeId);
        if (context == nullptr || context->runtime != &rt) {
          throw jsi::JSError(rt, "the Worklet Runtime this worklet belongs to is gone");
        }
        const std::shared_ptr<NativeSerializable> payload =
            engine->lookupSerializable(slot, generation);
        if (payload == nullptr) {
          throw jsi::JSError(rt, "this worklet was released");
        }
        return engine->invokeWorklet(*context, *payload, args, count);
      });
  fn.setProperty(runtime, "__reanimatedWorkletSlot", jsi::Value(static_cast<double>(slot)));
  fn.setProperty(runtime, "__reanimatedWorkletGen", jsi::Value(static_cast<double>(generation)));
  return jsi::Value(std::move(fn));
}

jsi::Function WorkletsEngine::compiledWorklet(RuntimeContext& context,
                                              const NativeSerializable& worklet) {
  jsi::Runtime& runtime = *context.runtime;
  const uint64_t hash = worklet.workletHash();
  RW_ASSERT(hash != 0);
  const auto found = context.workletFunctions.find(hash);
  if (found != context.workletFunctions.end()) {
    return found->second.getFunction(runtime);
  }
  // Bundle Mode: resolve the pre-bundled `.worklets/<hash>.js` module via Metro's `__r(hash)`.
  if (worklet.code().empty() && bundleModeEnabled_) {
    const jsi::Value req = runtime.global().getProperty(runtime, "__r");
    if (!req.isObject() || !req.getObject(runtime).isFunction(runtime)) {
      throw jsi::JSError(runtime, "Bundle Mode: Metro __r is not available on this runtime");
    }
    jsi::Value mod = req.getObject(runtime).getFunction(runtime).call(
        runtime, jsi::Value(static_cast<double>(hash)));
    jsi::Value exported = std::move(mod);
    if (exported.isObject() && exported.getObject(runtime).hasProperty(runtime, "default")) {
      exported = exported.getObject(runtime).getProperty(runtime, "default");
    }
    if (!exported.isObject() || !exported.getObject(runtime).isFunction(runtime)) {
      throw jsi::JSError(runtime, "Bundle Mode: worklet module " + std::to_string(hash) +
                                      " did not export a function");
    }
    if (context.workletFunctions.size() >= kMaxCachedWorkletsPerRuntime) {
      context.workletFunctions.clear();
    }
    jsi::Object fnObj = exported.getObject(runtime);
    auto [inserted, ok] = context.workletFunctions.emplace(hash, std::move(fnObj));
    (void)ok;
    context.workletCompiles += 1;
    return inserted->second.getFunction(runtime);
  }
  // Eager prepare, then evaluate the prepared module: never a per-worklet
  // evaluateJavaScript (P7, gate desktop/eager-prepared-fallback).
  const std::string sourceUrl = "worklet-" + std::to_string(hash) + ".js";
  std::shared_ptr<const jsi::PreparedJavaScript> prepared = runtime.prepareJavaScript(
      std::make_shared<jsi::StringBuffer>(worklet.code()), sourceUrl);
  if (prepared == nullptr) {
    throw jsi::JSError(runtime, "could not prepare the code of worklet " + std::to_string(hash));
  }
  jsi::Value evaluated = runtime.evaluatePreparedJavaScript(prepared);
  if (!evaluated.isObject() || !evaluated.getObject(runtime).isFunction(runtime)) {
    throw jsi::JSError(runtime, "the code of worklet " + std::to_string(hash) + " is not a function");
  }
  if (context.workletFunctions.size() >= kMaxCachedWorkletsPerRuntime) {
    // Bounded cache: dropping it is always correct, a worklet is recompiled on
    // demand, and the bound keeps a runaway app from growing without limit (P2).
    context.workletFunctions.clear();
  }
  jsi::Object functionObject = evaluated.getObject(runtime);
  auto [inserted, ok] = context.workletFunctions.emplace(hash, std::move(functionObject));
  (void)ok;
  context.workletCompiles += 1;
  return inserted->second.getFunction(runtime);
}

jsi::Value WorkletsEngine::invokeWorklet(RuntimeContext& context,
                                         const NativeSerializable& worklet,
                                         const jsi::Value* args,
                                         size_t count) {
  jsi::Runtime& runtime = *context.runtime;
  context.workletInvocations += 1;
  jsi::Function function = compiledWorklet(context, worklet);
  // Bundle Mode: closure-free exports carry `__workletHash` directly; closure-
  // capturing exports are factory functions `factory(closureArray) => workletFn`.
  if (worklet.code().empty() && bundleModeEnabled_) {
    if (function.hasProperty(runtime, "__workletHash")) {
      return count == 0 ? function.call(runtime) : function.call(runtime, args, count);
    }
    jsi::Value closure = jsi::Value::undefined();
    if (worklet.payload() != nullptr) {
      bool decoded = false;
      closure = codec_.decode(context, *worklet.payload(), decoded);
      if (!decoded) {
        android::logWarn("Bundle Mode invokeWorklet: closure decode failed for hash %llu",
                         static_cast<unsigned long long>(worklet.workletHash()));
        closure = jsi::Value::undefined();
      }
    }
    if (!closure.isObject()) {
      closure = jsi::Value(jsi::Array(runtime, 0));
    }
    jsi::Value built = function.call(runtime, std::move(closure));
    if (!built.isObject() || !built.getObject(runtime).isFunction(runtime)) {
      throw jsi::JSError(runtime, "Bundle Mode: worklet factory did not return a function");
    }
    jsi::Function workletFn = built.getObject(runtime).getFunction(runtime);
    return count == 0 ? workletFn.call(runtime) : workletFn.call(runtime, args, count);
  }
  const bool usesRecur = worklet.usesRecur();
  const bool usesClosure = worklet.usesClosure();
  if (!usesRecur && !usesClosure) {
    return count == 0 ? function.call(runtime) : function.call(runtime, args, count);
  }
  // The generated code reads its captured variables from `this.__closure`.
  jsi::Object thisObject(runtime);
  jsi::Value closure = jsi::Value::undefined();
  if (usesClosure && worklet.payload() != nullptr) {
    bool decoded = false;
    closure = codec_.decode(context, *worklet.payload(), decoded);
    if (!decoded) {
      closure = jsi::Value::undefined();
      failedJobs_.fetch_add(1, std::memory_order_acq_rel);
    }
  }
  if (!closure.isObject()) {
    jsi::Array empty(runtime, 0);
    closure = jsi::Value(std::move(empty));
  }
  thisObject.setProperty(runtime, "__closure", std::move(closure));
  // Avoid allocating a bound `_recur` function on every invocation when the
  // worklet body never references `_recur` (cuts per-invocation UI heap churn).
  if (usesRecur) {
    jsi::Function bindFn = function.getPropertyAsFunction(runtime, "bind");
    jsi::Value boundRecur = bindFn.callWithThis(runtime, function, jsi::Value(runtime, thisObject));
    thisObject.setProperty(runtime, "_recur", std::move(boundRecur));
  }
  return function.callWithThis(runtime, thisObject, args, count);
}

jsi::Value WorkletsEngine::materializeRemoteFunction(
    RuntimeContext& context, const std::shared_ptr<NativeSerializable>& serializable) {
  jsi::Runtime& runtime = *context.runtime;
  std::weak_ptr<WorkletsEngine> weak = weak_from_this();
  const uint32_t remoteId = serializable->remoteId();
  const uint32_t ownerRuntimeId = serializable->remoteRuntimeId();
  const uint32_t callerRuntimeId = context.runtimeId;
  // In non-Bundle Mode, a non-worklet function created on a Worklet Runtime
  // and returned to RN is represented as a plain object placeholder.
  if (!bundleModeEnabled_ && callerRuntimeId == kRnRuntimeId && ownerRuntimeId != kRnRuntimeId) {
    jsi::Object placeholder(runtime);
    placeholder.setProperty(runtime, "__remoteFunction", jsi::Value(true));
    placeholder.setProperty(runtime, "__remoteFunctionId", jsi::Value(static_cast<double>(remoteId)));
    placeholder.setProperty(runtime, "__remoteRuntimeId",
                            jsi::Value(static_cast<double>(ownerRuntimeId)));
    return jsi::Value(std::move(placeholder));
  }
  std::string name;
  RemoteFunctionTable::Info info;
  if (remoteFunctions_.info(remoteId, info)) {
    name = info.name;
  }
  const uint32_t slot = serializable->handleSlot();
  const uint32_t generation = serializable->handleGeneration();
  struct RemotePin {
    std::weak_ptr<WorkletsEngine> engine;
    uint32_t slot{0};
    uint32_t generation{0};
    RemotePin(std::weak_ptr<WorkletsEngine> e, uint32_t s, uint32_t g) noexcept
        : engine(std::move(e)), slot(s), generation(g) {}
    RemotePin(const RemotePin&) = delete;
    RemotePin& operator=(const RemotePin&) = delete;
    RemotePin(RemotePin&&) = delete;
    RemotePin& operator=(RemotePin&&) = delete;
    ~RemotePin() {
      if (generation != 0) {
        if (const std::shared_ptr<WorkletsEngine> eng = engine.lock()) {
          eng->serializables_.releaseRef(slot, generation);
        }
      }
    }
  };
  if (generation != 0) {
    serializables_.retainRef(slot, generation);
  }
  auto pin = std::make_shared<RemotePin>(weak, slot, generation);
  jsi::Function function = jsi::Function::createFromHostFunction(
      runtime, jsi::PropNameID::forUtf8(runtime, name.empty() ? std::string("remoteFunction") : name), 0,
      [weak, remoteId, ownerRuntimeId, callerRuntimeId, name, pin](
          jsi::Runtime& rt, const jsi::Value&, const jsi::Value* args, size_t count) {
        (void)pin;
        const std::shared_ptr<WorkletsEngine> engine = weak.lock();
        if (engine == nullptr) {
          throw jsi::JSError(rt, "the Worklets engine is gone");
        }
        if (callerRuntimeId != ownerRuntimeId) {
          std::string rtLabel = "UI";
          if (callerRuntimeId != kUiRuntimeId) {
            std::lock_guard<std::mutex> guard(engine->workersMu_);
            for (const std::shared_ptr<WorkerEntry>& entry : engine->workers_) {
              if (entry->runtimeId == callerRuntimeId) {
                rtLabel = entry->name;
                break;
              }
            }
          }
          const std::string label = name.empty() ? std::string("anonymous") : name;
          throw jsi::JSError(
              rt,
              "Tried to synchronously call a Remote Function. (`" + label +
                  "`, anonymous) on the " + rtLabel + " Runtime.");
        }
        RuntimeContext* context = engine->contextOf(callerRuntimeId);
        if (context == nullptr || context->runtime != &rt) {
          throw jsi::JSError(rt, "the calling Worklet Runtime is gone");
        }
        const std::shared_ptr<jsi::Object> fnObj = engine->remoteFunctions_.object(remoteId);
        if (fnObj == nullptr || !fnObj->isFunction(rt)) {
          throw jsi::JSError(rt, "the remote function is no longer callable");
        }
        return count == 0
                   ? fnObj->getFunction(rt).call(rt)
                   : fnObj->getFunction(rt).call(rt, args, count);
      });
  // Tag the callable so a second hop (scheduleOnRN of a materialized remote) and a
  // re-serialization can recognize it without another registry lookup.
  function.setProperty(runtime, "__remoteFunction", jsi::Value(true));
  function.setProperty(runtime, "__remoteFunctionId", jsi::Value(static_cast<double>(remoteId)));
  function.setProperty(runtime, "__remoteRuntimeId", jsi::Value(static_cast<double>(ownerRuntimeId)));
  if (generation != 0) {
    function.setProperty(runtime, "__reanimatedRemoteSlot", jsi::Value(static_cast<double>(slot)));
    function.setProperty(runtime, "__reanimatedRemoteGen",
                         jsi::Value(static_cast<double>(generation)));
  }
  return jsi::Value(std::move(function));
}

jsi::Value WorkletsEngine::materializeOpaque(
    RuntimeContext& context, const std::shared_ptr<NativeSerializable>& serializable) {
  jsi::Runtime& runtime = *context.runtime;
  if (serializable->opaqueRuntimeId() != context.runtimeId) {
    // An opaque host object belongs to one runtime; anywhere else it is absent
    // rather than a shell that would fail later (documented in the JS layer).
    return jsi::Value::undefined();
  }
  const std::optional<jsi::WeakObject>& weak = serializable->opaqueObject();
  if (!weak.has_value()) {
    return jsi::Value::undefined();
  }
  try {
    jsi::Value locked = weak->lock(runtime);
    if (!locked.isObject()) {
      return jsi::Value::undefined();
    }
    return locked;
  } catch (const jsi::JSError&) {
    return jsi::Value::undefined();
  }
}

jsi::Value WorkletsEngine::materializeHostObject(
    RuntimeContext& context, const std::shared_ptr<NativeSerializable>& serializable) {
  jsi::Runtime& runtime = *context.runtime;
  if (serializable->hostObject() == nullptr) {
    return jsi::Value::undefined();
  }
  return jsi::Value(jsi::Object::createFromHostObject(runtime, serializable->hostObject()));
}

jsi::Value WorkletsEngine::materializeHostFunction(
    RuntimeContext& context, const std::shared_ptr<NativeSerializable>& serializable) {
  jsi::Runtime& runtime = *context.runtime;
  if (!serializable->hostFunction()) {
    return jsi::Value::undefined();
  }
  const std::string fnName = serializable->hostFunctionName().empty()
                                 ? std::string("hostFunction")
                                 : serializable->hostFunctionName();
  return jsi::Value(jsi::Function::createFromHostFunction(
      runtime, jsi::PropNameID::forUtf8(runtime, fnName), 0, serializable->hostFunction()));
}

jsi::Value WorkletsEngine::materializeArrayBufferView(
    RuntimeContext& context, const std::shared_ptr<NativeSerializable>& serializable) {
  jsi::Runtime& runtime = *context.runtime;
  const std::vector<uint8_t>& bytes = serializable->abvBytes();
  const jsi::Value abCtor = runtime.global().getProperty(runtime, "ArrayBuffer");
  if (!abCtor.isObject() || !abCtor.getObject(runtime).isFunction(runtime)) {
    return jsi::Value::undefined();
  }
  jsi::Value bufVal = abCtor.getObject(runtime).getFunction(runtime).callAsConstructor(
      runtime, jsi::Value(static_cast<double>(bytes.size())));
  if (!bufVal.isObject()) {
    return jsi::Value::undefined();
  }
  jsi::ArrayBuffer buffer = bufVal.getObject(runtime).getArrayBuffer(runtime);
  if (!bytes.empty()) {
    std::memcpy(buffer.data(runtime), bytes.data(), bytes.size());
  }
  const jsi::Value viewCtor =
      runtime.global().getProperty(runtime, serializable->abvTypeName().c_str());
  if (!viewCtor.isObject() || !viewCtor.getObject(runtime).isFunction(runtime)) {
    return jsi::Value::undefined();
  }
  const jsi::Value ctorArgs[3] = {
      jsi::Value(runtime, buffer),
      jsi::Value(static_cast<double>(serializable->abvByteOffset())),
      jsi::Value(static_cast<double>(serializable->abvLength())),
  };
  return viewCtor.getObject(runtime).getFunction(runtime).callAsConstructor(
      runtime, static_cast<const jsi::Value*>(ctorArgs), static_cast<size_t>(3));
}

jsi::Value WorkletsEngine::materializeTurboModuleLike(
    RuntimeContext& context, const std::shared_ptr<NativeSerializable>& serializable) {
  jsi::Runtime& runtime = *context.runtime;
  jsi::Value protoVal = serializable->hostObject() != nullptr
                            ? jsi::Value(jsi::Object::createFromHostObject(
                                  runtime, serializable->hostObject()))
                            : jsi::Value::null();
  const jsi::Object objCtor = runtime.global().getPropertyAsObject(runtime, "Object");
  const jsi::Function createFn = objCtor.getPropertyAsFunction(runtime, "create");
  jsi::Value targetVal = createFn.call(runtime, protoVal);
  if (!targetVal.isObject()) {
    return jsi::Value::undefined();
  }
  if (serializable->payload() != nullptr) {
    bool decoded = false;
    jsi::Value propsVal = codec_.decode(context, *serializable->payload(), decoded);
    if (decoded && propsVal.isObject()) {
      const jsi::Function assignFn = objCtor.getPropertyAsFunction(runtime, "assign");
      (void)assignFn.call(runtime, targetVal, propsVal);
    }
  }
  return targetVal;
}

jsi::Value WorkletsEngine::materializeBigInt(
    RuntimeContext& context, const std::shared_ptr<NativeSerializable>& serializable) {
  jsi::Runtime& runtime = *context.runtime;
  std::string digits;
  if (serializable->payload() == nullptr ||
      !WorkletsCodec::readString(*serializable->payload(), digits)) {
    return jsi::Value::undefined();
  }
  const jsi::Function constructor = runtime.global().getPropertyAsFunction(runtime, "BigInt");
  return constructor.call(runtime, jsi::String::createFromUtf8(runtime, digits));
}

void WorkletsEngine::registerCustomSerializable(
    uint32_t typeId,
    std::shared_ptr<NativeSerializable> determineWorklet,
    std::shared_ptr<NativeSerializable> packWorklet,
    std::shared_ptr<NativeSerializable> unpackWorklet) {
  if (unpackWorklet == nullptr) {
    return;
  }
  std::lock_guard<std::mutex> guard(customUnpackersMu_);
  customUnpackers_[typeId] = CustomSerializableEntry{
      std::move(determineWorklet), std::move(packWorklet), std::move(unpackWorklet)};
}

std::shared_ptr<NativeSerializable> WorkletsEngine::tryEncodeCustomSerializable(
    RuntimeContext& context, const jsi::Object& object) {
  static thread_local bool inCustomDetermine = false;
  if (inCustomDetermine) {
    return nullptr;
  }
  jsi::Runtime& runtime = *context.runtime;
  // Snapshot registered entries without holding `customUnpackersMu_` across JSI (P5).
  std::vector<std::pair<uint32_t, CustomSerializableEntry>> entries;
  {
    std::lock_guard<std::mutex> guard(customUnpackersMu_);
    entries.reserve(customUnpackers_.size());
    for (const auto& kv : customUnpackers_) {
      entries.push_back(kv);
    }
  }
  if (entries.empty()) {
    return nullptr;
  }
  // Skip plain objects (`Object.prototype` / `null`) unless they match; only
  // non-plain objects (class instances, HostObjects, SharedValues) can be custom.
  const jsi::Function getProto = runtime.global()
                                     .getPropertyAsObject(runtime, "Object")
                                     .getPropertyAsFunction(runtime, "getPrototypeOf");
  const jsi::Value proto = getProto.call(runtime, jsi::Value(runtime, object));
  const jsi::Value objProto = runtime.global()
                                  .getPropertyAsObject(runtime, "Object")
                                  .getProperty(runtime, "prototype");
  if (proto.isNull() || proto.isUndefined() || jsi::Value::strictEquals(runtime, proto, objProto)) {
    return nullptr;
  }
  inCustomDetermine = true;
  struct Guard {
    ~Guard() { inCustomDetermine = false; }
  } resetGuard;
  const jsi::Value arg(runtime, object);
  for (const auto& [typeId, entry] : entries) {
    if (entry.determine == nullptr || entry.pack == nullptr ||
        entry.determine->kind() != SerializableKind::Worklet ||
        entry.pack->kind() != SerializableKind::Worklet) {
      continue;
    }
    try {
      const jsi::Value matched = invokeWorklet(context, *entry.determine, &arg, 1);
      if (matched.isBool() && matched.getBool()) {
        const jsi::Value packed = invokeWorklet(context, *entry.pack, &arg, 1);
        return mintCustom(context, packed, typeId);
      }
    } catch (const jsi::JSError&) {
      // A throwing determine predicate does not match this value.
    }
  }
  return nullptr;
}

std::shared_ptr<NativeSerializable> WorkletsEngine::serializableForArrayBufferView(
    RuntimeContext& context, const jsi::Object& object) {
  jsi::Runtime& runtime = *context.runtime;
  const jsi::Value ctorVal = object.getProperty(runtime, "constructor");
  std::string typeName;
  if (ctorVal.isObject()) {
    const jsi::Value nameVal = ctorVal.getObject(runtime).getProperty(runtime, "name");
    if (nameVal.isString()) {
      typeName = nameVal.getString(runtime).utf8(runtime);
    }
  }
  const jsi::Value bufVal = object.getProperty(runtime, "buffer");
  const jsi::Value offVal = object.getProperty(runtime, "byteOffset");
  if (typeName.empty() || !bufVal.isObject() || !bufVal.getObject(runtime).isArrayBuffer(runtime) ||
      !offVal.isNumber()) {
    return nullptr;
  }
  jsi::ArrayBuffer ab = bufVal.getObject(runtime).getArrayBuffer(runtime);
  const size_t totalBytes = ab.size(runtime);
  std::vector<uint8_t> copy(totalBytes);
  if (totalBytes > 0) {
    std::memcpy(copy.data(), ab.data(runtime), totalBytes);
  }
  const size_t byteOffset = static_cast<size_t>(std::max(0.0, offVal.getNumber()));
  const jsi::Value elemLenVal = object.getProperty(runtime, "length");
  const jsi::Value byteLenVal = object.getProperty(runtime, "byteLength");
  const size_t length = elemLenVal.isNumber()
                            ? static_cast<size_t>(std::max(0.0, elemLenVal.getNumber()))
                            : (byteLenVal.isNumber()
                                   ? static_cast<size_t>(std::max(0.0, byteLenVal.getNumber()))
                                   : 0u);
  return mintArrayBufferView(context, std::move(typeName), std::move(copy), byteOffset, length);
}

std::shared_ptr<NativeSerializable> WorkletsEngine::serializableForHostObject(
    RuntimeContext& context, std::shared_ptr<jsi::HostObject> hostObject) {
  return mintHostObject(context, std::move(hostObject));
}

jsi::Value WorkletsEngine::materializeCustom(
    RuntimeContext& context, const std::shared_ptr<NativeSerializable>& serializable) {
  jsi::Runtime& runtime = *context.runtime;
  bool decoded = false;
  jsi::Value data = serializable->payload() == nullptr
                        ? jsi::Value::undefined()
                        : codec_.decode(context, *serializable->payload(), decoded);
  if (serializable->payload() != nullptr && !decoded) {
    return jsi::Value::undefined();
  }
  std::shared_ptr<NativeSerializable> nativeUnpacker;
  {
    std::lock_guard<std::mutex> guard(customUnpackersMu_);
    const auto found = customUnpackers_.find(serializable->customTypeId());
    if (found != customUnpackers_.end()) {
      nativeUnpacker = found->second.unpack;
    }
  }
  if (nativeUnpacker != nullptr && nativeUnpacker->kind() == SerializableKind::Worklet) {
    return invokeWorklet(context, *nativeUnpacker, &data, 1);
  }
  const jsi::Value registry = runtime.global().getProperty(runtime, "__customSerializationRegistry");
  if (!registry.isObject()) {
    return jsi::Value::undefined();
  }
  const jsi::Value entry = registry.getObject(runtime).getProperty(
      runtime, static_cast<double>(serializable->customTypeId()));
  if (!entry.isObject()) {
    return jsi::Value::undefined();
  }
  const jsi::Value unpack = entry.getObject(runtime).getProperty(runtime, "unpack");
  if (!unpack.isObject() || !unpack.getObject(runtime).isFunction(runtime)) {
    return jsi::Value::undefined();
  }
  return unpack.getObject(runtime).getFunction(runtime).call(runtime, data);
}

// --- shareables / synchronizables -------------------------------------------

namespace {

jsi::Value resolvedPromise(jsi::Runtime& runtime, jsi::Value value) {
  const jsi::Function promise = runtime.global().getPropertyAsFunction(runtime, "Promise");
  const jsi::Function resolve = promise.getPropertyAsFunction(runtime, "resolve");
  return resolve.call(runtime, std::move(value));
}

}  // namespace

jsi::Value WorkletsEngine::materializeShareable(
    RuntimeContext& context, const std::shared_ptr<NativeSerializable>& serializable) {
  jsi::Runtime& runtime = *context.runtime;
  const std::shared_ptr<reanimated_core::ShareableCell> cell = serializable->shareable();
  if (cell == nullptr) {
    return jsi::Value::undefined();
  }
  const bool isHost = context.runtimeId == serializable->hostRuntimeId();
  if (isHost) {
    (void)cell->hostOnFirstUse();
  }
  std::weak_ptr<WorkletsEngine> weak = weak_from_this();
  const uint32_t runtimeId = context.runtimeId;

  jsi::Object object(runtime);
  object.setProperty(runtime, "__shareableRef", jsi::Value(true));
  object.setProperty(runtime, kSerializableRefProperty, jsi::Value(true));
  object.setProperty(runtime, kNativeHandleProperty, makeReference(context, serializable));
  object.setProperty(runtime, "isHost", jsi::Value(isHost));

  // getSync(): decode the cell's snapshot in this runtime.
  const auto readValue = [weak, cell, runtimeId](jsi::Runtime& rt) -> jsi::Value {
    const std::shared_ptr<const reanimated_core::Frame> snapshot = cell->snapshot();
    if (snapshot == nullptr) {
      return jsi::Value::undefined();
    }
    const std::shared_ptr<WorkletsEngine> engine = weak.lock();
    if (engine == nullptr) {
      return jsi::Value::undefined();
    }
    RuntimeContext* context = engine->contextOf(runtimeId);
    if (context == nullptr || context->runtime != &rt) {
      return jsi::Value::undefined();
    }
    bool decoded = false;
    jsi::Value value = engine->codec_.decode(*context, *snapshot, decoded);
    return decoded ? std::move(value) : jsi::Value::undefined();
  };
  object.setProperty(
      runtime, "getSync",
      jsi::Function::createFromHostFunction(
          runtime, jsi::PropNameID::forAscii(runtime, "getSync"), 0,
          [readValue](jsi::Runtime& rt, const jsi::Value&, const jsi::Value*, size_t) {
            return readValue(rt);
          }));
  object.setProperty(
      runtime, "getAsync",
      jsi::Function::createFromHostFunction(
          runtime, jsi::PropNameID::forAscii(runtime, "getAsync"), 0,
          [readValue, isHost, callerKind = context.kind, bundleMode = bundleModeEnabled_](
              jsi::Runtime& rt, const jsi::Value&, const jsi::Value*, size_t) {
            if (!bundleMode && !isHost && callerKind != reanimated_core::sm::RuntimeKind::RN) {
              throw jsi::JSError(rt, "`Shareable.getAsync` can only be called on the RN Runtime");
            }
            return resolvedPromise(rt, readValue(rt));
          }));
  const auto writeValue = [weak, cell, runtimeId](jsi::Runtime& rt, const jsi::Value& value) {
    const std::shared_ptr<WorkletsEngine> engine = weak.lock();
    if (engine == nullptr) {
      return;
    }
    RuntimeContext* context = engine->contextOf(runtimeId);
    if (context == nullptr || context->runtime != &rt) {
      return;
    }
    jsi::Value next(rt, value);
    if (next.isObject() && next.getObject(rt).isFunction(rt)) {
      // The published API also accepts an updater: apply it to the current value.
      jsi::Value current;
      if (const std::shared_ptr<const reanimated_core::Frame> snapshot = cell->snapshot()) {
        bool decoded = false;
        current = engine->codec_.decode(*context, *snapshot, decoded);
        if (!decoded) {
          current = jsi::Value::undefined();
        }
      }
      next = next.getObject(rt).getFunction(rt).call(rt, current);
    }
    std::shared_ptr<const reanimated_core::Frame> frame = engine->codec_.encode(*context, next);
    if (frame != nullptr) {
      (void)cell->publish(std::move(frame));
    }
  };
  object.setProperty(
      runtime, "setSync",
      jsi::Function::createFromHostFunction(
          runtime, jsi::PropNameID::forAscii(runtime, "setSync"), 1,
          [writeValue](jsi::Runtime& rt, const jsi::Value&, const jsi::Value* args, size_t count) {
            if (count >= 1) {
              writeValue(rt, args[0]);
            }
            return jsi::Value::undefined();
          }));
  object.setProperty(
      runtime, "setAsync",
      jsi::Function::createFromHostFunction(
          runtime, jsi::PropNameID::forAscii(runtime, "setAsync"), 1,
          [writeValue](jsi::Runtime& rt, const jsi::Value&, const jsi::Value* args, size_t count) {
            if (count >= 1) {
              writeValue(rt, args[0]);
            }
            return resolvedPromise(rt, jsi::Value::undefined());
          }));

  if (isHost) {
    // The host side exposes the value itself through a live getter + setter, so
    // reads and writes on the host runtime stay synchronized with the cell.
    jsi::Object descriptor(runtime);
    descriptor.setProperty(
        runtime, "get",
        jsi::Function::createFromHostFunction(
            runtime, jsi::PropNameID::forAscii(runtime, "get"), 0,
            [readValue](jsi::Runtime& rt, const jsi::Value&, const jsi::Value*, size_t) {
              return readValue(rt);
            }));
    descriptor.setProperty(
        runtime, "set",
        jsi::Function::createFromHostFunction(
            runtime, jsi::PropNameID::forAscii(runtime, "set"), 1,
            [writeValue](jsi::Runtime& rt, const jsi::Value&, const jsi::Value* args, size_t count) {
              if (count >= 1) {
                writeValue(rt, args[0]);
              }
              return jsi::Value::undefined();
            }));
    descriptor.setProperty(runtime, "enumerable", jsi::Value(true));
    descriptor.setProperty(runtime, "configurable", jsi::Value(true));
    const jsi::Function defineProperty = runtime.global()
                                             .getPropertyAsObject(runtime, "Object")
                                             .getPropertyAsFunction(runtime, "defineProperty");
    (void)defineProperty.call(runtime, object, jsi::String::createFromAscii(runtime, "value"),
                              std::move(descriptor));
  } else {
    (void)cell->createGuest();
  }
  // The published API decorates the host or the guest object with a worklet, which
  // must return the object it received (a decorator that returns something else is
  // ignored: the Shareable identity stays the native one).
  const std::shared_ptr<NativeSerializable>& decorator =
      isHost ? serializable->hostDecorator() : serializable->guestDecorator();
  if (decorator != nullptr) {
    const jsi::Value decoratorValue = materializeSerializable(context, decorator);
    if (decoratorValue.isObject() && decoratorValue.getObject(runtime).isFunction(runtime)) {
      (void)decoratorValue.getObject(runtime).getFunction(runtime).call(runtime, object);
    }
  }
  return jsi::Value(std::move(object));
}

jsi::Value WorkletsEngine::materializeSynchronizable(
    RuntimeContext& context, const std::shared_ptr<NativeSerializable>& serializable) {
  jsi::Runtime& runtime = *context.runtime;
  const std::shared_ptr<SynchronizableSlot> slot = serializable->synchronizable();
  if (slot == nullptr) {
    return jsi::Value::undefined();
  }
  std::weak_ptr<WorkletsEngine> weak = weak_from_this();
  const uint32_t runtimeId = context.runtimeId;

  jsi::Object object(runtime);
  object.setProperty(runtime, kSerializableRefProperty, jsi::Value(true));
  object.setProperty(runtime, "__synchronizableRef", jsi::Value(true));
  object.setProperty(runtime, kNativeHandleProperty, makeReference(context, serializable));

  const auto readValue = [weak, runtimeId](jsi::Runtime& rt,
                                           const SynchronizableValue& stored) -> jsi::Value {
    switch (stored.kind) {
      case SynchronizableScalarKind::Number:
        return jsi::Value(stored.numberValue);
      case SynchronizableScalarKind::Bool:
        return jsi::Value(stored.boolValue);
      case SynchronizableScalarKind::HostObject:
        if (stored.hostObject == nullptr) {
          return jsi::Value::undefined();
        }
        return jsi::Value(jsi::Object::createFromHostObject(rt, stored.hostObject));
      case SynchronizableScalarKind::Frame:
        break;
    }
    if (stored.frame == nullptr) {
      return jsi::Value::undefined();
    }
    const std::shared_ptr<WorkletsEngine> engine = weak.lock();
    if (engine == nullptr) {
      return jsi::Value::undefined();
    }
    RuntimeContext* context = engine->contextOf(runtimeId);
    if (context == nullptr || context->runtime != &rt) {
      return jsi::Value::undefined();
    }
    bool decoded = false;
    jsi::Value value = engine->codec_.decode(*context, *stored.frame, decoded);
    return decoded ? std::move(value) : jsi::Value::undefined();
  };

  object.setProperty(
      runtime, "getDirty",
      jsi::Function::createFromHostFunction(
          runtime, jsi::PropNameID::forAscii(runtime, "getDirty"), 0,
          [readValue, slot](jsi::Runtime& rt, const jsi::Value&, const jsi::Value*, size_t) {
            return readValue(rt, slot->takeDirty());
          }));
  object.setProperty(
      runtime, "getBlocking",
      jsi::Function::createFromHostFunction(
          runtime, jsi::PropNameID::forAscii(runtime, "getBlocking"), 0,
          [readValue, slot](jsi::Runtime& rt, const jsi::Value&, const jsi::Value*, size_t) {
            return readValue(rt, slot->read());
          }));
  const auto publishValue = [slot](WorkletsEngine& engine,
                                   RuntimeContext& context,
                                   const jsi::Value& next) {
    if (next.isNumber()) {
      slot->writeNumber(next.asNumber());
      return;
    }
    if (next.isBool()) {
      slot->writeBool(next.getBool());
      return;
    }
    jsi::Runtime& rt = *context.runtime;
    if (next.isObject() && next.getObject(rt).isHostObject(rt)) {
      const std::shared_ptr<jsi::HostObject> hostObj = next.getObject(rt).getHostObject(rt);
      if (dynamic_cast<const SerializableRefHostObject*>(hostObj.get()) == nullptr) {
        slot->writeHostObject(hostObj);
        return;
      }
    }
    std::shared_ptr<NativeSerializable> encoded = engine.encodeEphemeralValue(context, next);
    if (encoded != nullptr && encoded->payload() != nullptr) {
      slot->write(encoded->payload(), std::move(encoded));
    }
  };
  const auto writeValue = [weak, slot, runtimeId, readValue, publishValue](
                              jsi::Runtime& rt, const jsi::Value& value) {
    if (value.isNumber()) {
      slot->writeNumber(value.asNumber());
      return;
    }
    if (value.isBool()) {
      slot->writeBool(value.getBool());
      return;
    }
    const std::shared_ptr<WorkletsEngine> engine = weak.lock();
    if (engine == nullptr) {
      return;
    }
    RuntimeContext* context = engine->contextOf(runtimeId);
    if (context == nullptr || context->runtime != &rt) {
      return;
    }
    jsi::Value next(rt, value);
    if (next.isObject() && next.getObject(rt).isFunction(rt)) {
      struct SlotUnlockGuard {
        const std::shared_ptr<SynchronizableSlot>& target;
        ~SlotUnlockGuard() { target->unlock(); }
      };
      (void)slot->lock();
      SlotUnlockGuard unlockGuard{slot};
      jsi::Value current = readValue(rt, slot->read());
      next = next.getObject(rt).getFunction(rt).call(rt, current);
      publishValue(*engine, *context, next);
      return;
    }
    publishValue(*engine, *context, next);
  };
  object.setProperty(
      runtime, "setBlocking",
      jsi::Function::createFromHostFunction(
          runtime, jsi::PropNameID::forAscii(runtime, "setBlocking"), 1,
          [writeValue](jsi::Runtime& rt, const jsi::Value&, const jsi::Value* args, size_t count) {
            if (count >= 1) {
              writeValue(rt, args[0]);
            }
            return jsi::Value::undefined();
          }));
  if (slot->isFixed()) {
    object.setProperty(
        runtime, "setDirty",
        jsi::Function::createFromHostFunction(
            runtime, jsi::PropNameID::forAscii(runtime, "setDirty"), 1,
            [writeValue](jsi::Runtime& rt, const jsi::Value&, const jsi::Value* args, size_t count) {
              if (count >= 1) {
                writeValue(rt, args[0]);
              }
              return jsi::Value::undefined();
            }));
  }
  object.setProperty(
      runtime, "lock",
      jsi::Function::createFromHostFunction(
          runtime, jsi::PropNameID::forAscii(runtime, "lock"), 0,
          [slot](jsi::Runtime&, const jsi::Value&, const jsi::Value*, size_t) {
            return jsi::Value(slot->lock());
          }));
  object.setProperty(
      runtime, "unlock",
      jsi::Function::createFromHostFunction(
          runtime, jsi::PropNameID::forAscii(runtime, "unlock"), 0,
          [slot](jsi::Runtime&, const jsi::Value&, const jsi::Value*, size_t) {
            slot->unlock();
            return jsi::Value::undefined();
          }));
  return jsi::Value(std::move(object));
}

std::shared_ptr<NativeSerializable> WorkletsEngine::mintShareable(
    RuntimeContext& context,
    uint32_t hostRuntimeId,
    const jsi::Value& initial,
    bool initSynchronously,
    const jsi::Value& decorateHost,
    const jsi::Value& decorateGuest) {
  std::shared_ptr<const reanimated_core::Frame> frame = codec_.encode(context, initial);
  if (frame == nullptr) {
    return nullptr;
  }
  std::shared_ptr<reanimated_core::ShareableCell> cell =
      reanimated_core::ShareableCell::create(std::move(frame));
  if (cell == nullptr) {
    return nullptr;
  }
  std::shared_ptr<NativeSerializable> payload = mintEmpty(SerializableKind::Shareable);
  if (payload == nullptr) {
    return nullptr;
  }
  payload->setShareable(cell);
  payload->setHostRuntimeId(hostRuntimeId);
  payload->setDecorators(resolveReference(context, decorateHost),
                         resolveReference(context, decorateGuest));
  (void)initSynchronously;
  return payload;
}

std::shared_ptr<NativeSerializable> WorkletsEngine::mintSynchronizable(RuntimeContext& context,
                                                                     const jsi::Value& initial,
                                                                     bool isFixed) {
  jsi::Runtime& runtime = *context.runtime;
  if (initial.isObject() && initial.getObject(runtime).isHostObject(runtime)) {
    const std::shared_ptr<jsi::HostObject> hostObj = initial.getObject(runtime).getHostObject(runtime);
    if (dynamic_cast<const SerializableRefHostObject*>(hostObj.get()) == nullptr) {
      std::shared_ptr<NativeSerializable> payload = mintEmpty(SerializableKind::Synchronizable);
      if (payload == nullptr) {
        return nullptr;
      }
      auto slot = std::make_shared<SynchronizableSlot>(WorkletsCodec::encodeUndefined(), isFixed);
      slot->writeHostObject(hostObj);
      payload->setSynchronizable(std::move(slot));
      return payload;
    }
  }
  std::vector<std::pair<uint32_t, uint32_t>> childRefs;
  std::shared_ptr<const reanimated_core::Frame> frame =
      codec_.encode(context, initial, &childRefs);
  if (frame == nullptr) {
    frame = WorkletsCodec::encodeUndefined();
  }
  std::shared_ptr<NativeSerializable> payload = mintEmpty(SerializableKind::Synchronizable);
  if (payload == nullptr) {
    return nullptr;
  }
  payload->setSynchronizable(std::make_shared<SynchronizableSlot>(std::move(frame), isFixed));
  if (!childRefs.empty()) {
    payload->adoptChildRefs(weak_from_this(), &serializables_, std::move(childRefs));
  }
  return payload;
}

// --- scheduling -------------------------------------------------------------

std::shared_ptr<const reanimated_core::Frame> WorkletsEngine::encodeArgs(RuntimeContext& context,
                                                                       const jsi::Value* args,
                                                                       size_t count) {
  jsi::Runtime& runtime = *context.runtime;
  if (count > reanimated_core::kFrameMaxContainerEntries) {
    return nullptr;
  }
  jsi::Array array(runtime, count);
  for (size_t index = 0; index < count; ++index) {
    array.setValueAtIndex(runtime, index, args[index]);
  }
  return codec_.encode(context, jsi::Value(runtime, array));
}

jsi::Value WorkletsEngine::decodeArguments(RuntimeContext& context,
                                           const std::shared_ptr<const reanimated_core::Frame>& frame,
                                           bool& ok) {
  jsi::Runtime& runtime = *context.runtime;
  if (frame == nullptr) {
    ok = true;
    return jsi::Value(jsi::Array(runtime, 0));
  }
  jsi::Value decoded = codec_.decode(context, *frame, ok);
  if (!ok || !decoded.isObject() || !decoded.getObject(runtime).isArray(runtime)) {
    ok = false;
    return jsi::Value(jsi::Array(runtime, 0));
  }
  return decoded;
}

jsi::Value WorkletsEngine::callSerializable(
    RuntimeContext& context,
    const std::shared_ptr<NativeSerializable>& callee,
    const std::shared_ptr<const reanimated_core::Frame>& argumentsFrame) {
  jsi::Runtime& runtime = *context.runtime;
  RW_ASSERT(callee != nullptr);
  bool decoded = true;
  jsi::Value arguments = decodeArguments(context, argumentsFrame, decoded);
  if (!decoded) {
    throw jsi::JSError(runtime, "could not decode the arguments of a cross-runtime call");
  }
  const jsi::Array array = arguments.getObject(runtime).getArray(runtime);
  const size_t count = array.size(runtime);
  std::vector<jsi::Value> values;
  values.reserve(count);
  for (size_t index = 0; index < count; ++index) {
    values.push_back(array.getValueAtIndex(runtime, index));
  }
  switch (callee->kind()) {
    case SerializableKind::Worklet:
      return invokeWorklet(context, *callee, values.data(), values.size());
    case SerializableKind::RemoteFunction: {
      if (callee->remoteRuntimeId() == context.runtimeId) {
        const std::shared_ptr<jsi::Object> fnObj = remoteFunctions_.object(callee->remoteId());
        if (fnObj == nullptr || !fnObj->isFunction(runtime)) {
          throw jsi::JSError(runtime, "the remote function is no longer callable");
        }
        return fnObj->getFunction(runtime).call(
            runtime, static_cast<const jsi::Value*>(values.data()), values.size());
      }
      dispatchRemoteCall(callee->remoteRuntimeId(), callee->remoteId(), argumentsFrame, callee);
      return jsi::Value::undefined();
    }
    case SerializableKind::HostFunction: {
      if (!callee->hostFunction()) {
        throw jsi::JSError(runtime, "the host function is no longer callable");
      }
      return callee->hostFunction()(
          runtime, jsi::Value::undefined(),
          static_cast<const jsi::Value*>(values.data()), values.size());
    }
    case SerializableKind::Custom: {
      const jsi::Value unpacked = materializeCustom(context, callee);
      if (unpacked.isObject() && unpacked.getObject(runtime).isFunction(runtime)) {
        return values.empty()
                   ? unpacked.getObject(runtime).getFunction(runtime).call(runtime)
                   : unpacked.getObject(runtime).getFunction(runtime).call(
                         runtime, static_cast<const jsi::Value*>(values.data()), values.size());
      }
      break;
    }
    case SerializableKind::Value:
    case SerializableKind::Shareable:
    case SerializableKind::Synchronizable:
    case SerializableKind::BigInt:
    case SerializableKind::OpaqueObject:
    case SerializableKind::HostObject:
    case SerializableKind::ArrayBufferView:
    case SerializableKind::TurboModuleLike:
      break;
  }
  // A non-callable payload is a caller bug: report it instead of silently doing
  // nothing.
  throw jsi::JSError(runtime, std::string("this serializable is not callable (") +
                                  serializableKindName(callee->kind()) + ")");
}

bool WorkletsEngine::scheduleOnUI(RuntimeContext& caller,
                                 const jsi::Value& workletsArray,
                                 const jsi::Value& argumentsArray) {
  const std::shared_ptr<NativeSerializable> worklets = resolveReference(caller, workletsArray);
  const std::shared_ptr<NativeSerializable> arguments = resolveReference(caller, argumentsArray);
  if (worklets == nullptr || worklets->payload() == nullptr) {
    android::logWarn("scheduleOnUI: worklets is null or has no payload (argsNull=%d)",
                     arguments == nullptr ? 1 : 0);
    refusals_.fetch_add(1, std::memory_order_acq_rel);
    return false;
  }
  if (ui_ == nullptr) {
    refusals_.fetch_add(1, std::memory_order_acq_rel);
    return false;
  }
  const std::shared_ptr<WorkletsEngine> self = shared_from_this();
  const bool posted = ui_->postJob([self, worklets, arguments](jsi::Runtime& runtime) {
    RuntimeContext* context = self->contextOf(kUiRuntimeId);
    if (context == nullptr || context->runtime != &runtime) {
      return;
    }
    bool decoded = true;
    jsi::Value workletArray = self->codec_.decode(*context, *worklets->payload(), decoded);
    if (!decoded || !workletArray.isObject()) {
      android::logWarn("scheduleOnUI: failed to decode workletArray (decoded=%d)", decoded ? 1 : 0);
      self->failedJobs_.fetch_add(1, std::memory_order_acq_rel);
      return;
    }
    jsi::Runtime& rt = *context->runtime;
    const jsi::Array array = workletArray.getObject(rt).getArray(rt);
    if (array.size(rt) == 0) {
      return;
    }
    jsi::Value first = array.getValueAtIndex(rt, 0);
    if (!first.isObject() || !first.getObject(rt).isFunction(rt)) {
      android::logWarn("scheduleOnUI: workletArray[0] is not a function");
      self->failedJobs_.fetch_add(1, std::memory_order_acq_rel);
      return;
    }
    bool argumentsDecoded = true;
    const std::shared_ptr<const reanimated_core::Frame> argsFrame =
        arguments != nullptr ? arguments->payload() : nullptr;
    jsi::Value decodedArgs = self->decodeArguments(*context, argsFrame, argumentsDecoded);
    if (!argumentsDecoded) {
      android::logWarn("scheduleOnUI: failed to decode arguments");
      self->failedJobs_.fetch_add(1, std::memory_order_acq_rel);
      return;
    }
    const jsi::Array argumentArray = decodedArgs.getObject(rt).getArray(rt);
    const size_t count = argumentArray.size(rt);
    std::vector<jsi::Value> values;
    values.reserve(count);
    for (size_t index = 0; index < count; ++index) {
      values.push_back(argumentArray.getValueAtIndex(rt, index));
    }
    (void)first.getObject(rt).getFunction(rt).call(
        rt, static_cast<const jsi::Value*>(values.data()), values.size());
  });
  if (posted) {
    scheduledJobs_.fetch_add(1, std::memory_order_acq_rel);
  } else {
    refusals_.fetch_add(1, std::memory_order_acq_rel);
  }
  return posted;
}

jsi::Value WorkletsEngine::runOnUISync(RuntimeContext& caller, const jsi::Value& worklet) {
  jsi::Runtime& callerRuntime = *caller.runtime;
  const std::shared_ptr<NativeSerializable> payload = resolveReference(caller, worklet);
  if (payload == nullptr) {
    throw jsi::JSError(callerRuntime, "runOnUISync: the worklet is not a serializable");
  }
  if (ui_ == nullptr) {
    throw jsi::JSError(callerRuntime, "runOnUISync: the UI runtime is not running");
  }
  if (!beginWaitForUi()) {
    throw jsi::JSError(callerRuntime,
                       "runOnUISync: refusing a wait that would deadlock the UI and JS threads");
  }
  const std::shared_ptr<WorkletsEngine> self = shared_from_this();
  const SyncOutcome outcome = ui_->runSync(
      [self, payload](jsi::Runtime& runtime, SyncOutcome& result) {
        RuntimeContext* context = self->contextOf(kUiRuntimeId);
        if (context == nullptr || context->runtime != &runtime) {
          result.error = "the UI runtime went away";
          return;
        }
        try {
          static thread_local uint32_t sUiSyncDepth = 0;
          struct DepthGuard {
            uint32_t& d;
            explicit DepthGuard(uint32_t& ref) : d(ref) { d += 1; }
            ~DepthGuard() { d -= 1; }
          } depthGuard(sUiSyncDepth);
          if (sUiSyncDepth == 1) {
            context->rootTaskId.fetch_add(1, std::memory_order_acq_rel);
          }
          const jsi::Value value = self->invokeWorklet(*context, *payload, nullptr, 0);
          if (sUiSyncDepth == 1) {
            (void)runtime.drainMicrotasks();
          }
          result.frame = self->codec_.encode(*context, value);
          result.ok = result.frame != nullptr;
          if (!result.ok) {
            result.error = "the UI runtime could not encode the result";
          }
        } catch (const jsi::JSError& err) {
          result.ok = false;
          result.error = err.getMessage();
          if (!err.getStack().empty()) {
            result.error += "\n[UI] " + err.getStack();
          }
        } catch (const std::exception& ex) {
          result.ok = false;
          result.error = ex.what();
        }
      });
  endWaitForUi();
  if (!outcome.ok) {
    const std::string message = outcome.error.empty() ? "runOnUISync failed" : outcome.error;
    android::logError("runOnUISync failed: %s", message.c_str());
    throw jsi::JSError(callerRuntime, message);
  }
  if (outcome.frame == nullptr) {
    return jsi::Value::undefined();
  }
  bool decoded = false;
  jsi::Value value = codec_.decode(caller, *outcome.frame, decoded);
  if (!decoded) {
    throw jsi::JSError(callerRuntime, "runOnUISync: could not decode the result");
  }
  return value;
}

bool WorkletsEngine::scheduleRnJob(RnJob job) {
  {
    std::lock_guard<std::mutex> guard(rnQueueMu_);
    if (rnQueue_.size() >= kMaxJsQueueJobs) {
      android::logWarn("scheduleRnJob: rnQueue overflow (%zu >= %u)", rnQueue_.size(),
                       kMaxJsQueueJobs);
      refusals_.fetch_add(1, std::memory_order_acq_rel);
      return false;
    }
    rnQueue_.push_back(std::move(job));
  }
  if (!android::JavaBridge::shared().postToJsQueue(0)) {
    android::logWarn("could not post the JS-queue wake");
    return false;
  }
  return true;
}

void WorkletsEngine::drainJsQueue() {
  if (!rn_.valid()) {
    return;
  }
  for (uint32_t step = 0; step < kMaxJsDrainJobs; ++step) {
    RnJob job;
    {
      std::lock_guard<std::mutex> guard(rnQueueMu_);
      if (rnQueue_.empty()) {
        return;
      }
      job = std::move(rnQueue_.front());
      rnQueue_.erase(rnQueue_.begin());
    }
    runRnJob(job);
    if (rn_.valid()) {
      (void)rn_.runtime->drainMicrotasks();
    }
  }
  // The bounded drain ran out: ask for another turn instead of starving the rest.
  {
    std::lock_guard<std::mutex> guard(rnQueueMu_);
    if (rnQueue_.empty()) {
      return;
    }
  }
  (void)android::JavaBridge::shared().postToJsQueue(0);
}

bool WorkletsEngine::drainMainQueue() {
  // The UI runtime owns everything that runs on the main thread; this entry point
  // only exists so Java can hand the Looper turn to it.
  if (ui_ == nullptr) {
    return false;
  }
  ui_->drain(false);
  return true;
}

void WorkletsEngine::withUiRuntime(void (*fn)(jsi::Runtime&, void*), void* ctx) {
  if (ui_ == nullptr) {
    return;
  }
  ui_->withGuardedRuntime(fn, ctx);
}

void WorkletsEngine::setUiPaused(bool paused) {
  if (ui_ != nullptr) {
    ui_->setPaused(paused);
  }
}

bool WorkletsEngine::isUiPaused() const noexcept {
  return ui_ != nullptr && ui_->paused();
}

void WorkletsEngine::runRnJob(RnJob& job) {
  if (job.kind == RnJobKind::PauseForSync) {
    if (job.barrier != nullptr) {
      std::unique_lock<std::mutex> lock(job.barrier->mu);
      job.barrier->parked = true;
      job.barrier->cv.notify_one();
      job.barrier->cv.wait_for(lock, std::chrono::milliseconds(kSyncWaitTimeoutMs),
                               [&]() { return job.barrier->done; });
    }
    return;
  }
  if (!rn_.valid()) {
    if (job.waiter != nullptr) {
      SyncOutcome outcome;
      outcome.error = "the React Native runtime is gone";
      job.waiter->complete(std::move(outcome));
    }
    return;
  }
  jsi::Runtime& runtime = *rn_.runtime;
  jsi::Value result = jsi::Value::undefined();
  std::string error;
  try {
    if (job.kind == RnJobKind::ReleaseRemote) {
      remoteFunctions_.remove(job.remoteId);
      return;
    }
    if (job.kind == RnJobKind::CallRemote) {
      const std::shared_ptr<jsi::Object> fnObj = remoteFunctions_.object(job.remoteId);
      if (fnObj == nullptr) {
        error = "this remote function was released";
      } else {
        bool decoded = true;
        jsi::Value arguments = decodeArguments(rn_, job.arguments, decoded);
        if (!decoded) {
          error = "could not decode the arguments of a remote call";
        } else {
          const jsi::Array array = arguments.getObject(runtime).getArray(runtime);
          const size_t count = array.size(runtime);
          std::vector<jsi::Value> values;
          values.reserve(count);
          for (size_t index = 0; index < count; ++index) {
            values.push_back(array.getValueAtIndex(runtime, index));
          }
          if (!fnObj->isFunction(runtime)) {
            error = "the remote function is no longer callable";
          } else {
            result = fnObj->getFunction(runtime).call(
                runtime, static_cast<const jsi::Value*>(values.data()), values.size());
          }
        }
      }
    } else {
      result = callSerializable(rn_, job.callee, job.arguments);
    }
  } catch (const jsi::JSError& jsError) {
    error = jsError.getMessage();
  } catch (const std::exception& exception) {
    error = exception.what();
  }
  if (job.waiter == nullptr) {
    if (!error.empty()) {
      failedJobs_.fetch_add(1, std::memory_order_acq_rel);
      android::logError("scheduled React Native call failed: %s", error.c_str());
    }
    return;
  }
  SyncOutcome outcome;
  if (error.empty()) {
    outcome.frame = codec_.encode(rn_, result);
    outcome.ok = outcome.frame != nullptr;
    if (!outcome.ok) {
      outcome.error = "could not encode the result";
    }
  } else {
    outcome.error = error;
  }
  job.waiter->complete(std::move(outcome));
}

bool WorkletsEngine::scheduleOnRn(RuntimeContext& caller,
                                const jsi::Value& callee,
                                const jsi::Value& arguments) {
  jsi::Runtime& runtime = *caller.runtime;
  const std::shared_ptr<NativeSerializable> argumentsPayload = resolveReference(caller, arguments);
  std::shared_ptr<const reanimated_core::Frame> argsFrame =
      argumentsPayload != nullptr ? argumentsPayload->payload() : nullptr;
  // The callee is either a serializable the JS layer minted, or a function value:
  // a materialized remote callable (tagged) or a plain React Native function.
  const std::shared_ptr<NativeSerializable> payload = resolveReference(caller, callee);
  if (payload != nullptr && payload->kind() == SerializableKind::RemoteFunction) {
    return scheduleRnJob(RnJob{RnJobKind::CallRemote, payload, std::move(argsFrame),
                               payload->remoteId(), nullptr, argumentsPayload, nullptr});
  }
  if (payload != nullptr) {
    return scheduleRnJob(RnJob{RnJobKind::CallCallee, payload, std::move(argsFrame), 0, nullptr,
                               argumentsPayload, nullptr});
  }
  if (!callee.isObject() || !callee.getObject(runtime).isFunction(runtime)) {
    refusals_.fetch_add(1, std::memory_order_acq_rel);
    return false;
  }
  const jsi::Function function = callee.getObject(runtime).getFunction(runtime);
  const jsi::Value tagged = function.getProperty(runtime, "__remoteFunctionId");
  if (tagged.isNumber()) {
    const uint32_t remoteId = static_cast<uint32_t>(tagged.getNumber());
    std::shared_ptr<NativeSerializable> keepAlive;
    const jsi::Value rSlot = function.getProperty(runtime, "__reanimatedRemoteSlot");
    const jsi::Value rGen = function.getProperty(runtime, "__reanimatedRemoteGen");
    if (rSlot.isNumber() && rGen.isNumber()) {
      keepAlive = serializables_.find(static_cast<uint32_t>(rSlot.getNumber()),
                                      static_cast<uint32_t>(rGen.getNumber()));
    }
    return scheduleRnJob(RnJob{RnJobKind::CallRemote, std::move(keepAlive), std::move(argsFrame),
                               remoteId, nullptr, argumentsPayload, nullptr});
  }
  if (caller.runtimeId != kRnRuntimeId) {
    if (function.isHostFunction(runtime)) {
      const std::shared_ptr<NativeSerializable> hostFn =
          mintHostFunction(caller, function.getHostFunction(runtime), std::string());
      if (hostFn != nullptr) {
        return scheduleRnJob(RnJob{RnJobKind::CallCallee, hostFn, std::move(argsFrame), 0, nullptr,
                                   argumentsPayload, nullptr});
      }
    }
    std::string fnName;
    const jsi::Value nameVal = function.getProperty(runtime, "name");
    if (nameVal.isString()) {
      fnName = nameVal.getString(runtime).utf8(runtime);
    }
    throw jsi::JSError(
        runtime,
        "[Worklets] Locally defined function passed to scheduleOnRN" +
            (fnName.empty() ? std::string() : " (" + fnName + ")") +
            " cannot be called from a Worklet Runtime.");
  }
  // A plain function of the RN runtime: register it for this single call and
  // immediately release the slot when the job completes so it never leaks (P4).
  const std::shared_ptr<NativeSerializable> minted =
      mintRemoteFunction(caller, function, std::string());
  if (minted == nullptr) {
    return false;
  }
  const uint32_t mSlot = minted->handleSlot();
  const uint32_t mGen = minted->handleGeneration();
  const uint32_t mRemoteId = minted->remoteId();
  serializables_.retainRef(mSlot, mGen);
  std::weak_ptr<WorkletsEngine> weak = weak_from_this();
  std::shared_ptr<NativeSerializable> scopedRelease(
      minted.get(), [weak, mSlot, mGen](NativeSerializable*) {
        if (const std::shared_ptr<WorkletsEngine> eng = weak.lock()) {
          eng->serializables_.releaseRef(mSlot, mGen);
        }
      });
  return scheduleRnJob(RnJob{RnJobKind::CallRemote, std::move(scopedRelease), std::move(argsFrame),
                             mRemoteId, nullptr, argumentsPayload, nullptr});
}

jsi::Value WorkletsEngine::runOnRnSync(RuntimeContext& caller,
                                     const jsi::Value& callee,
                                     const jsi::Value& arguments) {
  jsi::Runtime& callerRuntime = *caller.runtime;
  const std::shared_ptr<NativeSerializable> argumentsPayload = resolveReference(caller, arguments);
  const std::shared_ptr<const reanimated_core::Frame> argsFrame =
      argumentsPayload != nullptr ? argumentsPayload->payload() : nullptr;

  uint32_t remoteId = 0;
  std::shared_ptr<NativeSerializable> payload = resolveReference(caller, callee);
  RnJobKind jobKind = RnJobKind::CallRemote;
  std::shared_ptr<NativeSerializable> workletCallee;
  if (payload != nullptr && payload->kind() == SerializableKind::RemoteFunction) {
    remoteId = payload->remoteId();
  } else if (payload != nullptr && payload->kind() == SerializableKind::Worklet) {
    jobKind = RnJobKind::CallCallee;
    workletCallee = payload;
  } else {
    if (!callee.isObject() || !callee.getObject(callerRuntime).isFunction(callerRuntime)) {
      throw jsi::JSError(callerRuntime, "runOnRNSync: the function is not callable");
    }
    const jsi::Function function = callee.getObject(callerRuntime).getFunction(callerRuntime);
    const jsi::Value tagged = function.getProperty(callerRuntime, "__remoteFunctionId");
    const jsi::Value wHash = function.getProperty(callerRuntime, "__workletHash");
    if (tagged.isNumber()) {
      remoteId = static_cast<uint32_t>(tagged.getNumber());
    } else if (wHash.isNumber()) {
      workletCallee = mintWorklet(caller, function, false);
      if (workletCallee == nullptr) {
        throw jsi::JSError(callerRuntime, "runOnRNSync: could not serialize worklet");
      }
      jobKind = RnJobKind::CallCallee;
    } else if (caller.runtimeId == kRnRuntimeId) {
      const std::shared_ptr<NativeSerializable> minted =
          mintRemoteFunction(caller, function, std::string());
      if (minted == nullptr) {
        throw jsi::JSError(callerRuntime, "runOnRNSync: could not register the function");
      }
      remoteId = minted->remoteId();
    } else {
      std::string fnName;
      const jsi::Value nameVal = function.getProperty(callerRuntime, "name");
      if (nameVal.isString()) {
        fnName = nameVal.getString(callerRuntime).utf8(callerRuntime);
      }
      // Never pass a UI/Worker jsi::Function to the RN Hermes runtime (SIGSEGV).
      throw jsi::JSError(
          callerRuntime,
          "[Worklets] Locally defined function passed to runOnRNSync" +
              (fnName.empty() ? std::string() : " (" + fnName + ")") +
              " cannot be called from a Worklet Runtime.");
    }
  }

  // Execute on the RN Hermes runtime directly on the calling thread so
  // `getCurrentThreadId()` matches the caller (UI / Worker / RN) while still
  // guaranteeing strict mutual exclusion against `mqt_v_js` via `PauseForSync`.
  auto executeDirectlyOnRn = [&]() -> SyncOutcome {
    SyncOutcome outcome;
    if (!rn_.valid()) {
      outcome.error = "the React Native runtime is gone";
      return outcome;
    }
    jsi::Runtime& rnRuntime = *rn_.runtime;
    try {
      jsi::Value result = jsi::Value::undefined();
      if (jobKind == RnJobKind::CallRemote) {
        const std::shared_ptr<jsi::Object> fnObj = remoteFunctions_.object(remoteId);
        if (fnObj == nullptr) {
          outcome.error = "this remote function was released";
          return outcome;
        }
        if (!fnObj->isFunction(rnRuntime)) {
          outcome.error = "the remote function is no longer callable";
          return outcome;
        }
        bool decoded = true;
        jsi::Value decodedArgs = decodeArguments(rn_, argsFrame, decoded);
        if (!decoded) {
          outcome.error = "could not decode the arguments of a remote call";
          return outcome;
        }
        const jsi::Array array = decodedArgs.getObject(rnRuntime).getArray(rnRuntime);
        const size_t count = array.size(rnRuntime);
        std::vector<jsi::Value> values;
        values.reserve(count);
        for (size_t index = 0; index < count; ++index) {
          values.push_back(array.getValueAtIndex(rnRuntime, index));
        }
        result = fnObj->getFunction(rnRuntime).call(
            rnRuntime, static_cast<const jsi::Value*>(values.data()), values.size());
      } else {
        result = callSerializable(rn_, workletCallee, argsFrame);
      }
      (void)rnRuntime.drainMicrotasks();
      outcome.frame = codec_.encode(rn_, result);
      outcome.ok = outcome.frame != nullptr;
      if (!outcome.ok) {
        outcome.error = "could not encode the result";
      }
    } catch (const jsi::JSError& jsError) {
      outcome.error = jsError.getMessage();
    } catch (const std::exception& exception) {
      outcome.error = exception.what();
    }
    return outcome;
  };

  const std::thread::id selfTid = std::this_thread::get_id();
  const bool onRnThread = (selfTid == rnThreadId_);
  const bool rnWaitingOnUs =
      (caller.runtimeId >= kFirstWorkerRuntimeId &&
       rnBlockedInWorkerId_.load(std::memory_order_acquire) == caller.runtimeId);

  SyncOutcome outcome;
  if (onRnThread || rnWaitingOnUs) {
    outcome = executeDirectlyOnRn();
  } else {
    std::lock_guard<std::mutex> directGuard(rnDirectSyncMu_);
    if (!beginWaitForRn()) {
      throw jsi::JSError(callerRuntime,
                         "runOnRNSync: refusing a wait that would deadlock the UI and JS threads");
    }
    auto barrier = std::make_shared<RnSyncBarrier>();
    const bool scheduled = scheduleRnJob(
        RnJob{RnJobKind::PauseForSync, nullptr, nullptr, 0, nullptr, nullptr, barrier});
    if (!scheduled) {
      endWaitForRn();
      throw jsi::JSError(callerRuntime, "runOnRNSync: the JS queue refused the call");
    }
    bool parked = false;
    {
      std::unique_lock<std::mutex> lock(barrier->mu);
      parked = barrier->cv.wait_for(lock, std::chrono::milliseconds(kSyncWaitTimeoutMs),
                                    [&]() { return barrier->parked; });
    }
    if (!parked) {
      {
        std::lock_guard<std::mutex> lock(barrier->mu);
        barrier->done = true;
      }
      barrier->cv.notify_one();
      endWaitForRn();
      throw jsi::JSError(callerRuntime, "runOnRNSync: timed out waiting for the JS thread");
    }
    struct BarrierRelease {
      std::shared_ptr<RnSyncBarrier> b;
      ~BarrierRelease() {
        {
          std::lock_guard<std::mutex> lock(b->mu);
          b->done = true;
        }
        b->cv.notify_one();
      }
    } releaseGuard{barrier};
    outcome = executeDirectlyOnRn();
    endWaitForRn();
  }
  if (!outcome.ok) {
    throw jsi::JSError(callerRuntime, "runOnRNSync failed: " + outcome.error);
  }
  if (outcome.frame == nullptr) {
    return jsi::Value::undefined();
  }
  bool decoded = false;
  jsi::Value value = codec_.decode(caller, *outcome.frame, decoded);
  if (!decoded) {
    throw jsi::JSError(callerRuntime, "runOnRNSync: could not decode the result");
  }
  return value;
}


// --- runtime-wide scheduling ------------------------------------------------

bool WorkletsEngine::postToRuntime(uint32_t runtimeId,
                                   std::function<void(jsi::Runtime&)> job) {
  if (runtimeId == kUiRuntimeId) {
    return ui_ != nullptr && ui_->postJob(std::move(job));
  }
  std::shared_ptr<WorkerRuntimeHost> host;
  {
    std::lock_guard<std::mutex> guard(workersMu_);
    for (const std::shared_ptr<WorkerEntry>& entry : workers_) {
      if (entry->runtimeId == runtimeId) {
        host = entry->host;
        break;
      }
    }
  }
  if (host == nullptr) {
    return false;
  }
  return host->postJob(std::move(job));
}

bool WorkletsEngine::postScheduled(uint32_t runtimeId,
                                   TaskSlot slot,
                                   std::function<void(jsi::Runtime&)> callback) {
  if (runtimeId == kUiRuntimeId && ui_ != nullptr) {
    switch (slot) {
      case TaskSlot::Job:
        return ui_->postJob(std::move(callback));
      case TaskSlot::Microtask:
        return ui_->postMicrotask(std::move(callback));
      case TaskSlot::Frame:
        return ui_->postFrame(std::move(callback));
      case TaskSlot::FrameFinalizer:
        return ui_->postFrameFinalizer(std::move(callback));
    }
    RW_UNREACHABLE();
  }
  // A Worker Runtime has no Choreographer: schedule `requestAnimationFrame`
  // on a 16ms frame cadence so `setImmediate` and `setTimeout(0)` run before rAF.
  if (slot == TaskSlot::Frame) {
    std::weak_ptr<WorkletsEngine> weak = weak_from_this();
    std::thread([weak, runtimeId, cb = std::move(callback)]() mutable {
      std::this_thread::sleep_for(std::chrono::milliseconds(16));
      if (const std::shared_ptr<WorkletsEngine> eng = weak.lock()) {
        if (eng->isRuntimeAlive(runtimeId)) {
          (void)eng->postToRuntime(runtimeId, std::move(cb));
        }
      }
    }).detach();
    return true;
  }
  return postToRuntime(runtimeId, std::move(callback));
}

void WorkletsEngine::dispatchRemoteCall(
    uint32_t ownerRuntimeId,
    uint32_t remoteId,
    std::shared_ptr<const reanimated_core::Frame> argumentsFrame,
    std::shared_ptr<NativeSerializable> keepAlive) {
  if (argumentsFrame == nullptr) {
    argumentsFrame = WorkletsCodec::encodeUndefined();
  }
  if (ownerRuntimeId == kRnRuntimeId) {
    (void)scheduleRnJob(RnJob{RnJobKind::CallRemote, std::move(keepAlive),
                              std::move(argumentsFrame), remoteId, nullptr, nullptr, nullptr});
    return;
  }
  const std::shared_ptr<WorkletsEngine> self = shared_from_this();
  const bool posted = postToRuntime(ownerRuntimeId, [self, remoteId, ownerRuntimeId,
                                                     keepAlive = std::move(keepAlive),
                                                     argumentsFrame](jsi::Runtime& runtime) {
    RuntimeContext* context = self->contextOf(ownerRuntimeId);
    if (context == nullptr || context->runtime != &runtime) {
      return;
    }
    const std::shared_ptr<jsi::Object> fnObj = self->remoteFunctions_.object(remoteId);
    if (fnObj == nullptr) {
      self->failedJobs_.fetch_add(1, std::memory_order_acq_rel);
      return;
    }
    bool decoded = true;
    jsi::Value arguments = self->decodeArguments(*context, argumentsFrame, decoded);
    if (!decoded) {
      self->failedJobs_.fetch_add(1, std::memory_order_acq_rel);
      return;
    }
    const jsi::Array array = arguments.getObject(runtime).getArray(runtime);
    const size_t count = array.size(runtime);
    std::vector<jsi::Value> values;
    values.reserve(count);
    for (size_t index = 0; index < count; ++index) {
      values.push_back(array.getValueAtIndex(runtime, index));
    }
    if (!fnObj->isFunction(runtime)) {
      self->failedJobs_.fetch_add(1, std::memory_order_acq_rel);
      return;
    }
    (void)fnObj->getFunction(runtime).call(
        runtime, static_cast<const jsi::Value*>(values.data()), values.size());
  });
  if (!posted) {
    refusals_.fetch_add(1, std::memory_order_acq_rel);
  }
}

bool WorkletsEngine::scheduleOnRuntime(RuntimeContext& caller,
                                       uint32_t runtimeId,
                                       const jsi::Value& worklet,
                                       const jsi::Value& args) {
  std::shared_ptr<NativeSerializable> payload = resolveReference(caller, worklet);
  if (payload == nullptr && worklet.isObject()) {
    const jsi::Object obj = worklet.getObject(*caller.runtime);
    if (obj.hasProperty(*caller.runtime, "__workletHash")) {
      payload = mintWorklet(caller, obj, false);
    }
  }
  if (payload == nullptr) {
    refusals_.fetch_add(1, std::memory_order_acq_rel);
    return false;
  }
  std::shared_ptr<NativeSerializable> argsOwner;
  if (args.isObject() && args.getObject(*caller.runtime).isArray(*caller.runtime)) {
    argsOwner = encodeValue(caller, args);
  }
  const std::shared_ptr<WorkletsEngine> self = shared_from_this();
  const bool posted =
      postToRuntime(runtimeId, [self, payload, runtimeId, argsOwner](jsi::Runtime& runtime) {
        RuntimeContext* context = self->contextOf(runtimeId);
        if (context == nullptr || context->runtime != &runtime) {
          self->failedJobs_.fetch_add(1, std::memory_order_acq_rel);
          return;
        }
        const std::shared_ptr<const reanimated_core::Frame> argsFrame =
            argsOwner != nullptr ? argsOwner->payload() : nullptr;
        (void)self->callSerializable(*context, payload, argsFrame);
      });
  if (posted) {
    scheduledJobs_.fetch_add(1, std::memory_order_acq_rel);
  } else {
    refusals_.fetch_add(1, std::memory_order_acq_rel);
  }
  return posted;
}

jsi::Value WorkletsEngine::runOnRuntimeSync(RuntimeContext& caller,
                                            uint32_t runtimeId,
                                            const jsi::Value& worklet,
                                            const jsi::Value& args) {
  jsi::Runtime& callerRuntime = *caller.runtime;
  std::shared_ptr<NativeSerializable> payload = resolveReference(caller, worklet);
  if (payload == nullptr && worklet.isObject()) {
    const jsi::Object obj = worklet.getObject(callerRuntime);
    if (obj.hasProperty(callerRuntime, "__workletHash")) {
      payload = mintWorklet(caller, obj, false);
    }
  }
  if (payload == nullptr) {
    throw jsi::JSError(callerRuntime, "runOnRuntimeSync: the worklet is not a serializable");
  }
  std::shared_ptr<const reanimated_core::Frame> argsFrame;
  if (args.isObject() && args.getObject(callerRuntime).isArray(callerRuntime)) {
    argsFrame = codec_.encode(caller, args);
  }
  if (caller.runtimeId == runtimeId) {
    return callSerializable(caller, payload, argsFrame);
  }
  if (runtimeId == kUiRuntimeId) {
    if (argsFrame == nullptr && resolveReference(caller, worklet) != nullptr) {
      return runOnUISync(caller, worklet);
    }
    if (ui_ == nullptr || !ui_->running()) {
      throw jsi::JSError(callerRuntime, "the UI runtime is not running");
    }
    const std::shared_ptr<WorkletsEngine> self = shared_from_this();
    const SyncOutcome uiOutcome = ui_->runSync([self, payload, argsFrame](jsi::Runtime& runtime,
                                                                          SyncOutcome& result) {
      RuntimeContext* context = self->contextOf(kUiRuntimeId);
      if (context == nullptr || context->runtime != &runtime) {
        result.error = "the UI runtime is gone";
        return;
      }
      const jsi::Value value = self->callSerializable(*context, payload, argsFrame);
      (void)runtime.drainMicrotasks();
      result.frame = self->codec_.encode(*context, value);
      result.ok = result.frame != nullptr;
      if (!result.ok) {
        result.error = "could not encode the result";
      }
    });
    if (!uiOutcome.ok || uiOutcome.frame == nullptr) {
      throw jsi::JSError(
          callerRuntime,
          uiOutcome.error.empty() ? std::string("runOnUISync failed") : uiOutcome.error);
    }
    bool decoded = false;
    jsi::Value uiValue = codec_.decode(caller, *uiOutcome.frame, decoded);
    if (!decoded) {
      throw jsi::JSError(callerRuntime, "could not decode the return value of runOnUISync");
    }
    return uiValue;
  }
  std::shared_ptr<WorkerRuntimeHost> host;
  {
    std::lock_guard<std::mutex> guard(workersMu_);
    for (const std::shared_ptr<WorkerEntry>& entry : workers_) {
      if (entry->runtimeId == runtimeId) {
        host = entry->host;
        break;
      }
    }
  }
  if (host == nullptr) {
    throw jsi::JSError(callerRuntime,
                       "runOnRuntimeSync: the Worklet Runtime " + std::to_string(runtimeId) +
                           " does not exist");
  }
  const std::shared_ptr<WorkletsEngine> self = shared_from_this();
  struct RnWorkerBlockGuard {
    std::atomic<uint32_t>& slot;
    uint32_t prev{0};
    bool active{false};
    RnWorkerBlockGuard(std::atomic<uint32_t>& s, uint32_t workerId, bool enable)
        : slot(s), active(enable) {
      if (active) {
        prev = slot.exchange(workerId, std::memory_order_acq_rel);
      }
    }
    ~RnWorkerBlockGuard() {
      if (active) {
        slot.store(prev, std::memory_order_release);
      }
    }
  } workerBlockGuard(rnBlockedInWorkerId_, runtimeId,
                     std::this_thread::get_id() == rnThreadId_);
  const SyncOutcome outcome =
      host->runSync([self, payload, runtimeId, argsFrame](jsi::Runtime& runtime,
                                                          SyncOutcome& result) {
        RuntimeContext* context = self->contextOf(runtimeId);
        if (context == nullptr || context->runtime != &runtime) {
          result.error = "the Worklet Runtime went away";
          return;
        }
        static thread_local uint32_t sWorkerSyncDepth = 0;
        struct DepthGuard {
          uint32_t& d;
          explicit DepthGuard(uint32_t& ref) : d(ref) { d += 1; }
          ~DepthGuard() { d -= 1; }
        } depthGuard(sWorkerSyncDepth);
        if (sWorkerSyncDepth == 1) {
          context->rootTaskId.fetch_add(1, std::memory_order_acq_rel);
        }
        const jsi::Value value = self->callSerializable(*context, payload, argsFrame);
        if (sWorkerSyncDepth == 1) {
          (void)runtime.drainMicrotasks();
        }
        result.frame = self->codec_.encode(*context, value);
        result.ok = result.frame != nullptr;
        if (!result.ok) {
          result.error = "could not encode the result";
        }
      });
  if (!outcome.ok) {
    throw jsi::JSError(callerRuntime,
                       "runOnRuntimeSync failed: " + (outcome.error.empty() ? "unknown" : outcome.error));
  }
  if (outcome.frame == nullptr) {
    return jsi::Value::undefined();
  }
  bool decoded = false;
  jsi::Value value = codec_.decode(caller, *outcome.frame, decoded);
  if (!decoded) {
    throw jsi::JSError(callerRuntime, "runOnRuntimeSync: could not decode the result");
  }
  return value;
}

// --- worker runtimes --------------------------------------------------------

uint32_t WorkletsEngine::createWorkerRuntime(RuntimeContext& caller,
                                             const std::string& name,
                                             const jsi::Value& initializer,
                                             bool enableEventLoop,
                                             bool enableLocking,
                                             bool abortable,
                                             bool enableNetworking) {
  jsi::Runtime& runtime = *caller.runtime;
  if (enableEventLoop && !enableLocking) {
    throw jsi::JSError(runtime,
                       "The Event Loop cannot be enabled on a runtime without locking.");
  }
  auto entry = std::make_shared<WorkerEntry>();
  entry->name = name.empty() ? std::string("worklet-runtime") : name;
  entry->initializer = resolveReference(caller, initializer);
  {
    std::lock_guard<std::mutex> guard(workersMu_);
    workers_.erase(
        std::remove_if(workers_.begin(), workers_.end(),
                       [](const std::shared_ptr<WorkerEntry>& existing) {
                         return existing == nullptr || existing->host == nullptr ||
                                !existing->host->alive();
                       }),
        workers_.end());
    if (workers_.size() >= kMaxWorkerRuntimes) {
      refusals_.fetch_add(1, std::memory_order_acq_rel);
      throw jsi::JSError(runtime, "Cannot create more than " +
                                      std::to_string(kMaxWorkerRuntimes) +
                                      " Worklet Runtimes.");
    }
    entry->runtimeId = nextWorkerRuntimeId_++;
    entry->host = std::make_shared<WorkerRuntimeHost>(entry->runtimeId, entry->name,
                                                      enableEventLoop, abortable, enableNetworking);
    // Published before the thread starts, so the worker's own onReady callback can
    // resolve its context through contextOf().
    workers_.push_back(entry);
  }

  const std::shared_ptr<WorkletsEngine> self = shared_from_this();
  const std::shared_ptr<NativeSerializable> initPayload = entry->initializer;
  std::weak_ptr<WorkletsEngine> weak = weak_from_this();
  std::string startError;
  const bool started = entry->host->start(
      [weak, initPayload](jsi::Runtime& workerRuntime) {
        const std::shared_ptr<WorkletsEngine> engine = weak.lock();
        if (engine == nullptr) {
          return;
        }
        engine->prepareWorkerRuntimeFromRuntime(workerRuntime, initPayload);
      },
      &startError);
  if (!started) {
    std::lock_guard<std::mutex> guard(workersMu_);
    workers_.erase(std::remove(workers_.begin(), workers_.end(), entry), workers_.end());
    refusals_.fetch_add(1, std::memory_order_acq_rel);
    throw jsi::JSError(runtime,
                       startError.empty() ? std::string("the Worklet Runtime could not be started")
                                          : startError);
  }
  (void)self;
  return entry->runtimeId;
}

void WorkletsEngine::prepareWorkerRuntimeFromRuntime(
    facebook::jsi::Runtime& runtime, const std::shared_ptr<NativeSerializable>& initializer) {
  // Called on the worker thread, inside its guarded runtime and before any queued
  // job, so the initializer runs exactly once and before user work.
  uint32_t runtimeId = 0;
  {
    std::lock_guard<std::mutex> guard(workersMu_);
    for (const std::shared_ptr<WorkerEntry>& entry : workers_) {
      if (entry->host != nullptr && entry->host->context().runtime == &runtime) {
        runtimeId = entry->runtimeId;
        break;
      }
    }
  }
  if (runtimeId == 0) {
    // The context is not published yet (the host sets it right before calling
    // this), so fall back to the context the runtime pointer belongs to.
    RuntimeContext* probe = contextOfRuntime(runtime);
    if (probe == nullptr) {
      android::logError("a worker runtime became ready without a context");
      return;
    }
    runtimeId = probe->runtimeId;
  }
  RuntimeContext* context = contextOf(runtimeId);
  if (context == nullptr) {
    return;
  }
  bool enableEventLoop = true;
  bool enableNetworking = true;
  {
    std::lock_guard<std::mutex> guard(workersMu_);
    for (const std::shared_ptr<WorkerEntry>& entry : workers_) {
      if (entry->runtimeId == runtimeId && entry->host != nullptr) {
        enableEventLoop = entry->host->enableEventLoop();
        enableNetworking = entry->host->enableNetworking();
        break;
      }
    }
  }
  installRuntimeGlobals(*context, false, enableEventLoop, enableNetworking);
  if (initializer != nullptr) {
    (void)callSerializable(*context, initializer, nullptr);
  }
}

RuntimeContext* WorkletsEngine::contextOfRuntime(facebook::jsi::Runtime& runtime) noexcept {
  if (rn_.runtime == &runtime) {
    return &rn_;
  }
  if (ui_ != nullptr && ui_->context().runtime == &runtime) {
    return &ui_->context();
  }
  std::lock_guard<std::mutex> guard(workersMu_);
  for (const std::shared_ptr<WorkerEntry>& entry : workers_) {
    if (entry->host != nullptr && entry->host->context().runtime == &runtime) {
      return &entry->host->context();
    }
  }
  return nullptr;
}

void WorkletsEngine::releaseWorkerRuntime(uint32_t runtimeId) {
  std::shared_ptr<WorkerEntry> target;
  {
    std::lock_guard<std::mutex> guard(workersMu_);
    for (auto it = workers_.begin(); it != workers_.end(); ++it) {
      if ((*it)->runtimeId == runtimeId) {
        target = std::move(*it);
        workers_.erase(it);
        break;
      }
    }
  }
  // `target` drops outside `workersMu_`, invoking `~WorkerRuntimeHost()` which
  // cleanly stops and joins the worker thread regardless of `abortable_`.
}

bool WorkletsEngine::abortWorkerRuntime(uint32_t runtimeId) {
  std::shared_ptr<WorkerEntry> target;
  {
    std::lock_guard<std::mutex> guard(workersMu_);
    for (const std::shared_ptr<WorkerEntry>& entry : workers_) {
      if (entry->runtimeId == runtimeId) {
        target = entry;
        break;
      }
    }
  }
  if (target == nullptr || target->host == nullptr) {
    return false;
  }
  // Do not erase `target` synchronously here: `target->host->abort()` signals
  // the worker to stop after its current job without blocking on `join()`, and
  // `createWorkerRuntime` / `releaseWorkerRuntime` reaps it once finished.
  return target->host->abort();
}

bool WorkletsEngine::isRuntimeAlive(uint32_t runtimeId) const {
  if (runtimeId == kRnRuntimeId) {
    return rn_.valid();
  }
  if (runtimeId == kUiRuntimeId) {
    return ui_ != nullptr && ui_->running();
  }
  std::lock_guard<std::mutex> guard(workersMu_);
  for (const std::shared_ptr<WorkerEntry>& entry : workers_) {
    if (entry->runtimeId == runtimeId && entry->host != nullptr) {
      return entry->host->alive();
    }
  }
  return false;
}



// --- holders, flags, diagnostics -------------------------------------------

jsi::Value WorkletsEngine::uiRuntimeHolder(RuntimeContext& context) {
  jsi::Runtime& runtime = *context.runtime;
  std::weak_ptr<WorkletsEngine> weak = weak_from_this();
  jsi::Object holder(runtime);
  holder.setProperty(runtime, "runtimeId", jsi::Value(static_cast<double>(kUiRuntimeId)));
  holder.setProperty(runtime, "kind", jsi::String::createFromAscii(runtime, "ui"));
  holder.setProperty(
      runtime, "requestAnimationFrame",
      jsi::Function::createFromHostFunction(
          runtime, jsi::PropNameID::forAscii(runtime, "requestAnimationFrame"), 1,
          [weak](jsi::Runtime& rt, const jsi::Value&, const jsi::Value* args, size_t count) {
            const std::shared_ptr<WorkletsEngine> engine = weak.lock();
            if (engine == nullptr || engine->ui_ == nullptr || count < 1) {
              return jsi::Value::undefined();
            }
            if (!args[0].isObject() || !args[0].getObject(rt).isFunction(rt)) {
              return jsi::Value::undefined();
            }
            auto callback = std::make_shared<jsi::Function>(args[0].getObject(rt).getFunction(rt));
            const bool posted = engine->ui_->postFrame([callback](jsi::Runtime& target) {
              (void)callback->call(target, 0, nullptr);
            });
            return jsi::Value(static_cast<double>(posted ? 1 : 0));
          }));
  return jsi::Value(std::move(holder));
}

jsi::Value WorkletsEngine::uiSchedulerHolder(RuntimeContext& context) {
  jsi::Runtime& runtime = *context.runtime;
  std::weak_ptr<WorkletsEngine> weak = weak_from_this();
  jsi::Object holder(runtime);
  holder.setProperty(runtime, "runtimeId", jsi::Value(static_cast<double>(kUiRuntimeId)));
  holder.setProperty(runtime, "kind",
                     jsi::String::createFromAscii(runtime, "scheduler"));
  holder.setProperty(
      runtime, "postJob",
      jsi::Function::createFromHostFunction(
          runtime, jsi::PropNameID::forAscii(runtime, "postJob"), 1,
          [weak](jsi::Runtime& rt, const jsi::Value&, const jsi::Value* args, size_t count) {
            const std::shared_ptr<WorkletsEngine> engine = weak.lock();
            if (engine == nullptr || count < 1 || !args[0].isObject() ||
                !args[0].getObject(rt).isFunction(rt)) {
              return jsi::Value::undefined();
            }
            auto callback = std::make_shared<jsi::Function>(args[0].getObject(rt).getFunction(rt));
            const bool posted = engine->postToRuntime(kUiRuntimeId, [callback](jsi::Runtime& target) {
              (void)callback->call(target, 0, nullptr);
            });
            return jsi::Value(static_cast<double>(posted ? 1 : 0));
          }));
  return jsi::Value(std::move(holder));
}

bool WorkletsEngine::staticFlag(const std::string& name) const {
  StaticFlag flag = StaticFlag::RuntimeTestFlag;
  if (!parseStaticFlag(name, flag)) {
    android::logWarn("getStaticFeatureFlag: unknown static flag '%s'", name.c_str());
    return false;
  }
  return staticFlags_[static_cast<uint8_t>(flag)];
}

bool WorkletsEngine::dynamicFlag(const std::string& name) const {
  if (name != kExampleDynamicFlag) {
    android::logWarn("getDynamicFeatureFlag: unknown dynamic flag '%s'", name.c_str());
    return false;
  }
  return dynamicExampleFlag_;
}

void WorkletsEngine::setDynamicFlag(const std::string& name, bool value) {
  if (name != kExampleDynamicFlag) {
    android::logWarn("setDynamicFeatureFlag: unknown dynamic flag '%s'", name.c_str());
    return;
  }
  dynamicExampleFlag_ = value;
}

bool WorkletsEngine::toggleSlowAnimations() {
  slowAnimations_ = !slowAnimations_;
  android::logInfo("slow animations on the UI runtime: %s",
                   slowAnimations_ ? "on" : "off");
  return slowAnimations_;
}

std::string WorkletsEngine::currentThreadId() const {
  return android::currentThreadName();
}

void WorkletsEngine::reportFatalError(RuntimeContext& context,
                                      const std::string& message,
                                      const std::string& stack,
                                      const std::string& name) {
  android::logError("fatal error on runtime %u (%s): %s\n%s", context.runtimeId, name.c_str(),
                    message.c_str(), stack.c_str());
  failedJobs_.fetch_add(1, std::memory_order_acq_rel);
}

void WorkletsEngine::storeUnpackerCode(
    const std::vector<std::pair<std::string, std::string>>& sources) {
  std::lock_guard<std::mutex> guard(unpackersMu_);
  unpackerSources_ = sources;
  android::logInfo("stored %zu unpacker sources", unpackerSources_.size());
}

void WorkletsEngine::storeUnpackerBytecode(size_t valueBytes,
                                           size_t synchronizableBytes,
                                           size_t customBytes,
                                           size_t shareableHostBytes,
                                           size_t shareableGuestBytes,
                                           size_t remoteFunctionBytes) {
  std::lock_guard<std::mutex> guard(unpackersMu_);
  unpackerBytecodeBytes_ = valueBytes + synchronizableBytes + customBytes + shareableHostBytes +
                           shareableGuestBytes + remoteFunctionBytes;
  android::logInfo("stored %zu bytes of unpacker bytecode", unpackerBytecodeBytes_);
}

// --- cross-runtime wait graph ----------------------------------------------

bool WorkletsEngine::beginWaitForUi() {
  std::lock_guard<std::mutex> guard(waitGraphMu_);
  const std::thread::id self = std::this_thread::get_id();
  if (self == uiThreadId_) {
    // Already on the UI thread: the call is inline, never a wait.
    return true;
  }
  if (uiWaitsRn_ != std::thread::id{} && self == rnThreadId_) {
    // The UI thread waits for this very thread: waiting back would hang both.
    return false;
  }
  rnWaitsUi_ = self;
  return true;
}

void WorkletsEngine::endWaitForUi() {
  std::lock_guard<std::mutex> guard(waitGraphMu_);
  rnWaitsUi_ = std::thread::id{};
}

bool WorkletsEngine::beginWaitForRn() {
  std::lock_guard<std::mutex> guard(waitGraphMu_);
  const std::thread::id self = std::this_thread::get_id();
  if (self == rnThreadId_) {
    return true;
  }
  if (rnWaitsUi_ != std::thread::id{} && self == uiThreadId_) {
    return false;
  }
  uiWaitsRn_ = self;
  return true;
}

void WorkletsEngine::endWaitForRn() {
  std::lock_guard<std::mutex> guard(waitGraphMu_);
  uiWaitsRn_ = std::thread::id{};
}

jsi::Value WorkletsEngine::decodePayloadFor(RuntimeContext& context,
                                            const reanimated_core::Frame& frame,
                                            bool& ok) {
  return codec_.decode(context, frame, ok);
}

}  // namespace rnw
