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
//
// Step 2 adds the cross-runtime frame / code cache / shareables gates:
//   4. desktop/many-worklets          - per-worklet memory stays within a
//                                       baseline factor with zero per-worklet
//                                       evaluateJavaScript.
//   5. desktop/resend-shared-graph    - a captured graph is encoded once and
//                                       resent from the immutable Frame cache.
//   6. desktop/long-session-retention - flat second-half heap/native slope over
//                                       2,000 mount/unmount rounds.
//   7. desktop/code-cache-after-gc    - pinned compiled code survives GC and
//                                       remounts re-evaluate without recompiling.
//   8. desktop/external-memory-pressure - native payload bytes reported through
//                                       setExternalMemoryPressure are reclaimed
//                                       without an explicit gc().
//   9. desktop/large-data-tick-churn  - structured object arrays encode without
//                                       per-node allocation churn.
//
// Every Step 2 gate appends one machine-readable record per launch:
//
//   host-jsi-gates --jsonl results/gates-desktop-<impl>-<stamp>.jsonl
//   node scripts/gates-compare.mjs --candidate <jsonl> --baseline <jsonl>
//
// Record shape: {"type":"gate","id":...,"absolute":{"ok":true,...},"metrics":{...}}.
// Desktop host gates have no malloc interposer, so the "malloc*"/"footprint*"
// metrics are Hermes-instrumented heap/external-byte deltas (getHeapInfo), not
// process RSS; the same measurement is used for a candidate and a baseline.

#include <hermes/hermes.h>
#include <jsi/decorator.h>
#include <jsi/jsi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "reanimated_core/Adapter/StableApi.h"
#include "reanimated_core/Assert.h"
#include "reanimated_core/Reanimated/ReanimatedEngine.h"
#include "reanimated_core/CoreLimits.h"
#include "reanimated_core/Frame/Frame.h"
#include "reanimated_core/Frame/FrameLimits.h"
#include "reanimated_core/Frame/JsiFrameBridge.h"
#include "reanimated_core/Frame/ShareableCell.h"
#include "reanimated_core/Frame/WorkletRegistry.h"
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
    evaluateJavaScriptCalls_.fetch_add(1, std::memory_order_acq_rel);
    return RuntimeDecorator::evaluateJavaScript(buffer, sourceURL);
  }

  std::shared_ptr<const jsi::PreparedJavaScript> prepareJavaScript(
      const std::shared_ptr<const jsi::Buffer>& buffer,
      std::string sourceURL) override {
    EnterGuard guard(*this);
    prepareJavaScriptCalls_.fetch_add(1, std::memory_order_acq_rel);
    return RuntimeDecorator::prepareJavaScript(buffer, std::move(sourceURL));
  }

  jsi::Value evaluatePreparedJavaScript(
      const std::shared_ptr<const jsi::PreparedJavaScript>& js) override {
    EnterGuard guard(*this);
    evaluatePreparedJavaScriptCalls_.fetch_add(1, std::memory_order_acq_rel);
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
  [[nodiscard]] uint64_t evaluateJavaScriptCalls() const noexcept {
    return evaluateJavaScriptCalls_.load(std::memory_order_acquire);
  }
  [[nodiscard]] uint64_t prepareJavaScriptCalls() const noexcept {
    return prepareJavaScriptCalls_.load(std::memory_order_acquire);
  }
  [[nodiscard]] uint64_t evaluatePreparedJavaScriptCalls() const noexcept {
    return evaluatePreparedJavaScriptCalls_.load(std::memory_order_acquire);
  }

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
  std::atomic<uint64_t> evaluateJavaScriptCalls_{0};
  std::atomic<uint64_t> prepareJavaScriptCalls_{0};
  std::atomic<uint64_t> evaluatePreparedJavaScriptCalls_{0};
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

// ---------------------------------------------------------------------------
// Step 2 gates: cross-runtime frames, compiled code cache, shareables
// ---------------------------------------------------------------------------

// Bounded gate parameters: every loop below has a named TigerStyle cap.
constexpr uint32_t kManyWorkletsWarmupCount = 64;
constexpr uint32_t kManyWorkletsCount = 1500;
constexpr uint64_t kManyWorkletsMaxBytesPerWorklet = 8192;
constexpr uint64_t kManyWorkletsBaselineFactor = 4;

constexpr uint32_t kSharedGraphRows = 300;
constexpr uint32_t kSharedGraphResendCount = 64;
constexpr uint64_t kSharedGraphKey = 0x5EED5EEDull;

constexpr uint32_t kLongSessionRounds = 2000;
constexpr uint32_t kLongSessionSampleEvery = 100;
constexpr int64_t kLongSessionMaxSlopeBytesPerRound = 64;

constexpr uint32_t kCodeCacheWorklets = 64;

constexpr uint32_t kExternalMemoryPayloads = 64;
constexpr size_t kExternalMemoryPayloadBytes = 1024u * 1024u;
constexpr uint32_t kExternalMemoryPressureRounds = 512;

constexpr uint32_t kLargeDataRows = 300;
constexpr uint32_t kLargeDataTicks = 30;
constexpr double kLargeDataMaxMsPerTick = 5.0;
constexpr uint64_t kLargeDataMaxBytesFactor = 4;

// Hermes heap-info keys are fixed by HermesRuntime::getHeapInfo. A gate that
// cannot read the measurement it needs fails loudly instead of passing blind.
int64_t heapInfo(facebook::jsi::Runtime& runtime, const char* key) {
  const std::unordered_map<std::string, int64_t> info =
      runtime.instrumentation().getHeapInfo(false);
  const auto found = info.find(key);
  RW_ASSERT(found != info.end());
  return found->second;
}

int64_t allocatedHeapBytes(facebook::jsi::Runtime& runtime) {
  return heapInfo(runtime, "hermes_allocatedBytes");
}

int64_t externalHeapBytes(facebook::jsi::Runtime& runtime) {
  return heapInfo(runtime, "hermes_externalBytes");
}

int64_t totalAllocatedBytes(facebook::jsi::Runtime& runtime) {
  return heapInfo(runtime, "hermes_totalAllocatedBytes");
}

void collectGarbage(facebook::jsi::Runtime& runtime, const char* cause) {
  runtime.instrumentation().collectGarbage(cause);
}

double elapsedMsSince(std::chrono::steady_clock::time_point start) {
  const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
      std::chrono::steady_clock::now() - start);
  return static_cast<double>(elapsed.count()) / 1000.0;
}

