// Desktop Hermes/JSI Gate Runner for reanimated-rewrite (P1, P2, P3, P5, P7).
// Runs real Hermes runtimes with a JSI concurrency detector and verifies:
//   1. Concurrency-guarded runtime wrapper + JSI-boundary no-lock-held check (P3, P5).
//   2. BundleModeMachine + real Hermes prepared-module bundle load & reload (P1, P7).
//   3. Non-bundle eager prepared-JS fallback execution on Hermes (P7).

#include <hermes/hermes.h>
#include <jsi/decorator.h>
#include <jsi/jsi.h>

#include <atomic>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>

#include "reanimated_core/Assert.h"
#include "reanimated_core/StateMachines/BundleModeMachine.h"
#include "reanimated_core/ThreadSafety.h"

namespace {

namespace jsi = facebook::jsi;
using namespace reanimated_core;
using namespace reanimated_core::sm;

// Concurrency-detecting JSI decorator (P3, P5): fails immediately if two threads
// enter the same Hermes runtime concurrently or if any core lock is held on JSI entry.
class DetectingRuntime final : public jsi::RuntimeDecorator<jsi::Runtime> {
 public:
  explicit DetectingRuntime(std::unique_ptr<jsi::Runtime> inner)
      : jsi::RuntimeDecorator<jsi::Runtime>(*inner), inner_(std::move(inner)) {}

  jsi::Value evaluateJavaScript(
      const std::shared_ptr<const jsi::Buffer>& buffer,
      const std::string& sourceURL) override {
    EnterGuard g(*this);
    return RuntimeDecorator::evaluateJavaScript(buffer, sourceURL);
  }

  std::shared_ptr<const jsi::PreparedJavaScript> prepareJavaScript(
      const std::shared_ptr<const jsi::Buffer>& buffer,
      std::string sourceURL) override {
    EnterGuard g(*this);
    return RuntimeDecorator::prepareJavaScript(buffer, std::move(sourceURL));
  }

  jsi::Value evaluatePreparedJavaScript(
      const std::shared_ptr<const jsi::PreparedJavaScript>& js) override {
    EnterGuard g(*this);
    return RuntimeDecorator::evaluatePreparedJavaScript(js);
  }

  jsi::Value call(
      const jsi::Function& fn,
      const jsi::Value& jsThis,
      const jsi::Value* args,
      size_t count) override {
    EnterGuard g(*this);
    return RuntimeDecorator::call(fn, jsThis, args, count);
  }

  uint64_t overlaps() const noexcept { return overlaps_.load(std::memory_order_acquire); }

 private:
  struct EnterGuard {
    explicit EnterGuard(DetectingRuntime& rt) : rt_(rt) {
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
  auto cfg = ::hermes::vm::RuntimeConfig::Builder().withCompilationMode(::hermes::vm::ForceEagerCompilation).build();
  return std::make_unique<DetectingRuntime>(facebook::hermes::makeHermesRuntime(cfg));
}

void gateBundleModeLifecycle() {
  auto rt = makeEagerHermesRuntime();
  BundleModeMachine sm(16);

  RW_ASSERT(sm.apply(BundleModeEvent::StartBundleLoad));
  // Queue a job before bundle finishes loading — must not run yet.
  RW_ASSERT(sm.apply(BundleModeEvent::EnqueueJob));
  RW_ASSERT(sm.runningJobs() == 0);

  // Load precompiled worklet bundle eagerly via prepareJavaScript + evaluatePreparedJavaScript.
  const std::string bundleSrc = R"JS(
    globalThis.__WORKLETS_BUNDLE_MODE__ = true;
    globalThis.__WORKLET_BUNDLE__ = {
      1001: function(x) { return x * 2 + 1; },
      1002: function(a, b) { return a + b; }
    };
  )JS";
  auto buf = std::make_shared<jsi::StringBuffer>(bundleSrc);
  auto prepared = rt->prepareJavaScript(buf, "worklets.bundle.js");
  rt->evaluatePreparedJavaScript(prepared);

  RW_ASSERT(sm.apply(BundleModeEvent::BundleLoadSucceed));
  RW_ASSERT(sm.bundleLoaded());

  // Drain queued job now that state is Ready.
  RW_ASSERT(sm.apply(BundleModeEvent::BeginJob));
  auto bundleObj = rt->global().getPropertyAsObject(*rt, "__WORKLET_BUNDLE__");
  auto fn = bundleObj.getPropertyAsFunction(*rt, "1001");
  auto res = fn.call(*rt, 20.0);
  RW_ASSERT(res.isNumber() && res.asNumber() == 41.0);
  RW_ASSERT(sm.apply(BundleModeEvent::FinishJob));

  // Simulate RN reload cycle.
  RW_ASSERT(sm.apply(BundleModeEvent::BeginReload));
  RW_ASSERT(sm.apply(BundleModeEvent::CompleteReload));
  RW_ASSERT(!sm.bundleLoaded());
  rt->evaluatePreparedJavaScript(prepared);
  RW_ASSERT(sm.apply(BundleModeEvent::BundleLoadSucceed));

  RW_ASSERT(sm.apply(BundleModeEvent::Destroy));
  RW_ASSERT(rt->overlaps() == 0);
  std::printf("GATE PASS  desktop/bundle-mode-lifecycle (Hermes eager prepared bundle + reload)\n");
}

void gateFallbackEagerWorklet() {
  auto rt = makeEagerHermesRuntime();
  const std::string src = "(function(x, y) { return x * y; })";
  auto prepared = rt->prepareJavaScript(std::make_shared<jsi::StringBuffer>(src), "worklet-fallback.js");
  auto val = rt->evaluatePreparedJavaScript(prepared);
  RW_ASSERT(val.isObject() && val.asObject(*rt).isFunction(*rt));
  auto out = val.asObject(*rt).asFunction(*rt).call(*rt, 6.0, 7.0);
  RW_ASSERT(out.isNumber() && out.asNumber() == 42.0);
  RW_ASSERT(rt->overlaps() == 0);
  std::printf("GATE PASS  desktop/eager-prepared-fallback (Hermes prepareJavaScript)\n");
}

} // namespace

int main() {
  gateBundleModeLifecycle();
  gateFallbackEagerWorklet();
  std::printf("ALL DESKTOP HERMES GATES PASSED\n");
  return 0;
}
