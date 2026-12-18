// Desktop Hermes/JSI Gate Runner for reanimated-rewrite (P1, P2, P3, P5, P7).
//
// Runs real Hermes runtimes wrapped by reanimated_core::GuardedRuntime and verifies:
//   1. desktop/native-access-during-sync: two threads (RN sync call + native UI
//      event) contend for one runtime; a DetectingRuntime proves zero overlaps,
//      and a two-runtime cross-acquire proves wait-for-graph deadlock detection
//      (a cycle throws instead of hanging).
//   2. desktop/bundle-mode-lifecycle: real BundleModeLoader driving a Hermes
//      bytecode bundle through PreparedJavaScript, with jobs queued before Ready,
//      a reload, and a destroy.
//   3. desktop/eager-prepared-fallback: eager prepareJavaScript +
//      evaluatePreparedJavaScript (never evaluateJavaScript per worklet).

#include <hermes/hermes.h>
#include <jsi/decorator.h>
#include <jsi/jsi.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

#include "reanimated_core/Assert.h"
#include "reanimated_core/CoreLimits.h"
#include "reanimated_core/Runtime/BundleModeLoader.h"
#include "reanimated_core/Runtime/JsiGuardedRuntime.h"
#include "reanimated_core/ThreadSafety.h"

namespace {

namespace jsi = facebook::jsi;
using namespace reanimated_core;
using namespace reanimated_core::sm;

// Concurrency-detecting JSI decorator (P3, P5): fails immediately if two threads
// enter the same Hermes runtime concurrently or if any core lock is held on JSI
// entry.
class DetectingRuntime final : public jsi::RuntimeDecorator<jsi::Runtime> {
 public:
  explicit DetectingRuntime(std::unique_ptr<jsi::Runtime> inner)
      : jsi::RuntimeDecorator<jsi::Runtime>(*inner), inner_(std::move(inner)) {}

  jsi::Value evaluateJavaScript(const std::shared_ptr<const jsi::Buffer>& buffer,
                                const std::string& sourceURL) override {
    EnterGuard guard(*this);
    return RuntimeDecorator::evaluateJavaScript(buffer, sourceURL);
  }

  std::shared_ptr<const jsi::PreparedJavaScript> prepareJavaScript(
      const std::shared_ptr<const jsi::Buffer>& buffer,
      std::string sourceURL) override {
    EnterGuard guard(*this);
    return RuntimeDecorator::prepareJavaScript(buffer, std::move(sourceURL));
  }

  jsi::Value evaluatePreparedJavaScript(
      const std::shared_ptr<const jsi::PreparedJavaScript>& js) override {
    EnterGuard guard(*this);
    return RuntimeDecorator::evaluatePreparedJavaScript(js);
  }

  jsi::Value call(const jsi::Function& fn,
                  const jsi::Value& jsThis,
                  const jsi::Value* args,
                  size_t count) override {
    EnterGuard guard(*this);
    return RuntimeDecorator::call(fn, jsThis, args, count);
  }

  jsi::Value getProperty(const jsi::Object& obj, const jsi::PropNameID& name) override {
    EnterGuard guard(*this);
    return RuntimeDecorator::getProperty(obj, name);
  }

  void setPropertyValue(const jsi::Object& obj, const jsi::PropNameID& name,
                        const jsi::Value& value) override {
    EnterGuard guard(*this);
    RuntimeDecorator::setPropertyValue(obj, name, value);
  }

  [[nodiscard]] uint64_t overlaps() const noexcept { return overlaps_.load(std::memory_order_acquire); }

 private:
  struct EnterGuard {
    explicit EnterGuard(DetectingRuntime& runtime) : rt_(runtime) {
      assertNoCoreLockHeldForJsi();
      const auto tid = std::this_thread::get_id();
      std::thread::id expected{};
      if (!rt_.activeThread_.compare_exchange_strong(expected, tid, std::memory_order_acq_rel)) {
        if (expected != tid) {
          rt_.overlaps_.fetch_add(1, std::memory_order_acq_rel);
          RW_ASSERT(false && "concurrent access to Hermes runtime detected");
        }
      }
      rt_.depth_ += 1;
    }