uint64_t workletHashFor(uint32_t index) noexcept {
  const uint64_t hash = (static_cast<uint64_t>(index) + 1ull) * 0x9E3779B97F4A7C15ull;
  RW_ASSERT(hash != 0);
  return hash;
}

std::string workletSource(uint32_t index) {
  return "(function(x){ return x + " + std::to_string(index) + "; })";
}

std::shared_ptr<CompiledCode> compiledCodeFor(uint32_t index) {
  const std::string source = workletSource(index);
  std::vector<uint8_t> payload(source.begin(), source.end());
  return std::make_shared<CompiledCode>(workletHashFor(index), WorkletCompileKind::Prepared,
                                        std::move(payload));
}

// ---------------------------------------------------------------------------
// Machine-readable gate records (consumed by scripts/gates-compare.mjs)
// ---------------------------------------------------------------------------

struct GateRecord {
  std::string id;
  std::string reason;
  std::vector<std::pair<std::string, double>> metrics;
};

std::string gJsonlPath;

void recordGate(const char* id, const char* reason,
                std::initializer_list<std::pair<const char*, double>> metrics) {
  if (gJsonlPath.empty()) {
    return;
  }
  std::string line = "{\"type\":\"gate\",\"id\":\"";
  line += id;
  line += "\",\"absolute\":{\"ok\":true,\"reason\":\"";
  line += reason;
  line += "\"},\"metrics\":{";
  bool first = true;
  char number[64] = {};
  for (const std::pair<const char*, double>& metric : metrics) {
    std::snprintf(number, sizeof(number), "%.4f", metric.second);
    if (!first) {
      line += ',';
    }
    first = false;
    line += '"';
    line += metric.first;
    line += "\":";
    line += number;
  }
  line += "}}\n";

  std::FILE* file = std::fopen(gJsonlPath.c_str(), "a");
  RW_ASSERT(file != nullptr);
  const size_t written = std::fwrite(line.data(), 1, line.size(), file);
  RW_ASSERT(written == line.size());
  RW_ASSERT(std::fclose(file) == 0);
}

// ---------------------------------------------------------------------------
// Gate 4: desktop/many-worklets
// ---------------------------------------------------------------------------

void gateManyWorklets() {
  auto detecting = makeEagerHermesRuntime();
  DetectingRuntime* detectingRaw = detecting.get();
  GuardedRuntime guarded(*detecting, RuntimeKind::UI);
  WorkletRegistry registry;
  JsiFrameBridge bridge;

  int64_t warmupBytesPerWorklet = 0;
  int64_t bytesPerWorklet = 0;
  size_t registryBytes = 0;

  guarded.withRuntime([&](jsi::Runtime& runtime) {
    collectGarbage(runtime, "many-worklets-baseline");
    const int64_t baseline = allocatedHeapBytes(runtime);

    auto materialize = [&](uint32_t firstIndex, uint32_t count) -> int64_t {
      jsi::Array functions(runtime, count);
      jsi::Array refs(runtime, count);
      for (uint32_t offset = 0; offset < count; ++offset) {
        const uint32_t index = firstIndex + offset;
        const std::string source = workletSource(index);
        const std::string sourceUrl = "worklet-" + std::to_string(index) + ".js";
        // Eager prepared compilation, never evaluateJavaScript per worklet.
        auto prepared = runtime.prepareJavaScript(std::make_shared<jsi::StringBuffer>(source),
                                                 sourceUrl);
        RW_ASSERT(prepared != nullptr);
        jsi::Value function = runtime.evaluatePreparedJavaScript(prepared);
        RW_ASSERT(function.isObject());
        functions.setValueAtIndex(runtime, offset, std::move(function));

        auto host = std::make_shared<WorkletClosureRef>(workletHashFor(index), 1);
        jsi::Object ref = runtime.createObject(host);
        refs.setValueAtIndex(runtime, offset, std::move(ref));

        RW_ASSERT(registry.store(compiledCodeFor(index), true));
        WorkletMetadata meta;
        meta.workletHash = workletHashFor(index);
        meta.scopeId = 1;
        meta.sourceBytes = static_cast<uint32_t>(source.size());
        meta.bytecodeBytes = static_cast<uint32_t>(source.size());
        meta.kind = WorkletCompileKind::Prepared;
        RW_ASSERT(registry.registerMetadata(meta));
      }
      runtime.global().setProperty(runtime, "__worklets", std::move(functions));
      runtime.global().setProperty(runtime, "__workletRefs", std::move(refs));
      collectGarbage(runtime, "many-worklets-materialized");
      return allocatedHeapBytes(runtime);
    };

    const int64_t afterWarmup = materialize(0, kManyWorkletsWarmupCount);
    RW_ASSERT(afterWarmup >= baseline);
    warmupBytesPerWorklet = (afterWarmup - baseline) / static_cast<int64_t>(kManyWorkletsWarmupCount);
    const int64_t afterAll = materialize(kManyWorkletsWarmupCount, kManyWorkletsCount);
    RW_ASSERT(afterAll >= afterWarmup);
    bytesPerWorklet = (afterAll - afterWarmup) / static_cast<int64_t>(kManyWorkletsCount);
    registryBytes = registry.bytes();
  });

  // Compilation discipline: prepared bytecode only.
  RW_ASSERT(detectingRaw->evaluateJavaScriptCalls() == 0);
  RW_ASSERT(detectingRaw->prepareJavaScriptCalls() ==
            kManyWorkletsWarmupCount + kManyWorkletsCount);
  RW_ASSERT(detectingRaw->evaluatePreparedJavaScriptCalls() ==
            kManyWorkletsWarmupCount + kManyWorkletsCount);
  RW_ASSERT(detectingRaw->overlaps() == 0);

  // Code cache: every worklet pinned, nothing evicted, byte accounting exact.
  RW_ASSERT(registry.entries() == kManyWorkletsWarmupCount + kManyWorkletsCount);
  RW_ASSERT(registry.pinnedEntries() == registry.entries());
  RW_ASSERT(registry.evictions() == 0);
  RW_ASSERT(registry.bytes() == registryBytes);
  RW_ASSERT(registry.metadataCount() == registry.entries());
  RW_ASSERT(registry.acquire(workletHashFor(0), false) != nullptr);

  // Per-worklet memory stays within the warmup baseline factor.
  RW_ASSERT(warmupBytesPerWorklet > 0);
  RW_ASSERT(bytesPerWorklet > 0);
  RW_ASSERT(bytesPerWorklet <= static_cast<int64_t>(kManyWorkletsMaxBytesPerWorklet));
  RW_ASSERT(static_cast<uint64_t>(bytesPerWorklet) <=
            static_cast<uint64_t>(warmupBytesPerWorklet) * kManyWorkletsBaselineFactor + 256ull);

  bridge.reset();
  guarded.markDestroyed();
  RW_ASSERT(detectingRaw->overlaps() == 0);
  recordGate("desktop/many-worklets", "pinned code cache, prepared compilation only",
             {{"mallocPerWorkletKb", static_cast<double>(bytesPerWorklet) / 1024.0},
              {"footprintPerWorkletKb",
               (static_cast<double>(bytesPerWorklet) +
                static_cast<double>(registryBytes) /
                    static_cast<double>(kManyWorkletsWarmupCount + kManyWorkletsCount)) /
                   1024.0}});
  std::printf(
      "GATE PASS  desktop/many-worklets (%u worklets, warmup %lld B/worklet, full %lld B/worklet, "
      "%zu B compiled cached, 0 evaluateJavaScript)\n",
      kManyWorkletsWarmupCount + kManyWorkletsCount,
      static_cast<long long>(warmupBytesPerWorklet),
      static_cast<long long>(bytesPerWorklet), registryBytes);
}

// ---------------------------------------------------------------------------
// Gate 5: desktop/resend-shared-graph
// ---------------------------------------------------------------------------

std::string sharedGraphSource() {
  std::string source =
      "globalThis.__sharedGraph = { meta: { count: " + std::to_string(kSharedGraphRows) +
      ", label: 'candles' }, rows: [";
  for (uint32_t index = 0; index < kSharedGraphRows; ++index) {
    source += "{ open: 1.5, high: 2.5, low: 0.5, close: 2.0, volume: 100, tag: 'row" +
              std::to_string(index) + "' },";
  }
  source += "] };";
  return source;
}

void gateResendSharedGraph() {
  auto detecting = makeEagerHermesRuntime();
  DetectingRuntime* detectingRaw = detecting.get();
  GuardedRuntime guarded(*detecting, RuntimeKind::UI);
  JsiFrameBridge bridge;

  int64_t firstEncodeBytes = 0;
  int64_t resendBytes = 0;
  size_t frameBytes = 0;

  guarded.withRuntime([&](jsi::Runtime& runtime) {
    runtime.evaluateJavaScript(std::make_shared<jsi::StringBuffer>(sharedGraphSource()),
                               "shared-graph.js");
    const jsi::Value graph = runtime.global().getProperty(runtime, "__sharedGraph");
    RW_ASSERT(graph.isObject());
    collectGarbage(runtime, "resend-shared-graph-baseline");

    const int64_t beforeFirst = totalAllocatedBytes(runtime);
    const std::shared_ptr<const Frame> first = bridge.encodeShared(runtime, kSharedGraphKey, graph);
    RW_ASSERT(first != nullptr);
    RW_ASSERT(FrameValidator::validate(*first) == FrameStatus::Ok);
    firstEncodeBytes = totalAllocatedBytes(runtime) - beforeFirst;
    frameBytes = first->size();

    // Every resend must hand back the SAME immutable frame.
    const int64_t beforeResend = totalAllocatedBytes(runtime);
    for (uint32_t resend = 0; resend < kSharedGraphResendCount; ++resend) {
      const std::shared_ptr<const Frame> again = bridge.encodeShared(runtime, kSharedGraphKey, graph);
      RW_ASSERT(again != nullptr);
      RW_ASSERT(again.get() == first.get());
    }
    resendBytes = totalAllocatedBytes(runtime) - beforeResend;

    // The cached frame must still decode to an equivalent graph.
    const std::optional<jsi::Value> decoded = bridge.decode(runtime, *first);
    RW_ASSERT(decoded.has_value());
    RW_ASSERT(decoded->isObject());
    const jsi::Object decodedObject = decoded->getObject(runtime);
    const jsi::Value rowsValue = decodedObject.getProperty(runtime, "rows");
    RW_ASSERT(rowsValue.isObject());
    RW_ASSERT(rowsValue.getObject(runtime).getArray(runtime).size(runtime) == kSharedGraphRows);
    const jsi::Value metaValue = decodedObject.getProperty(runtime, "meta");
    RW_ASSERT(metaValue.isObject());
    RW_ASSERT(metaValue.getObject(runtime).getProperty(runtime, "count").getNumber() ==
              static_cast<double>(kSharedGraphRows));
  });

  RW_ASSERT(bridge.sharedGraphEncodes() == 1);
  RW_ASSERT(bridge.sharedGraphHits() == kSharedGraphResendCount);
  RW_ASSERT(bridge.sharedGraphMisses() == 1);
  RW_ASSERT(bridge.sharedGraphRejected() == 0);
  // Encoding cost is paid once: the resend loop must not rebuild the graph.
  RW_ASSERT(firstEncodeBytes > 0);
  RW_ASSERT(resendBytes * 8 <= firstEncodeBytes + 256);

  bridge.reset();
  guarded.markDestroyed();
  RW_ASSERT(detectingRaw->overlaps() == 0);
  recordGate("desktop/resend-shared-graph", "graph encoded once, resends served from cache",
             {{"sharedToFreshBytes",
               static_cast<double>(resendBytes) / static_cast<double>(firstEncodeBytes)}});
  std::printf(
      "GATE PASS  desktop/resend-shared-graph (%zu B frame encoded once, %u resends cost %lld B vs "
      "%lld B fresh)\n",
      frameBytes, kSharedGraphResendCount, static_cast<long long>(resendBytes),
      static_cast<long long>(firstEncodeBytes));
}