    ~EnterGuard() {
      RW_ASSERT(rt_.depth_ > 0);
      rt_.depth_ -= 1;
      if (rt_.depth_ == 0) {
        rt_.activeThread_.store(std::thread::id{}, std::memory_order_release);
      }
    }

    DetectingRuntime& rt_;
  };

  std::unique_ptr<jsi::Runtime> inner_;
  std::atomic<std::thread::id> activeThread_{};
  std::atomic<uint64_t> overlaps_{0};
  uint32_t depth_{0};
};

std::unique_ptr<DetectingRuntime> makeEagerHermesRuntime() {
  auto config = ::hermes::vm::RuntimeConfig::Builder()
                    .withCompilationMode(::hermes::vm::ForceEagerCompilation)
                    .build();
  return std::make_unique<DetectingRuntime>(facebook::hermes::makeHermesRuntime(config));
}

void sleepShort() {
  std::this_thread::sleep_for(std::chrono::microseconds(50));
}

// ---------------------------------------------------------------------------
// Gate 1: desktop/native-access-during-sync
// ---------------------------------------------------------------------------

// Waits (bounded) until some thread has armed a wait on the ownership graph.
bool spinUntilWaiting() {
  constexpr uint32_t kMaxSpins = 200000;
  for (uint32_t spin = 0; spin < kMaxSpins; ++spin) {
    if (OwnershipRegistry::shared().waitingThreads() > 0) {
      return true;
    }
    std::this_thread::yield();
    if (spin % 4096 == 0) {
      sleepShort();
    }
  }
  return false;
}

void gateNativeAccessDuringSync() {
  constexpr uint32_t kIterations = 200;

  auto detecting = makeEagerHermesRuntime();
  DetectingRuntime* detectingRaw = detecting.get();
  GuardedRuntime guarded(*detecting, RuntimeKind::UI);

  guarded.withRuntime([](jsi::Runtime& runtime) {
    runtime.evaluateJavaScript(std::make_shared<jsi::StringBuffer>(
                                   "globalThis.__bump = (x) => x + 1; globalThis.__value = 0;"),
                               "native-access-setup.js");
  });

  std::atomic<uint64_t> syncIterations{0};
  std::atomic<uint64_t> nativeIterations{0};
  std::atomic<bool> failed{false};

  // Thread 1: a synchronous RN call into the runtime.
  std::thread syncThread([&]() {
    for (uint32_t i = 0; i < kIterations; ++i) {
      try {
        guarded.withRuntime([&](jsi::Runtime& runtime) {
          auto bump = runtime.global().getPropertyAsFunction(runtime, "__bump");
          const jsi::Value next = bump.call(runtime, static_cast<double>(i));
          RW_ASSERT(next.isNumber());
          RW_ASSERT(next.asNumber() == static_cast<double>(i) + 1.0);
        });
        syncIterations.fetch_add(1, std::memory_order_acq_rel);
      } catch (const std::exception&) {
        failed.store(true, std::memory_order_release);
        return;
      }
      sleepShort();
    }
  });

  // Thread 2: a native UI event touching the same runtime.
  std::thread nativeThread([&]() {
    for (uint32_t i = 0; i < kIterations; ++i) {
      try {
        GuardedRuntime::Access access = guarded.acquire();
        jsi::Runtime& runtime = access.runtime();
        auto bump = runtime.global().getPropertyAsFunction(runtime, "__bump");
        const jsi::Value next = bump.call(runtime, static_cast<double>(i));
        RW_ASSERT(next.isNumber());
        nativeIterations.fetch_add(1, std::memory_order_acq_rel);
      } catch (const std::exception&) {
        failed.store(true, std::memory_order_release);
        return;
      }
      sleepShort();
    }
  });

  syncThread.join();
  nativeThread.join();

  RW_ASSERT(!failed.load(std::memory_order_acquire));
  RW_ASSERT(syncIterations.load() == kIterations);
  RW_ASSERT(nativeIterations.load() == kIterations);
  RW_ASSERT(detectingRaw->overlaps() == 0);
  RW_ASSERT(guarded.acquisitions() == 1ull + 2ull * kIterations);
  RW_ASSERT(guarded.depth() == 0);

  // Nested reentry on the owning thread must not deadlock.
  guarded.withRuntime([&](jsi::Runtime& runtime) {
    auto bump = runtime.global().getPropertyAsFunction(runtime, "__bump");
    RW_ASSERT(bump.call(runtime, 1.0).asNumber() == 2.0);
    guarded.withRuntime([&](jsi::Runtime& nested) {
      RW_ASSERT(&nested == &runtime);
      RW_ASSERT(bump.call(nested, 41.0).asNumber() == 42.0);
    });
  });

  guarded.markDestroyed();
  RW_ASSERT(guarded.state() == RuntimeLifecycleState::Destroyed);
  RW_ASSERT(detectingRaw->overlaps() == 0);
  std::printf("GATE PASS  desktop/native-access-during-sync (0 overlaps, %llu acquisitions)\n",
              static_cast<unsigned long long>(guarded.acquisitions()));
}

// Two runtimes, two threads, one cycle: the second waiter must fail fast.
void gateCrossRuntimeDeadlockDetection() {
  auto runtimeA = makeEagerHermesRuntime();
  auto runtimeB = makeEagerHermesRuntime();
  GuardedRuntime guardedA(*runtimeA, RuntimeKind::UI);
  GuardedRuntime guardedB(*runtimeB, RuntimeKind::UI);

  std::atomic<uint32_t> cyclesDetected{0};
  std::atomic<uint32_t> unexpected{0};
  std::atomic<bool> bHeld{false};

  std::thread threadA([&]() {
    GuardedRuntime::Access accessA = guardedA.acquire();
    // A must attempt B only while B holds it, so the wait (and the cycle) is real.
    while (!bHeld.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    try {
      // Blocks until B releases: A waiting on B closes no cycle yet.
      GuardedRuntime::Access accessB = guardedB.acquire();
      (void)accessB.runtime().global();
    } catch (const std::runtime_error&) {
      unexpected.fetch_add(1, std::memory_order_acq_rel);
    }
  });

  std::thread threadB([&]() {
    GuardedRuntime::Access accessB = guardedB.acquire();
    bHeld.store(true, std::memory_order_release);
    // Wait until thread A has armed its wait on B, so the cycle is real.
    RW_ASSERT(spinUntilWaiting());
    try {
      // A owns A and waits on B; B waiting on A would deadlock: must throw.
      GuardedRuntime::Access accessA = guardedA.acquire();
      unexpected.fetch_add(1, std::memory_order_acq_rel);
    } catch (const std::runtime_error&) {
      cyclesDetected.fetch_add(1, std::memory_order_acq_rel);
    }
    // Access to B is released here, waking A's waiter.
  });

  threadA.join();
  threadB.join();

  RW_ASSERT(cyclesDetected.load() == 1);
  RW_ASSERT(unexpected.load() == 0);
  RW_ASSERT(guardedA.deadlockDetections() == 1);
  RW_ASSERT(OwnershipRegistry::shared().waitingThreads() == 0);
  RW_ASSERT(runtimeA->overlaps() == 0);
  RW_ASSERT(runtimeB->overlaps() == 0);

  guardedA.markDestroyed();
  guardedB.markDestroyed();
  std::printf("GATE PASS  desktop/native-access-during-sync (wait-for cycle thrown, no hang)\n");
}

// ---------------------------------------------------------------------------
// Gate 2: desktop/bundle-mode-lifecycle
// ---------------------------------------------------------------------------

// Hermes bundle source: a precompiled worklet bundle in Bundle Mode shape.
class HermesBundleSource final : public BundleSource {
 public:
  explicit HermesBundleSource(std::string source) : source_(std::move(source)) {}

  std::shared_ptr<const BundlePayload> fetchBundle() override {
    assertNoCoreLockHeldForJsi();
    auto payload = std::make_shared<BundlePayload>();
    payload->bytes.assign(source_.begin(), source_.end());
    payload->sourceUrl = "worklets.bundle.js";
    fetchCount_ += 1;
    return payload;
  }

  [[nodiscard]] uint64_t fetchCount() const noexcept { return fetchCount_; }

 private:
  std::string source_;
  uint64_t fetchCount_{0};
};

// Installs the bundle through the guarded runtime: prepareJavaScript (eager) then
// evaluatePreparedJavaScript. Both run with no core lock held (P5).
class HermesBundleEvaluator final : public BundleEvaluator {
 public:
  explicit HermesBundleEvaluator(GuardedRuntime& guarded) : guarded_(guarded) {}

  bool installBundle(const BundlePayload& payload) override {
    if (payload.empty()) {
      return false;
    }
    GuardedRuntime::Access access = guarded_.acquire();
    jsi::Runtime& runtime = access.runtime();
    const std::string source(payload.bytes.begin(), payload.bytes.end());
    prepared_ = runtime.prepareJavaScript(std::make_shared<jsi::StringBuffer>(source),
                                          payload.sourceUrl);
    if (prepared_ == nullptr) {
      return false;
    }
    runtime.evaluatePreparedJavaScript(prepared_);
    installs_ += 1;
    return true;
  }

  void uninstallBundle() override {
    GuardedRuntime::Access access = guarded_.acquire();
    (void)access;
    prepared_.reset();
  }

  [[nodiscard]] uint64_t installs() const noexcept { return installs_; }

 private:
  GuardedRuntime& guarded_;
  std::shared_ptr<const jsi::PreparedJavaScript> prepared_;
  uint64_t installs_{0};
};

// A job queued before the bundle was Ready: calls a worklet entry point.
class HermesBundleJob final : public BundleJob {
 public:
  HermesBundleJob(GuardedRuntime& guarded, std::string functionKey, double argument,
                  double& result) noexcept
      : guarded_(guarded),
        functionKey_(std::move(functionKey)),
        argument_(argument),
        result_(result) {}

  void run() override {
    GuardedRuntime::Access access = guarded_.acquire();
    jsi::Runtime& runtime = access.runtime();
    jsi::Object bundle = runtime.global().getPropertyAsObject(runtime, "__WORKLET_BUNDLE__");
    jsi::Function fn = bundle.getPropertyAsFunction(runtime, functionKey_.c_str());
    const jsi::Value value = fn.call(runtime, argument_);
    RW_ASSERT(value.isNumber());
    result_ = value.asNumber();
  }

 private:
  GuardedRuntime& guarded_;
  std::string functionKey_;
  double argument_;
  double& result_;
};

void gateBundleModeLifecycle() {
  auto detecting = makeEagerHermesRuntime();
  DetectingRuntime* detectingRaw = detecting.get();
  GuardedRuntime guarded(*detecting, RuntimeKind::UI);
  HermesBundleEvaluator evaluator(guarded);
  HermesBundleSource sourceV1(R"JS(
    globalThis.__WORKLETS_BUNDLE_MODE__ = true;
    globalThis.__WORKLET_BUNDLE__ = {
      1001: (x) => x * 2 + 1,
      1002: (x) => x + 1
    };
  )JS");

  BundleModeLoader loader(16);
  RW_ASSERT(loader.state() == BundleModeState::Created);

  // Boot: Created -> LoadingBundle, then worklet jobs arrive before Ready.
  RW_ASSERT(loader.beginLoad());
  double first = 0.0;
  double second = 0.0;
  HermesBundleJob jobA(guarded, "1001", 20.0, first);
  HermesBundleJob jobB(guarded, "1002", 41.0, second);
  RW_ASSERT(loader.enqueueJob(jobA));
  RW_ASSERT(loader.enqueueJob(jobB));
  RW_ASSERT(loader.queuedJobs() == 2);
  // No job may run before Ready (TLA+ NoJobBeforeBundleReady).
  RW_ASSERT(loader.runQueuedJobs(4) == 0);
  RW_ASSERT(guarded.acquisitions() == 0);

  RW_ASSERT(loader.completeLoad(sourceV1, evaluator) == BundleLoadStatus::Loaded);
  RW_ASSERT(loader.ready());
  RW_ASSERT(evaluator.installs() == 1);
  RW_ASSERT(loader.runQueuedJobs(4) == 2);
  RW_ASSERT(first == 41.0);
  RW_ASSERT(second == 42.0);

  // Reload with a new bundle: the pre-ready queue is dropped, results change.
  HermesBundleSource sourceV2(R"JS(
    globalThis.__WORKLET_BUNDLE__ = {
      1001: (x) => x * 10,
      1002: (x) => x - 1
    };
  )JS");
  double staleResult = -1.0;
  HermesBundleJob staleJob(guarded, "1001", 1.0, staleResult);
  RW_ASSERT(loader.enqueueJob(staleJob));
  RW_ASSERT(loader.reload(sourceV2, evaluator) == BundleLoadStatus::Loaded);
  RW_ASSERT(loader.reloadCount() == 1);
  RW_ASSERT(loader.queuedJobs() == 0);
  RW_ASSERT(loader.droppedJobs() == 1);
  RW_ASSERT(staleResult == -1.0);

  double reloaded = 0.0;
  HermesBundleJob afterReload(guarded, "1001", 4.0, reloaded);
  RW_ASSERT(loader.enqueueJob(afterReload));
  RW_ASSERT(loader.runQueuedJobs(1) == 1);
  RW_ASSERT(reloaded == 40.0);

  // Destroy tears the loader and the runtime-side bundle down.
  RW_ASSERT(loader.abortAndDestroy(&evaluator));
  RW_ASSERT(loader.state() == BundleModeState::Destroyed);
  RW_ASSERT(evaluator.installs() == 2);
  RW_ASSERT(detectingRaw->overlaps() == 0);
  guarded.markDestroyed();
  RW_ASSERT(detectingRaw->overlaps() == 0);
  std::printf("GATE PASS  desktop/bundle-mode-lifecycle (Hermes prepared bundle, reload, destroy)\n");
}

// ---------------------------------------------------------------------------
// Gate 3: desktop/eager-prepared-fallback (non-bundle mode)
// ---------------------------------------------------------------------------

void gateEagerPreparedFallback() {
  auto detecting = makeEagerHermesRuntime();
  DetectingRuntime* detectingRaw = detecting.get();
  GuardedRuntime guarded(*detecting, RuntimeKind::UI);

  const std::string source = "(function(x, y) { return x * y; })";
  jsi::Value worklet;

  // Prepare eagerly outside any core lock, then evaluate the prepared module.
  guarded.withRuntime([&](jsi::Runtime& runtime) {
    auto prepared = runtime.prepareJavaScript(std::make_shared<jsi::StringBuffer>(source),
                                              "worklet-fallback.js");
    RW_ASSERT(prepared != nullptr);
    worklet = runtime.evaluatePreparedJavaScript(prepared);
  });

  double product = 0.0;
  guarded.withRuntime([&](jsi::Runtime& runtime) {
    RW_ASSERT(worklet.isObject());
    jsi::Function fn = worklet.asObject(runtime).asFunction(runtime);
    const jsi::Value out = fn.call(runtime, 6.0, 7.0);
    RW_ASSERT(out.isNumber());
    product = out.asNumber();
  });
  RW_ASSERT(product == 42.0);
  RW_ASSERT(detectingRaw->overlaps() == 0);

  guarded.markDestroyed();
  std::printf("GATE PASS  desktop/eager-prepared-fallback (Hermes prepareJavaScript)\n");
}

} // namespace

int main() {
  gateNativeAccessDuringSync();
  gateCrossRuntimeDeadlockDetection();
  gateBundleModeLifecycle();
  gateEagerPreparedFallback();
  std::printf("ALL DESKTOP HERMES GATES PASSED\n");
  return 0;
}