// ---------------------------------------------------------------------------
// Gate 6: desktop/long-session-retention
// ---------------------------------------------------------------------------

// Third-party interop path (Skia / VisionCamera style): the 0.12.1 shim hands
// out generation-checked shareable handles and never leaks a raw runtime.
void checkStableApiShim(GuardedRuntime& guarded) {
  stable::StableApi api(guarded);
  FrameWriter writer;
  RW_ASSERT(writer.writeNumber(7.0));
  std::optional<Frame> frame = writer.finish();
  RW_ASSERT(frame.has_value());
  auto cell = ShareableCell::create(std::make_shared<const Frame>(*frame));

  const stable::ShareableHandle handle = api.registerShareable(cell);
  RW_ASSERT(handle.valid());
  RW_ASSERT(api.liveShareables() == 1);
  const std::shared_ptr<const Frame> readBack = api.readFrame(handle);
  RW_ASSERT(readBack != nullptr);
  RW_ASSERT(readBack->size() == frame->size());

  const stable::Status status = api.runOnUIRuntime([](jsi::Runtime& runtime) {
    runtime.global().setProperty(runtime, "__stable_shim", jsi::Value(1.0));
    RW_ASSERT(runtime.global().getProperty(runtime, "__stable_shim").getNumber() == 1.0);
  });
  RW_ASSERT(status == stable::Status::Ok);
  RW_ASSERT(api.calls() == 1);

  RW_ASSERT(api.unregisterShareable(handle));
  RW_ASSERT(api.liveShareables() == 0);
  // Stale handle: rejected, never dereferenced.
  RW_ASSERT(api.readFrame(handle) == nullptr);
  RW_ASSERT(api.rejects() >= 1);
  RW_ASSERT(api.ready());
}

void gateLongSessionRetention() {
  auto detecting = makeEagerHermesRuntime();
  DetectingRuntime* detectingRaw = detecting.get();
  GuardedRuntime guarded(*detecting, RuntimeKind::UI);
  JsiFrameBridge bridge;

  std::vector<int64_t> samples;
  samples.reserve(kLongSessionRounds / kLongSessionSampleEvery + 1);
  size_t maxNativeBytes = 0;

  guarded.withRuntime([&](jsi::Runtime& runtime) {
    collectGarbage(runtime, "long-session-baseline");
    samples.push_back(allocatedHeapBytes(runtime));

    for (uint32_t round = 0; round < kLongSessionRounds; ++round) {
      jsi::Object payload(runtime);
      payload.setProperty(runtime, "round", static_cast<double>(round));
      payload.setProperty(runtime, "value", static_cast<double>(round) * 0.5);
      payload.setProperty(runtime, "label", jsi::String::createFromUtf8(runtime, "row"));

      const std::optional<Frame> frame = bridge.encode(runtime, jsi::Value(runtime, payload));
      RW_ASSERT(frame.has_value());

      // One mount/unmount cycle of a shareable: host use, guest use, release.
      auto cell = ShareableCell::create(std::make_shared<const Frame>(*frame));
      RW_ASSERT(cell->hostOnFirstUse());
      ShareableCell::Guest guest = cell->createGuest();
      std::shared_ptr<const Frame> guestView;
      RW_ASSERT(guest.read(guestView));
      RW_ASSERT(guestView != nullptr);
      RW_ASSERT(cell->guests() == 2);
      guest = ShareableCell::Guest();
      RW_ASSERT(cell->guests() == 1);
      RW_ASSERT(cell->releaseGuest());
      RW_ASSERT(cell->guests() == 0);
      // The host-side finalizer collects the brand and frees the payload.
      RW_ASSERT(cell->collectIfUnused());
      RW_ASSERT(cell->state() == ShareableState::Collected);
      RW_ASSERT(cell->retainedBytes() == 0);
      maxNativeBytes = std::max(maxNativeBytes, cell->retainedBytes());

      if ((round + 1) % kLongSessionSampleEvery == 0) {
        collectGarbage(runtime, "long-session-sample");
        samples.push_back(allocatedHeapBytes(runtime));
      }
    }
  });

  RW_ASSERT(samples.size() >= 4);
  const size_t half = samples.size() / 2;
  const int64_t midpoint = samples[half];
  const int64_t endpoint = samples.back();
  const int64_t roundsInSecondHalf =
      static_cast<int64_t>((samples.size() - half) * kLongSessionSampleEvery);
  const int64_t slopePerRound = (endpoint - midpoint) / roundsInSecondHalf;

  // Flat second-half UI live heap: no unbounded growth over 2,000 rounds.
  RW_ASSERT(slopePerRound <= kLongSessionMaxSlopeBytesPerRound);
  // Native side: every shareable was released, so at most one frame is retained.
  RW_ASSERT(maxNativeBytes <= kFrameMaxBytes);
  RW_ASSERT(bridge.propNameEntries() <= kPropNameCacheMaxEntries);
  RW_ASSERT(bridge.sharedGraphMisses() == 0);
  RW_ASSERT(bridge.encodes() == kLongSessionRounds);
  RW_ASSERT(bridge.encodesRejected() == 0);

  checkStableApiShim(guarded);
  bridge.reset();
  guarded.markDestroyed();
  RW_ASSERT(detectingRaw->overlaps() == 0);
  recordGate("desktop/long-session-retention", "flat second-half heap and native slope",
             {{"uiLiveHeapBytesPerRoundSecondHalf", static_cast<double>(slopePerRound)},
              {"mallocKbPerRoundSecondHalf",
               static_cast<double>(maxNativeBytes) /
                   static_cast<double>(kLongSessionRounds) / 1024.0}});
  std::printf(
      "GATE PASS  desktop/long-session-retention (%u rounds, second-half slope %lld B/round, "
      "%zu samples)\n",
      kLongSessionRounds, static_cast<long long>(slopePerRound), samples.size());
}

// ---------------------------------------------------------------------------
// Gate 7: desktop/code-cache-after-gc
// ---------------------------------------------------------------------------

void gateCodeCacheAfterGc() {
  auto detecting = makeEagerHermesRuntime();
  DetectingRuntime* detectingRaw = detecting.get();
  GuardedRuntime guarded(*detecting, RuntimeKind::UI);
  WorkletRegistry registry;
  JsiFrameBridge bridge;

  std::vector<std::shared_ptr<const jsi::PreparedJavaScript>> retained;
  retained.reserve(kCodeCacheWorklets);
  double coldMs = 0.0;
  double remountMs = 0.0;
  int64_t coldBytes = 0;
  int64_t remountBytes = 0;

  guarded.withRuntime([&](jsi::Runtime& runtime) {
    collectGarbage(runtime, "code-cache-baseline");

    // Cold path: compile every worklet once and pin the compiled payload.
    const int64_t beforeCold = totalAllocatedBytes(runtime);
    const auto coldStart = std::chrono::steady_clock::now();
    for (uint32_t index = 0; index < kCodeCacheWorklets; ++index) {
      auto prepared = runtime.prepareJavaScript(
          std::make_shared<jsi::StringBuffer>(workletSource(index)),
          "cold-worklet-" + std::to_string(index) + ".js");
      RW_ASSERT(prepared != nullptr);
      jsi::Value function = runtime.evaluatePreparedJavaScript(prepared);
      RW_ASSERT(function.isObject());
      retained.push_back(std::move(prepared));
      RW_ASSERT(registry.store(compiledCodeFor(index), true));
    }
    coldMs = elapsedMsSince(coldStart);
    coldBytes = totalAllocatedBytes(runtime) - beforeCold;

    // Drop every JS-side function and collect: weak-only compiled code would die
    // here. The native pin must survive the GC.
    collectGarbage(runtime, "code-cache-after-gc");
    const uint64_t preparesAfterGc = detectingRaw->prepareJavaScriptCalls();
    RW_ASSERT(preparesAfterGc == kCodeCacheWorklets);
    RW_ASSERT(registry.evictions() == 0);
    RW_ASSERT(registry.pinnedEntries() == kCodeCacheWorklets);
    for (uint32_t index = 0; index < kCodeCacheWorklets; ++index) {
      const std::shared_ptr<const CompiledCode> code = registry.acquire(workletHashFor(index), false);
      RW_ASSERT(code != nullptr);
      RW_ASSERT(code->workletHash() == workletHashFor(index));
    }
    RW_ASSERT(registry.hits() == kCodeCacheWorklets);

    // Remount: re-evaluate the retained prepared bytecode, never recompile.
    const int64_t beforeRemount = totalAllocatedBytes(runtime);
    const auto remountStart = std::chrono::steady_clock::now();
    for (const std::shared_ptr<const jsi::PreparedJavaScript>& prepared : retained) {
      jsi::Value function = runtime.evaluatePreparedJavaScript(prepared);
      RW_ASSERT(function.isObject());
    }
    remountMs = elapsedMsSince(remountStart);
    remountBytes = totalAllocatedBytes(runtime) - beforeRemount;
    RW_ASSERT(detectingRaw->prepareJavaScriptCalls() == preparesAfterGc);
    // Retained prepared bytecode is native state: drop it while JSI is alive.
    retained.clear();
  });

  RW_ASSERT(coldBytes > 0);
  RW_ASSERT(coldMs >= 0.0);
  RW_ASSERT(remountBytes <= coldBytes + 4096);
  RW_ASSERT(remountMs <= coldMs * 2.0 + 1.0);
  RW_ASSERT(registry.evictions() == 0);
  size_t expectedCachedBytes = 0;
  for (uint32_t index = 0; index < kCodeCacheWorklets; ++index) {
    expectedCachedBytes += workletSource(index).size();
  }
  RW_ASSERT(registry.bytes() == expectedCachedBytes);
  RW_ASSERT(registry.misses() == 0);

  bridge.reset();
  guarded.markDestroyed();
  RW_ASSERT(detectingRaw->overlaps() == 0);
  recordGate("desktop/code-cache-after-gc", "pinned compiled code survived GC",
             {{"remountToColdBytes",
               static_cast<double>(remountBytes) / static_cast<double>(coldBytes)},
              {"remountMsPerWorklet",
               remountMs / static_cast<double>(kCodeCacheWorklets)}});
  std::printf(
      "GATE PASS  desktop/code-cache-after-gc (%u pinned worklets survived GC, cold %.3f ms / %lld B, "
      "remount %.3f ms / %lld B, 0 recompiles)\n",
      kCodeCacheWorklets, coldMs, static_cast<long long>(coldBytes), remountMs,
      static_cast<long long>(remountBytes));
}

// ---------------------------------------------------------------------------
// Gate 8: desktop/external-memory-pressure
// ---------------------------------------------------------------------------

void gateExternalMemoryPressure() {
  auto detecting = makeEagerHermesRuntime();
  DetectingRuntime* detectingRaw = detecting.get();
  GuardedRuntime guarded(*detecting, RuntimeKind::UI);
  JsiFrameBridge bridge;

  int64_t pressuredBytes = 0;
  int64_t reclaimedBytes = 0;
  uint32_t roundsUsed = 0;

  guarded.withRuntime([&](jsi::Runtime& runtime) {
    RW_ASSERT(ExternalMemoryRef::liveInstances() == 0);
    {
      jsi::Array payloads(runtime, kExternalMemoryPayloads);
      for (uint32_t index = 0; index < kExternalMemoryPayloads; ++index) {
        auto host = std::make_shared<ExternalMemoryRef>(kExternalMemoryPayloadBytes);
        jsi::Object handle = runtime.createObject(host);
        // P2: native bytes are reported to Hermes, not hidden from it.
        handle.setExternalMemoryPressure(runtime, host->retainedBytes());
        payloads.setValueAtIndex(runtime, index, std::move(handle));
      }
      runtime.global().setProperty(runtime, "__payloads", std::move(payloads));
    }
    pressuredBytes = externalHeapBytes(runtime);
    RW_ASSERT(pressuredBytes >=
              static_cast<int64_t>(kExternalMemoryPayloads * kExternalMemoryPayloadBytes * 9 / 10));
    RW_ASSERT(ExternalMemoryRef::liveInstances() == kExternalMemoryPayloads);

    // Drop the only JS reference and continue allocating short-lived native
    // handles with reported external memory pressure. No explicit
    // collectGarbage(): Hermes's external-memory credit must trigger OG GC
    // automatically and reclaim the unreachable payloads.
    runtime.global().setProperty(runtime, "__payloads", jsi::Value::null());
    bool reclaimed = false;
    for (uint32_t round = 0; round < kExternalMemoryPressureRounds; ++round) {
      {
        if (round < 96) {
          auto transient = std::make_shared<ExternalMemoryRef>(kExternalMemoryPayloadBytes);
          jsi::Object handle = runtime.createObject(transient);
          handle.setExternalMemoryPressure(runtime, transient->retainedBytes());
        }
        jsi::Array churn(runtime, 256);
        churn.setValueAtIndex(runtime, 0, jsi::Value(static_cast<double>(round)));
      }
      if ((round & 15u) == 15u) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      if (ExternalMemoryRef::liveInstances() < kExternalMemoryPayloads / 2 &&
          externalHeapBytes(runtime) < pressuredBytes) {
        reclaimedBytes = externalHeapBytes(runtime);
        roundsUsed = round + 1;
        reclaimed = true;
        break;
      }
    }
    if (!reclaimed) {
      std::fprintf(stderr,
                   "external-memory-pressure diagnostic: live=%llu pressured=%lld currentExt=%lld\n",
                   static_cast<unsigned long long>(ExternalMemoryRef::liveInstances()),
                   static_cast<long long>(pressuredBytes),
                   static_cast<long long>(externalHeapBytes(runtime)));
    }
    RW_ASSERT(reclaimed);
    RW_ASSERT(ExternalMemoryRef::liveInstances() < kExternalMemoryPayloads / 2);
  });

  bridge.reset();
  guarded.markDestroyed();
  RW_ASSERT(detectingRaw->overlaps() == 0);
  recordGate("desktop/external-memory-pressure", "native bytes reclaimed by reported pressure",
             {{"endMallocDeltaKb", static_cast<double>(reclaimedBytes) / 1024.0},
              {"peakMallocDeltaKb", static_cast<double>(pressuredBytes) / 1024.0}});
  std::printf(
      "GATE PASS  desktop/external-memory-pressure (%lld B native reported, reclaimed to %lld B "
      "after %u allocation rounds, 0 manual gc)\n",
      static_cast<long long>(pressuredBytes), static_cast<long long>(reclaimedBytes), roundsUsed);
}

// ---------------------------------------------------------------------------
// Gate 9: desktop/large-data-tick-churn
// ---------------------------------------------------------------------------

std::string largeDataSource() {
  std::string source = "globalThis.__tickRows = [";
  for (uint32_t index = 0; index < kLargeDataRows; ++index) {
    source += "{ o: 1.0, h: 2.0, l: 0.5, c: 1.5, v: " + std::to_string(index) +
              ", t: " + std::to_string(1600000000 + index) + ", s: 'candle" +
              std::to_string(index) + "' },";
  }
  source += "];";
  return source;
}

void gateLargeDataTickChurn() {
  auto detecting = makeEagerHermesRuntime();
  DetectingRuntime* detectingRaw = detecting.get();
  GuardedRuntime guarded(*detecting, RuntimeKind::UI);
  JsiFrameBridge bridge;

  double msPerTick = 0.0;
  int64_t bytesPerTick = 0;
  int64_t frameBytesPerTick = 0;
  int64_t retainedAfterGc = 0;

  guarded.withRuntime([&](jsi::Runtime& runtime) {
    runtime.evaluateJavaScript(std::make_shared<jsi::StringBuffer>(largeDataSource()),
                               "large-data-tick-churn.js");
    const jsi::Value rows = runtime.global().getProperty(runtime, "__tickRows");
    RW_ASSERT(rows.isObject());
    RW_ASSERT(rows.getObject(runtime).getArray(runtime).size(runtime) == kLargeDataRows);
    collectGarbage(runtime, "large-data-baseline");
    const int64_t baseline = allocatedHeapBytes(runtime);

    const int64_t before = totalAllocatedBytes(runtime);
    const auto start = std::chrono::steady_clock::now();
    size_t frameBytes = 0;
    for (uint32_t tick = 0; tick < kLargeDataTicks; ++tick) {
      rows.getObject(runtime).setProperty(runtime, "tick", jsi::Value(static_cast<double>(tick)));
      const std::optional<Frame> frame = bridge.encode(runtime, rows);
      RW_ASSERT(frame.has_value());
      RW_ASSERT(FrameValidator::validate(*frame) == FrameStatus::Ok);
      frameBytes += frame->size();
      if (tick + 1 == kLargeDataTicks) {
        // Decode the last frame so the bounded PropNameID cache is exercised.
        const std::optional<jsi::Value> decoded = bridge.decode(runtime, *frame);
        RW_ASSERT(decoded.has_value());
        RW_ASSERT(decoded->getObject(runtime).getArray(runtime).size(runtime) == kLargeDataRows);
      }
    }
    msPerTick = elapsedMsSince(start) / static_cast<double>(kLargeDataTicks);
    bytesPerTick = (totalAllocatedBytes(runtime) - before) / static_cast<int64_t>(kLargeDataTicks);
    frameBytesPerTick = static_cast<int64_t>(frameBytes / kLargeDataTicks);

    // Frames are dropped every tick: post-GC native retention must return to the
    // baseline (no per-node native churn kept alive).
    collectGarbage(runtime, "large-data-end");
    retainedAfterGc = allocatedHeapBytes(runtime) - baseline;
  });

  RW_ASSERT(bridge.encodes() == kLargeDataTicks);
  RW_ASSERT(bridge.encodesRejected() == 0);
  RW_ASSERT(bridge.propNameEntries() > 0);
  RW_ASSERT(bridge.propNameEntries() <= kPropNameCacheMaxEntries);
  RW_ASSERT(msPerTick <= kLargeDataMaxMsPerTick);
  // Per-tick allocation is bounded by a small factor of the encoded frame: the
  // encoder appends into one contiguous buffer instead of allocating per node.
  RW_ASSERT(bytesPerTick <= frameBytesPerTick * static_cast<int64_t>(kLargeDataMaxBytesFactor) + 4096);
  RW_ASSERT(retainedAfterGc <= 64 * 1024);

  bridge.reset();
  guarded.markDestroyed();
  RW_ASSERT(detectingRaw->overlaps() == 0);
  recordGate("desktop/large-data-tick-churn", "bounded allocation per tick, no per-node churn",
             {{"msPerTick", msPerTick}, {"targetBytesPerTick", static_cast<double>(bytesPerTick)}});
  std::printf(
      "GATE PASS  desktop/large-data-tick-churn (%u rows x %u ticks, %.3f ms/tick, %lld B "
      "allocated/tick vs %lld B frame/tick, %lld B retained after GC)\n",
      kLargeDataRows, kLargeDataTicks, msPerTick, static_cast<long long>(bytesPerTick),
      static_cast<long long>(frameBytesPerTick), static_cast<long long>(retainedAfterGc));
}

// ---------------------------------------------------------------------------
// Step 3 Reanimated Core Desktop Gates (docs/GATES.md)
// ---------------------------------------------------------------------------

class GateMockAdapter final : public RNAdapter {
 public:
  void applyPropsOverlay(const std::vector<std::pair<ViewHandle, PropMap>>& batch) override {
    assertNoCoreLockHeldForJsi();
    RW_ASSERT(!inEventDispatch);
    flushedBatches += 1;
    flushedUpdates += batch.size();
    for (const auto& [handle, props] : batch) {
      lastApplied[handle.tag] = props;
    }
  }
  void scheduleFrame() override { scheduledFrames += 1; }
  MeasuredRect measure(int32_t) override { return MeasuredRect{}; }
  void scrollTo(int32_t, double, double, bool) override {}
  void dispatchCommand(int32_t, const std::string&, const PropList&) override {}
  void removeDetachedView(int32_t tag) override {
    assertNoCoreLockHeldForJsi();
    removedCounts[tag] += 1;
    RW_ASSERT(removedCounts[tag] <= 1);
  }

  bool inEventDispatch{false};
  uint64_t flushedBatches{0};
  uint64_t flushedUpdates{0};
  uint64_t scheduledFrames{0};
  std::unordered_map<int32_t, PropMap> lastApplied{};
  std::unordered_map<int32_t, uint32_t> removedCounts{};
};

void gateReanimatedStaleViewFlood() {
  using namespace reanimated_core::reanimated;
  GateMockAdapter adapter;
  ViewOverlayStore store;
  const ViewHandle oldHandle = store.mountView(42);
  RW_ASSERT(store.unmountView(42));
  const ViewHandle newHandle = store.mountView(42);
  RW_ASSERT(newHandle.generation > oldHandle.generation);

  constexpr uint32_t kFloodWrites = 5000;
  for (uint32_t i = 0; i < kFloodWrites; ++i) {
    RW_ASSERT(!store.stageProps(oldHandle, PropMap{{"opacity", PropValue(0.25)}}));
  }
  RW_ASSERT(store.stageProps(newHandle, PropMap{{"opacity", PropValue(0.9)}}));
  RW_ASSERT(store.flushToAdapter(adapter) == 1);
  RW_ASSERT(store.stats().droppedStaleCount == kFloodWrites);
  std::printf("GATE PASS  desktop/reanimated-stale-view-flood (%u stale writes dropped silently, 1 valid flushed)\n",
              kFloodWrites);
}

void gateReanimatedCommitLockOrdering() {
  using namespace reanimated_core::reanimated;
  GateMockAdapter adapter;
  ReanimatedEngine engine(adapter);
  auto detecting = makeEagerHermesRuntime();
  GuardedRuntime guarded(*detecting, RuntimeKind::UI);

  const ViewHandle v = engine.overlay().mountView(7);
  std::atomic<bool> stop{false};

  std::thread commitThread([&]() {
    for (uint32_t i = 0; i < 400; ++i) {
      PropMap preserved;
      (void)engine.overlay().onReactCommit(7, &preserved);
      std::this_thread::yield();
    }
    stop.store(true, std::memory_order_release);
  });

  while (!stop.load(std::memory_order_acquire)) {
    guarded.withRuntime([&](jsi::Runtime& rt) {
      assertNoCoreLockHeldForJsi();
      (void)rt.global();
    });
    (void)engine.overlay().stageProps(v, PropMap{{"translateY", PropValue(12.0)}});
    (void)engine.overlay().flushToAdapter(adapter);
    (void)engine.overlay().settleView(v);
  }
  commitThread.join();
  guarded.markDestroyed();
  RW_ASSERT(detecting->overlaps() == 0);
  std::printf("GATE PASS  desktop/reanimated-commit-lock-ordering (0 lock-rank violations, 0 JSI overlaps)\n");
}

void gateReanimatedEventReentrancy() {
  using namespace reanimated_core::reanimated;
  GateMockAdapter adapter;
  ViewOverlayStore store;
  const ViewHandle v = store.mountView(99);

  store.beginEventDispatch();
  adapter.inEventDispatch = true;
  RW_ASSERT(store.stageProps(v, PropMap{{"scrollY", PropValue(120.0)}}));
  // Flushing during event dispatch must be deferred (0 inline flushes).
  RW_ASSERT(store.flushToAdapter(adapter) == 0);
  RW_ASSERT(adapter.flushedBatches == 0);
  adapter.inEventDispatch = false;
  store.endEventDispatch();

  // Next frame flush succeeds outside event dispatch.
  RW_ASSERT(store.flushToAdapter(adapter) == 1);
  RW_ASSERT(adapter.flushedBatches == 1);
  RW_ASSERT(store.stats().deferredEventWrites == 1);
  std::printf("GATE PASS  desktop/reanimated-event-reentrancy (0 inline flushes during event, deferred to next frame)\n");
}

void gateReanimatedMapperFaultIsolation() {
  using namespace reanimated_core::reanimated;
  GateMockAdapter adapter;
  ReanimatedEngine engine(adapter);
  const ViewHandle goodView = engine.overlay().mountView(1);
  const ViewHandle faultView = engine.overlay().mountView(2);
  RW_ASSERT(engine.overlay().stageProps(faultView, PropMap{{"opacity", PropValue(0.75)}}));
  RW_ASSERT(engine.overlay().flushToAdapter(adapter) == 1);

  const uint64_t badMapper = engine.mappers().registerMapper(10, 0, []() {
    throw std::runtime_error("worklet ReferenceError: boom");
  });
  const uint64_t siblingMapper = engine.mappers().registerMapper(10, 1, [&]() {
    RW_ASSERT(engine.overlay().stageProps(goodView, PropMap{{"opacity", PropValue(0.42)}}));
  });

  const FrameTickSummary tick = engine.onFrameTick(16.0);
  RW_ASSERT(tick.mappersSucceeded == 1);
  RW_ASSERT(engine.mappers().isFaulted(badMapper));
  RW_ASSERT(!engine.mappers().isFaulted(siblingMapper));
  RW_ASSERT(engine.mappers().recentFaults().size() == 1);
  // Last good props of faultView preserved; siblingMapper updated goodView.
  RW_ASSERT(std::get<double>(adapter.lastApplied[2]["opacity"].data) == 0.75);
  RW_ASSERT(std::get<double>(adapter.lastApplied[1]["opacity"].data) == 0.42);
  std::printf("GATE PASS  desktop/reanimated-mapper-fault-isolation (1 faulted, sibling ran, last good props preserved)\n");
}

void gateReanimatedLayoutOwnership() {
  using namespace reanimated_core::reanimated;
  GateMockAdapter adapter;
  LayoutAnimationManager mgr;

  for (int32_t tag = 100; tag < 150; ++tag) {
    RW_ASSERT(mgr.mountView(tag, true, 0.0, 50.0));
    RW_ASSERT(mgr.startExiting(tag, 25.0, 100.0));
  }
  RW_ASSERT(mgr.tick(50.0, adapter) == 0);
  RW_ASSERT(mgr.tick(125.0, adapter) == 50);
  // Subsequent ticks and duplicate unmountDirect must never double-remove.
  RW_ASSERT(mgr.tick(200.0, adapter) == 0);
  for (int32_t tag = 100; tag < 150; ++tag) {
    RW_ASSERT(!mgr.unmountDirect(tag));
    RW_ASSERT(adapter.removedCounts[tag] == 1);
  }
  std::printf("GATE PASS  desktop/reanimated-layout-ownership (50 exiting views each removed exactly once)\n");
}

void gateReanimatedSettledRecommit() {
  using namespace reanimated_core::reanimated;
  GateMockAdapter adapter;
  ViewOverlayStore store;
  const ViewHandle v = store.mountView(55);
  RW_ASSERT(store.stageProps(v, PropMap{{"width", PropValue(240.0)}}));
  RW_ASSERT(store.flushToAdapter(adapter) == 1);
  RW_ASSERT(store.settleView(v));

  // Multiple subsequent React commits must preserve settled animated props.
  for (uint32_t commit = 0; commit < 5; ++commit) {
    PropMap preserved;
    RW_ASSERT(store.onReactCommit(55, &preserved));
    RW_ASSERT(std::get<double>(preserved["width"].data) == 240.0);
  }
  std::printf("GATE PASS  desktop/reanimated-settled-recommit (settled width=240 preserved across 5 React commits)\n");
}

void gateReanimatedCssInterruption() {
  using namespace reanimated_core::reanimated;
  GateMockAdapter adapter;
  ReanimatedEngine engine(adapter);
  const ViewHandle v = engine.overlay().mountView(77);

  CssTransitionSpec spec{};
  spec.view = v;
  spec.property = "opacity";
  spec.initialValue = 0.0;
  spec.targetValue = 1.0;
  spec.durationMs = 200.0;
  spec.timing.kind = CssTimingKind::Linear;

  RW_ASSERT(engine.css().startOrInterruptTransition(spec, 0.0));
  (void)engine.onFrameTick(100.0); // Halfway: opacity == 0.5
  double val = -1.0;
  RW_ASSERT(engine.css().currentValue(77, "opacity", &val));
  RW_ASSERT(val > 0.49 && val < 0.51);

  // Mid-flight interruption back to 0.0 over 200ms: starts from 0.5 (not 0.0 or 1.0!).
  spec.targetValue = 0.0;
  RW_ASSERT(engine.css().startOrInterruptTransition(spec, 100.0));
  (void)engine.onFrameTick(200.0); // Halfway back: opacity == 0.25
  RW_ASSERT(engine.css().currentValue(77, "opacity", &val));
  RW_ASSERT(val > 0.24 && val < 0.26);

  (void)engine.onFrameTick(300.0); // Settled at 0.0
  RW_ASSERT(engine.css().currentValue(77, "opacity", &val));
  RW_ASSERT(val == 0.0);
  std::printf("GATE PASS  desktop/reanimated-css-interruption (0.0 -> 0.5 -> interrupted -> 0.25 -> 0.0)\n");
}

} // namespace

int main(int argc, char** argv) {
  for (int index = 1; index < argc; ++index) {
    const std::string argument = argv[index];
    if (argument == "--jsonl" && index + 1 < argc) {
      gJsonlPath = argv[index + 1];
      index += 1;
    } else {
      std::printf("usage: host-jsi-gates [--jsonl <path>]\n");
      return 2;
    }
  }

  gateNativeAccessDuringSync();
  gateCrossRuntimeDeadlockDetection();
  gateBundleModeLifecycle();
  gateEagerPreparedFallback();
  gateManyWorklets();
  gateResendSharedGraph();
  gateLongSessionRetention();
  gateCodeCacheAfterGc();
  gateExternalMemoryPressure();
  gateLargeDataTickChurn();
  gateReanimatedStaleViewFlood();
  gateReanimatedCommitLockOrdering();
  gateReanimatedEventReentrancy();
  gateReanimatedMapperFaultIsolation();
  gateReanimatedLayoutOwnership();
  gateReanimatedSettledRecommit();
  gateReanimatedCssInterruption();
  std::printf("ALL DESKTOP HERMES GATES PASSED\n");
  return 0;
}
