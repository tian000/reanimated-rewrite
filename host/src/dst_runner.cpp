// TigerStyle Seeded Deterministic Simulation Testing (DST) Runner (P2).
//
// Exercises all 11 C++20 state machines (1:1 with the 12 TLA+ specs) and the
// Step 1 runtime modules under randomized interleavings, asserting every TLA+
// invariant after every step. No wall clock, no OS scheduler, no threads:
// reproducible from --seed alone.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

#include "reanimated_core/Assert.h"
#include "reanimated_core/Reanimated/ReanimatedEngine.h"
#include "reanimated_core/CoreLimits.h"
#include "reanimated_core/Runtime/BundleModeLoader.h"
#include "reanimated_core/Runtime/HandleTable.h"
#include "reanimated_core/Runtime/ReleaseQueue.h"
#include "reanimated_core/Runtime/RunLoop.h"
#include "reanimated_core/StateMachines/AsyncCallMachine.h"
#include "reanimated_core/StateMachines/BundleModeMachine.h"
#include "reanimated_core/StateMachines/CssTransitionMachine.h"
#include "reanimated_core/StateMachines/LayoutAnimationMachine.h"
#include "reanimated_core/StateMachines/MapperLifecycleMachine.h"
#include "reanimated_core/StateMachines/OwnershipMachine.h"
#include "reanimated_core/StateMachines/ReleaseQueueMachine.h"
#include "reanimated_core/StateMachines/RunLoopMachine.h"
#include "reanimated_core/StateMachines/RuntimeLifecycleMachine.h"
#include "reanimated_core/StateMachines/ShareableHostMachine.h"
#include "reanimated_core/StateMachines/ViewOverlayMachine.h"
#include "reanimated_core/ThreadSafety.h"

namespace {

using namespace reanimated_core;
using namespace reanimated_core::sm;

// Simple deterministic SplitMix64 PRNG (zero platform variance).
class Prng {
 public:
  explicit Prng(uint64_t seed) noexcept : state_(seed) {}

  uint64_t next() noexcept {
    uint64_t z = (state_ += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
  }

  uint32_t uniform(uint32_t bound) noexcept {
    RW_ASSERT(bound > 0);
    return static_cast<uint32_t>(next() % bound);
  }

 private:
  uint64_t state_;
};

// ---------------------------------------------------------------------------
// State machine steps (each machine checks its own TLA+ invariants in apply()).
// ---------------------------------------------------------------------------

void stepBundleMode(Prng& rng, BundleModeMachine& sm) noexcept {
  const auto ev = static_cast<BundleModeEvent>(rng.uniform(9));
  (void)sm.apply(ev);
  if (sm.state() == BundleModeState::Destroyed && rng.uniform(8) == 0) {
    sm = BundleModeMachine(8);
  }
}

void stepViewOverlay(Prng& rng, ViewOverlayMachine& sm) noexcept {
  const auto ev = static_cast<ViewOverlayEvent>(rng.uniform(9));
  const uint64_t gen = (rng.uniform(3) == 0) ? sm.generation() : (sm.generation() + 1);
  (void)sm.apply(ev, gen);
}

void stepLayoutAnimation(Prng& rng, LayoutAnimationMachine& sm) noexcept {
  const auto ev = static_cast<LayoutAnimationEvent>(rng.uniform(10));
  (void)sm.apply(ev);
}

void stepMapper(Prng& rng, MapperLifecycleMachine& sm) noexcept {
  const auto ev = static_cast<MapperEvent>(rng.uniform(5));
  (void)sm.apply(ev);
  if (sm.isStopped() && rng.uniform(8) == 0) {
    sm = MapperLifecycleMachine{};
  }
}

void stepCssTransition(Prng& rng, CssTransitionMachine& sm) noexcept {
  const auto ev = static_cast<CssTransitionEvent>(rng.uniform(6));
  const double value = static_cast<double>(rng.uniform(1000)) * 0.1;
  (void)sm.apply(ev, value);
}

void stepAsyncCall(Prng& rng, AsyncCallMachine& sm) noexcept {
  const auto ev = static_cast<AsyncCallEvent>(rng.uniform(5));
  (void)sm.apply(ev);
  if (sm.isTerminal() && rng.uniform(6) == 0) {
    sm = AsyncCallMachine{};
  }
}

void stepReleaseQueueMachine(Prng& rng, ReleaseQueueMachine& sm) noexcept {
  const auto ev = static_cast<ReleaseQueueEvent>(rng.uniform(6));
  (void)sm.apply(ev);
  if (sm.closed() && sm.pending() == 0 && sm.inBatch() == 0 && rng.uniform(6) == 0) {
    sm = ReleaseQueueMachine(16);
  }
}

void stepRunLoopMachine(Prng& rng, RunLoopMachine& sm) noexcept {
  // Weights keep the machine in runnable phases instead of idling at Halted.
  const uint32_t roll = rng.uniform(20);
  RunLoopEvent ev = RunLoopEvent::EnqueueJob;
  if (roll < 3) {
    ev = RunLoopEvent::EnqueueJob;
  } else if (roll < 5) {
    ev = RunLoopEvent::EnqueueMicrotask;
  } else if (roll < 7) {
    ev = RunLoopEvent::RequestAnimFrame;
  } else if (roll < 8) {
    ev = RunLoopEvent::RequestAnimFinalizer;
  } else if (roll < 11) {
    ev = RunLoopEvent::BeginJob;
  } else if (roll < 13) {
    ev = RunLoopEvent::EndJob;
  } else if (roll < 15) {
    ev = RunLoopEvent::DrainOneMicrotask;
  } else if (roll < 17) {
    ev = RunLoopEvent::BeginFrame;
  } else if (roll < 18) {
    ev = RunLoopEvent::EndFrameCallbacks;
  } else if (roll < 19) {
    ev = RunLoopEvent::EndFrameFinalizers;
  } else {
    ev = RunLoopEvent::Halt;
  }
  (void)sm.apply(ev);
  if (sm.halted() && rng.uniform(4) == 0) {
    sm = RunLoopMachine(16);
  }
}

void stepRuntimeLifecycle(Prng& rng, RuntimeLifecycleMachine& sm) noexcept {
  const auto ev = static_cast<RuntimeLifecycleEvent>(rng.uniform(7));
  (void)sm.apply(ev);
  if (sm.state() == RuntimeLifecycleState::Destroyed && rng.uniform(5) == 0) {
    sm = RuntimeLifecycleMachine(sm.kind(), 16);
  }
}

void stepOwnership(Prng& rng, OwnershipMachine& machine, uint32_t runtimes, uint32_t threads)
    noexcept {
  const uint32_t runtime = rng.uniform(runtimes);
  const uint32_t thread = rng.uniform(threads);
  const auto ev = static_cast<OwnershipEvent>(rng.uniform(4));
  (void)machine.apply(ev, thread, runtime);
}

void stepShareableHost(Prng& rng, ShareableHostMachine& sm) noexcept {
  const auto ev = static_cast<ShareableEvent>(rng.uniform(7));
  (void)sm.apply(ev);
  if (sm.state() == ShareableState::Collected && rng.uniform(6) == 0) {
    sm = ShareableHostMachine(8, 1);
  }
}

// ---------------------------------------------------------------------------
// Runtime modules: deterministic scenario checks.
// ---------------------------------------------------------------------------

// Every callback below asserts that no core lock is held (P5 proxy: the ranked
// lock-depth TLS counter must be zero whenever user code runs).
class ProbeTask final : public RunLoopTask {
 public:
  ProbeTask(uint64_t& executed, uint64_t& lockViolations) noexcept
      : executed_(executed), lockViolations_(lockViolations) {}

  void run() override {
    if (tlsCoreLockDepth != 0) {
      lockViolations_ += 1;
    }
    assertNoCoreLockHeldForJsi();
    executed_ += 1;
  }

 private:
  uint64_t& executed_;
  uint64_t& lockViolations_;
};

class CountingFrameRequester final : public FrameRequester {
 public:
  void requestPlatformFrame() override {
    assertNoCoreLockHeldForJsi();
    requests += 1;
  }

  uint64_t requests{0};
};

class ProbeReleaseSink final : public ReleaseSink {
 public:
  void onRelease(const ReleaseItem& item) override {
    assertNoCoreLockHeldForJsi();
    if (tlsCoreLockDepth != 0) {
      lockViolations += 1;
    }
    released += 1;
    lastPayloadId = item.payloadId;
  }

  uint64_t released{0};
  uint64_t lockViolations{0};
  uint64_t lastPayloadId{0};
};

void exerciseHandleTable() {
  HandleTable table(32, 4);
  RW_ASSERT(table.openScopeCount() == 0);

  const ScopeId component = table.openScope(OwnershipScopeKind::Component);
  const ScopeId call = table.openScope(OwnershipScopeKind::Call);
  RW_ASSERT(component.valid() && call.valid());
  RW_ASSERT(table.openScopeCount() == 2);

  const HandleId a = table.insert(component, HandleKind::RemoteFunction, 1001);
  const HandleId b = table.insert(component, HandleKind::Mapper, 1002);
  const HandleId c = table.insert(call, HandleKind::SharedValue, 1003);
  RW_ASSERT(a.valid() && b.valid() && c.valid());
  RW_ASSERT(table.liveHandleCount() == 3);
  RW_ASSERT(table.liveHandleCountIn(component) == 2);

  uint64_t payload = 0;
  RW_ASSERT(table.lookup(a, payload) && payload == 1001);

  // Generation mismatch: a fabricated handle in the right slot is rejected.
  const HandleId forged{a.slot, a.generation + 1};
  RW_ASSERT(!table.lookup(forged, payload));
  RW_ASSERT(table.rejectedStaleCount() == 1);

  // Closing a scope releases every handle it owns, LIFO, outside the lock.
  std::vector<ReleasedHandle> released;
  released.reserve(8);
  RW_ASSERT(table.closeScope(component, released));
  RW_ASSERT(released.size() == 2);
  RW_ASSERT(released[0].payloadId == 1002);
  RW_ASSERT(released[1].payloadId == 1001);
  RW_ASSERT(released[0].kind == HandleKind::Mapper);
  RW_ASSERT(released[0].scopeKind == OwnershipScopeKind::Component);
  RW_ASSERT(table.liveHandleCount() == 1);
  for (const ReleasedHandle& handle : released) {
    assertNoCoreLockHeldForJsi();
    RW_ASSERT(handle.payloadId != 0);
  }

  // Stale scope / stale handle are rejected, not silently accepted.
  std::vector<ReleasedHandle> again;
  RW_ASSERT(!table.closeScope(component, again));
  RW_ASSERT(!table.lookup(a, payload));
  RW_ASSERT(!table.lookup(b, payload));
  // forged handle + stale scope + two dead handles
  RW_ASSERT(table.rejectedStaleCount() == 4);

  // Slot reuse bumps the generation, so the old HandleId stays dead.
  const ScopeId again2 = table.openScope(OwnershipScopeKind::Explicit);
  RW_ASSERT(again2.valid());
  const HandleId d = table.insert(again2, HandleKind::HostObject, 2001);
  RW_ASSERT(d.valid());
  RW_ASSERT(!table.lookup(a, payload));
  RW_ASSERT(table.lookup(d, payload) && payload == 2001);

  RW_ASSERT(table.closeScope(call, again));
  RW_ASSERT(table.closeScope(again2, again));
  RW_ASSERT(table.liveHandleCount() == 0);
  RW_ASSERT(table.openScopeCount() == 0);

  std::printf(
      "  handle-table: released=%llu staleRejected=%llu overflowRejected=%llu\n",
      static_cast<unsigned long long>(table.releasedCount()),
      static_cast<unsigned long long>(table.rejectedStaleCount()),
      static_cast<unsigned long long>(table.rejectedOverflowCount()));
}

void exerciseReleaseQueue() {
  ReleaseQueue queue(16);
  ProbeReleaseSink sink;
  uint64_t acceptedPushes = 0;

  // First push in Idle must request exactly one wake; the second must coalesce.
  RW_ASSERT(queue.push(ReleaseItem{1, 7, HandleKind::RemoteFunction}) ==
            ReleasePushResult::EnqueuedWake);
  RW_ASSERT(queue.push(ReleaseItem{2, 7, HandleKind::Mapper}) ==
            ReleasePushResult::EnqueuedNoWake);
  acceptedPushes += 2;
  RW_ASSERT(queue.pendingCount() == 2);
  RW_ASSERT(queue.wakeCount() == 1);

  RW_ASSERT(queue.drain(sink) == 2);
  RW_ASSERT(sink.released == 2);
  RW_ASSERT(sink.lockViolations == 0);
  RW_ASSERT(sink.lastPayloadId == 2);
  RW_ASSERT(queue.state() == ReleaseQueueState::Idle);
  RW_ASSERT(queue.pendingCount() == 0);

  // A push after the drain re-arms exactly one wake again.
  RW_ASSERT(queue.push(ReleaseItem{3, 7, HandleKind::SharedValue}) ==
            ReleasePushResult::EnqueuedWake);
  acceptedPushes += 1;
  RW_ASSERT(queue.drain(sink) == 1);
  RW_ASSERT(queue.drainedCount() == 3);

  // Close discards pending items with the runtime.
  RW_ASSERT(queue.push(ReleaseItem{4, 7, HandleKind::HostObject}) ==
            ReleasePushResult::EnqueuedWake);
  RW_ASSERT(queue.push(ReleaseItem{5, 7, HandleKind::HostObject}) ==
            ReleasePushResult::EnqueuedNoWake);
  acceptedPushes += 2;
  queue.close();
  RW_ASSERT(queue.state() == ReleaseQueueState::Closed);
  RW_ASSERT(queue.pendingCount() == 0);
  RW_ASSERT(queue.droppedCount() == 2);
  RW_ASSERT(queue.push(ReleaseItem{6, 7, HandleKind::HostObject}) ==
            ReleasePushResult::DroppedClosed);
  RW_ASSERT(queue.rejectedClosedCount() == 1);
  RW_ASSERT(queue.drain(sink) == 0);
  // Every accepted push was released or discarded with the closed runtime.
  RW_ASSERT(queue.drainedCount() + queue.droppedCount() == acceptedPushes);

  std::printf("  release-queue: drained=%llu dropped=%llu wakes=%llu released=%llu\n",
              static_cast<unsigned long long>(queue.drainedCount()),
              static_cast<unsigned long long>(queue.droppedCount()),
              static_cast<unsigned long long>(queue.wakeCount()),
              static_cast<unsigned long long>(sink.released));
}

void exerciseRunLoop() {
  RunLoop loop;
  CountingFrameRequester requester;
  loop.bindFrameRequester(&requester);

  uint64_t executed = 0;
  uint64_t lockViolations = 0;
  ProbeTask job1(executed, lockViolations);
  ProbeTask job2(executed, lockViolations);
  ProbeTask micro(executed, lockViolations);
  ProbeTask frameCallback(executed, lockViolations);
  ProbeTask frameFinalizer(executed, lockViolations);

  RW_ASSERT(loop.scheduleJob(job1));
  RW_ASSERT(loop.queueMicrotask(micro));
  RW_ASSERT(loop.runOneJob());
  RW_ASSERT(loop.executedJobs() == 1);
  RW_ASSERT(loop.executedMicrotasks() == 1);

  // A rAF request schedules exactly one platform frame.
  RW_ASSERT(loop.requestAnimationFrame(frameCallback));
  RW_ASSERT(loop.requestAnimationFrameFinalizer(frameFinalizer));
  RW_ASSERT(loop.frameRequested());
  RW_ASSERT(requester.requests == 1);
  RW_ASSERT(loop.runFrame());
  RW_ASSERT(loop.executedFrameCallbacks() == 1);
  RW_ASSERT(loop.executedFrameFinalizers() == 1);
  RW_ASSERT(!loop.frameRequested());
  RW_ASSERT(!loop.hasWork());

  // Deferred re-registration from inside a callback runs on the next frame.
  uint64_t nested = 0;
  class ReRegisteringTask final : public RunLoopTask {
   public:
    ReRegisteringTask(RunLoop& loop, RunLoopTask& next, uint64_t& counter) noexcept
        : loop_(loop), next_(next), counter_(counter) {}
    void run() override {
      assertNoCoreLockHeldForJsi();
      counter_ += 1;
      RW_ASSERT(loop_.requestAnimationFrame(next_));
    }

   private:
    RunLoop& loop_;
    RunLoopTask& next_;
    uint64_t& counter_;
  };
  ProbeTask nextFrame(executed, lockViolations);
  ReRegisteringTask reRegister(loop, nextFrame, nested);
  RW_ASSERT(loop.requestAnimationFrame(reRegister));
  RW_ASSERT(loop.runFrame());
  RW_ASSERT(nested == 1);
  RW_ASSERT(loop.deferredFrameRegistrations() == 1);
  // The deferred registration re-arms the frame request, so the platform is
  // asked for exactly one more frame.
  RW_ASSERT(loop.frameRequested());
  RW_ASSERT(requester.requests == 3);
  RW_ASSERT(loop.runFrame());
  RW_ASSERT(loop.executedFrameCallbacks() == 3);
  RW_ASSERT(!loop.frameRequested());

  // Re-entering the owner-thread execution API from inside a callback is
  // refused: a nested frame/job would corrupt the running phase.
  class ReentrantTask final : public RunLoopTask {
   public:
    ReentrantTask(RunLoop& loop, uint32_t& nestedFrames, uint32_t& nestedJobs) noexcept
        : loop_(loop), nestedFrames_(nestedFrames), nestedJobs_(nestedJobs) {}

    void run() override {
      assertNoCoreLockHeldForJsi();
      if (loop_.runFrame()) {
        nestedFrames_ += 1;
      }
      if (loop_.runOneJob()) {
        nestedJobs_ += 1;
      }
    }

   private:
    RunLoop& loop_;
    uint32_t& nestedFrames_;
    uint32_t& nestedJobs_;
  };
  uint32_t nestedFrames = 0;
  uint32_t nestedJobs = 0;
  ReentrantTask reentrant(loop, nestedFrames, nestedJobs);
  RW_ASSERT(loop.requestAnimationFrame(reentrant));
  RW_ASSERT(loop.runFrame());
  RW_ASSERT(nestedFrames == 0);
  RW_ASSERT(nestedJobs == 0);
  RW_ASSERT(loop.executedFrameCallbacks() == 4);
  RW_ASSERT(!loop.frameRequested());

  // Halt drains the queues, refuses new work, and never requests a frame.
  const uint64_t requestsBeforeHalt = requester.requests;
  RW_ASSERT(loop.scheduleJob(job2));
  RW_ASSERT(loop.requestAnimationFrame(frameCallback));
  RW_ASSERT(requester.requests == requestsBeforeHalt + 1);  // one fresh request
  const uint64_t requestsAfterRequest = requester.requests;
  RW_ASSERT(loop.halt());
  RW_ASSERT(loop.state() == RunLoopState::Halted);
  RW_ASSERT(loop.droppedAfterHalt() == 2);
  RW_ASSERT(loop.queuedJobs() == 0 && loop.queuedFrameCallbacks() == 0);
  RW_ASSERT(!loop.scheduleJob(job1));
  RW_ASSERT(!loop.requestAnimationFrame(frameCallback));
  RW_ASSERT(loop.droppedAfterHalt() == 4);
  // Rejected work never schedules another platform frame after halt.
  RW_ASSERT(requester.requests == requestsAfterRequest);
  RW_ASSERT(!loop.hasWork());
  RW_ASSERT(loop.runAvailableWork(8) == 0);
  RW_ASSERT(lockViolations == 0);

  std::printf(
      "  run-loop: jobs=%llu micro=%llu raf=%llu final=%llu frames=%llu dropped=%llu\n",
      static_cast<unsigned long long>(loop.executedJobs()),
      static_cast<unsigned long long>(loop.executedMicrotasks()),
      static_cast<unsigned long long>(loop.executedFrameCallbacks()),
      static_cast<unsigned long long>(loop.executedFrameFinalizers()),
      static_cast<unsigned long long>(requester.requests),
      static_cast<unsigned long long>(loop.droppedAfterHalt()));
}

class FakeBundleSource final : public BundleSource {
 public:
  std::shared_ptr<const BundlePayload> fetchBundle() override {
    assertNoCoreLockHeldForJsi();
    if (failNext) {
      return nullptr;
    }
    auto payload = std::make_shared<BundlePayload>();
    payload->bytes.assign({'b', 'u', 'n', 'd', 'l', 'e'});
    payload->sourceUrl = "worklets.bundle.js";
    fetchCount += 1;
    return payload;
  }

  bool failNext{false};
  uint64_t fetchCount{0};
};

class FakeBundleEvaluator final : public BundleEvaluator {
 public:
  bool installBundle(const BundlePayload& payload) override {
    assertNoCoreLockHeldForJsi();
    if (payload.empty()) {
      return false;
    }
    installed += 1;
    return true;
  }

  void uninstallBundle() override {
    assertNoCoreLockHeldForJsi();
    uninstalled += 1;
  }

  uint64_t installed{0};
  uint64_t uninstalled{0};
};

class CountingBundleJob final : public BundleJob {
 public:
  CountingBundleJob(uint64_t& executed, uint64_t& lockViolations) noexcept
      : executed_(executed), lockViolations_(lockViolations) {}

  void run() override {
    if (tlsCoreLockDepth != 0) {
      lockViolations_ += 1;
    }
    assertNoCoreLockHeldForJsi();
    executed_ += 1;
  }

 private:
  uint64_t& executed_;
  uint64_t& lockViolations_;
};

void exerciseBundleModeLoader() {
  BundleModeLoader loader(8);
  FakeBundleSource source;
  FakeBundleEvaluator evaluator;

  uint64_t executed = 0;
  uint64_t lockViolations = 0;
  CountingBundleJob preReadyA(executed, lockViolations);
  CountingBundleJob preReadyB(executed, lockViolations);

  RW_ASSERT(loader.state() == BundleModeState::Created);
  // Bundle Mode boot: Created -> LoadingBundle, then jobs arrive before Ready.
  RW_ASSERT(loader.beginLoad());
  RW_ASSERT(loader.state() == BundleModeState::LoadingBundle);
  RW_ASSERT(loader.enqueueJob(preReadyA));
  RW_ASSERT(loader.enqueueJob(preReadyB));
  RW_ASSERT(loader.queuedJobs() == 2);
  // No job may run before the bundle is Ready (TLA+ NoJobBeforeBundleReady).
  RW_ASSERT(loader.runQueuedJobs(4) == 0);
  RW_ASSERT(executed == 0);

  RW_ASSERT(loader.completeLoad(source, evaluator) == BundleLoadStatus::Loaded);
  RW_ASSERT(loader.ready());
  RW_ASSERT(evaluator.installed == 1);
  RW_ASSERT(loader.runQueuedJobs(4) == 2);
  RW_ASSERT(executed == 2);

  // Reload drops the pre-ready queue and reinstalls the new bundle.
  CountingBundleJob staleJob(executed, lockViolations);
  RW_ASSERT(loader.enqueueJob(staleJob));
  RW_ASSERT(loader.reload(source, evaluator) == BundleLoadStatus::Loaded);
  RW_ASSERT(loader.reloadCount() == 1);
  RW_ASSERT(loader.queuedJobs() == 0);
  RW_ASSERT(loader.droppedJobs() == 1);
  RW_ASSERT(evaluator.installed == 2);

  RW_ASSERT(loader.abortAndDestroy(&evaluator));
  RW_ASSERT(loader.state() == BundleModeState::Destroyed);
  RW_ASSERT(evaluator.uninstalled == 1);
  RW_ASSERT(!loader.enqueueJob(staleJob));
  RW_ASSERT(lockViolations == 0);

  // A failed load is terminal and drops the queued jobs (TLA+ NoOrphanAfterDestroy).
  BundleModeLoader failing(4);
  FakeBundleSource broken;
  broken.failNext = true;
  CountingBundleJob orphan(executed, lockViolations);
  RW_ASSERT(failing.beginLoad());
  RW_ASSERT(failing.enqueueJob(orphan));
  RW_ASSERT(failing.completeLoad(broken, evaluator) == BundleLoadStatus::Failed);
  RW_ASSERT(failing.state() == BundleModeState::Destroyed);
  RW_ASSERT(failing.queuedJobs() == 0);
  RW_ASSERT(failing.droppedJobs() == 1);
  RW_ASSERT(!failing.enqueueJob(orphan));

  std::printf("  bundle-loader: jobs=%llu dropped=%llu loads=%llu reloads=%llu installs=%llu\n",
              static_cast<unsigned long long>(loader.executedJobs()),
              static_cast<unsigned long long>(loader.droppedJobs() + failing.droppedJobs()),
              static_cast<unsigned long long>(loader.loadCount() + failing.loadCount()),
              static_cast<unsigned long long>(loader.reloadCount()),
              static_cast<unsigned long long>(evaluator.installed));
}

// Transition tables: events that the spec forbids must be rejected without
// changing state (never silently accepted).
void verifyIllegalTransitions() {
  AsyncCallMachine call;
  RW_ASSERT(!call.apply(AsyncCallEvent::SettleOnCaller));
  RW_ASSERT(!call.apply(AsyncCallEvent::FinishRun));
  RW_ASSERT(call.apply(AsyncCallEvent::StartRun));
  RW_ASSERT(!call.apply(AsyncCallEvent::StartRun));

  ReleaseQueueMachine releaseQueue(4);
  RW_ASSERT(!releaseQueue.apply(ReleaseQueueEvent::DrainStart));  // nothing pending
  RW_ASSERT(releaseQueue.apply(ReleaseQueueEvent::Push));
  RW_ASSERT(releaseQueue.apply(ReleaseQueueEvent::DrainStart));
  RW_ASSERT(releaseQueue.pending() == 0 && releaseQueue.inBatch() == 1);
  RW_ASSERT(!releaseQueue.apply(ReleaseQueueEvent::DrainStart));  // already draining

  RunLoopMachine runLoop(4);
  RW_ASSERT(!runLoop.apply(RunLoopEvent::BeginJob));
  RW_ASSERT(!runLoop.apply(RunLoopEvent::BeginFrame));
  RW_ASSERT(!runLoop.apply(RunLoopEvent::EndFrameCallbacks));
  RW_ASSERT(runLoop.apply(RunLoopEvent::Halt));
  RW_ASSERT(!runLoop.apply(RunLoopEvent::EnqueueJob));

  RuntimeLifecycleMachine ui(RuntimeKind::UI, 4);
  RW_ASSERT(!ui.apply(RuntimeLifecycleEvent::Schedule));  // needs StartHost first
  RW_ASSERT(ui.apply(RuntimeLifecycleEvent::StartHost));
  RW_ASSERT(ui.apply(RuntimeLifecycleEvent::Schedule));
  RW_ASSERT(!ui.apply(RuntimeLifecycleEvent::WorkerBeginJob));  // UI never has a worker thread

  RuntimeLifecycleMachine worker(RuntimeKind::Worker, 4);
  RW_ASSERT(!worker.apply(RuntimeLifecycleEvent::StartHost));
  RW_ASSERT(worker.apply(RuntimeLifecycleEvent::Schedule));
  RW_ASSERT(worker.thread() == RuntimeThreadState::Running);

  ShareableHostMachine shareable(4, 1);
  RW_ASSERT(!shareable.apply(ShareableEvent::CollectUnbound));  // still has a guest
  RW_ASSERT(shareable.apply(ShareableEvent::HostOnFirstUse));
  RW_ASSERT(shareable.apply(ShareableEvent::ReleaseGuest));
  RW_ASSERT(shareable.apply(ShareableEvent::CollectHostObject));
  RW_ASSERT(!shareable.apply(ShareableEvent::HostOnFirstUse));
}

// Deterministic multi-runtime wait-for-graph scenario (TLA+ runtime-ownership).
void exerciseOwnershipDeadlockDetection() {
  OwnershipMachine machine(4, 4, 4);
  const uint32_t r0 = machine.addRuntime();
  const uint32_t r1 = machine.addRuntime();
  const uint32_t t0 = machine.registerThread(1);
  const uint32_t t1 = machine.registerThread(2);
  RW_ASSERT(r0 != OwnershipMachine::kNone && r1 != OwnershipMachine::kNone);
  RW_ASSERT(t0 != OwnershipMachine::kNone && t1 != OwnershipMachine::kNone);

  RW_ASSERT(machine.apply(OwnershipEvent::Acquire, t0, r0).outcome == AcquireOutcome::Acquired);
  RW_ASSERT(machine.apply(OwnershipEvent::Acquire, t1, r1).outcome == AcquireOutcome::Acquired);
  // Reentry on the owning thread is allowed and does not block.
  RW_ASSERT(machine.apply(OwnershipEvent::Acquire, t0, r0).outcome == AcquireOutcome::Reentered);
  RW_ASSERT(machine.depth(r0) == 2);

  // t0 arms a wait on r1 (no cycle yet) ...
  RW_ASSERT(machine.apply(OwnershipEvent::Acquire, t0, r1).outcome == AcquireOutcome::Wait);
  RW_ASSERT(machine.waitingThreadCount() == 1);
  // ... and t1's wait on r0 would close the cycle: fail fast, never block.
  RW_ASSERT(machine.apply(OwnershipEvent::Acquire, t1, r0).outcome ==
            AcquireOutcome::WouldDeadlock);
  RW_ASSERT(machine.deadlocks() == 1);
  RW_ASSERT(machine.waitingOn(t1) == OwnershipMachine::kNone);

  // t1 releases r1: t0's waiter can now be promoted by WakeWaiter.
  RW_ASSERT(machine.apply(OwnershipEvent::Release, t1, r1).accepted);
  RW_ASSERT(machine.canWake(t0));
  RW_ASSERT(machine.apply(OwnershipEvent::WakeWaiter, t0, r1).outcome ==
            AcquireOutcome::Acquired);
  RW_ASSERT(machine.owner(r1) == t0);

  // Release everything, then destroy: a waiter observes Destroyed, never blocks.
  RW_ASSERT(machine.apply(OwnershipEvent::Release, t0, r0).accepted);
  RW_ASSERT(machine.apply(OwnershipEvent::Release, t0, r0).accepted);
  RW_ASSERT(machine.apply(OwnershipEvent::Release, t0, r1).accepted);
  RW_ASSERT(machine.apply(OwnershipEvent::Acquire, t1, r0).outcome == AcquireOutcome::Acquired);
  RW_ASSERT(machine.apply(OwnershipEvent::Acquire, t0, r1).outcome == AcquireOutcome::Acquired);
  RW_ASSERT(machine.apply(OwnershipEvent::Release, t1, r0).accepted);
  RW_ASSERT(machine.apply(OwnershipEvent::Release, t0, r1).accepted);
  RW_ASSERT(machine.apply(OwnershipEvent::WakeWaiter, t1, r0).outcome ==
            AcquireOutcome::NotApplicable);
  RW_ASSERT(machine.apply(OwnershipEvent::Acquire, t1, r0).outcome == AcquireOutcome::Acquired);
  RW_ASSERT(machine.apply(OwnershipEvent::Release, t1, r0).accepted);
  RW_ASSERT(machine.apply(OwnershipEvent::Destroy, t0, r0).accepted);
  RW_ASSERT(machine.state(r0) == OwnershipState::Destroyed);
  RW_ASSERT(machine.apply(OwnershipEvent::Acquire, t1, r0).outcome ==
            AcquireOutcome::RejectedDestroyed);
  std::printf("  ownership: acquires=%u deadlocks=%u waiting=%u\n", machine.acquires(),
              machine.deadlocks(), machine.waitingThreadCount());
}

// Randomized DST over the runtime modules: scopes, handles, release queue,
// run loop, bundle loader, and the wait-for graph.
struct RuntimeActors {
  HandleTable table{24, 6};
  // The runtime modules own a ranked mutex, so they are held by pointer and
  // re-created (via the real constructors) when a scenario reaches a terminal
  // state.
  std::unique_ptr<ReleaseQueue> queue;
  std::unique_ptr<RunLoop> loop;
  std::unique_ptr<BundleModeLoader> loader;
  FakeBundleSource source;
  FakeBundleEvaluator evaluator;
  ProbeReleaseSink sink;
  CountingFrameRequester requester;
  OwnershipMachine ownership{4, 4, 4};
  std::vector<std::unique_ptr<ProbeTask>> tasks;
  std::vector<std::unique_ptr<CountingBundleJob>> jobs;
  std::vector<ScopeId> scopes;
  std::vector<HandleId> handles;
  uint64_t taskRuns{0};
  uint64_t lockViolations{0};
  uint64_t acceptedJobs{0};
  uint64_t acceptedMicrotasks{0};
  uint64_t acceptedFrames{0};
  uint64_t acceptedFinalizers{0};
  uint64_t acceptedBundleJobs{0};
  uint64_t pushedReleases{0};
  uint64_t overflowReleases{0};
  uint64_t closedRejections{0};
  // Cumulative totals survive module re-creation.
  uint64_t retiredQueueDrained{0};
  uint64_t retiredQueueDropped{0};
  uint64_t retiredQueueRejectedClosed{0};
  uint64_t retiredBundleExecuted{0};
  uint64_t retiredBundleLoads{0};
  uint64_t retiredBundleReloads{0};
  uint64_t retiredBundleDropped{0};

  RuntimeActors()
      : queue(std::make_unique<ReleaseQueue>(32)),
        loop(std::make_unique<RunLoop>(64)),
        loader(std::make_unique<BundleModeLoader>(8)) {
    loop->bindFrameRequester(&requester);
    for (uint32_t i = 0; i < 6; ++i) {
      tasks.push_back(std::make_unique<ProbeTask>(taskRuns, lockViolations));
      jobs.push_back(std::make_unique<CountingBundleJob>(taskRuns, lockViolations));
    }
    for (uint32_t i = 0; i < 4; ++i) {
      RW_ASSERT(ownership.addRuntime() != OwnershipMachine::kNone);
      RW_ASSERT(ownership.registerThread(i + 1) != OwnershipMachine::kNone);
    }
  }
};

void stepHandleTable(Prng& rng, RuntimeActors& actors) {
  switch (rng.uniform(6)) {
    case 0: {
      const ScopeId scope = actors.table.openScope(
          static_cast<OwnershipScopeKind>(rng.uniform(3)));
      if (scope.valid() && actors.scopes.size() < 6) {
        actors.scopes.push_back(scope);
      }
      break;
    }
    case 1: {
      if (actors.scopes.empty()) {
        break;
      }
      const ScopeId scope = actors.scopes[rng.uniform(static_cast<uint32_t>(actors.scopes.size()))];
      const HandleId id =
          actors.table.insert(scope, static_cast<HandleKind>(rng.uniform(5)), rng.next() | 1);
      if (id.valid() && actors.handles.size() < 24) {
        actors.handles.push_back(id);
      }
      break;
    }
    case 2: {
      if (actors.handles.empty()) {
        break;
      }
      const HandleId id = actors.handles[rng.uniform(static_cast<uint32_t>(actors.handles.size()))];
      uint64_t payload = 0;
      const bool live = actors.table.lookup(id, payload);
      if (live) {
        RW_ASSERT(payload != 0);
      }
      break;
    }
    case 3: {
      if (actors.handles.empty()) {
        break;
      }
      const uint32_t index = rng.uniform(static_cast<uint32_t>(actors.handles.size()));
      ReleasedHandle released{};
      if (actors.table.erase(actors.handles[index], released)) {
        assertNoCoreLockHeldForJsi();
        RW_ASSERT(released.payloadId != 0);
        actors.handles[index] = actors.handles.back();
        actors.handles.pop_back();
      }
      break;
    }
    case 4: {
      if (actors.scopes.empty()) {
        break;
      }
      const uint32_t index = rng.uniform(static_cast<uint32_t>(actors.scopes.size()));
      std::vector<ReleasedHandle> released;
      released.reserve(24);
      if (actors.table.closeScope(actors.scopes[index], released)) {
        for (const ReleasedHandle& handle : released) {
          assertNoCoreLockHeldForJsi();
          RW_ASSERT(handle.payloadId != 0);
        }
        actors.scopes[index] = actors.scopes.back();
        actors.scopes.pop_back();
      }
      break;
    }
    case 5: {
      // Forged handle: must be rejected by the generation check.
      if (actors.handles.empty()) {
        break;
      }
      HandleId forged = actors.handles[rng.uniform(static_cast<uint32_t>(actors.handles.size()))];
      forged.generation += 1;
      uint64_t payload = 0;
      (void)actors.table.lookup(forged, payload);
      break;
    }
    default:
      RW_UNREACHABLE();
  }
}

void stepReleaseQueue(Prng& rng, RuntimeActors& actors) {
  switch (rng.uniform(3)) {
    case 0: {
      const ReleasePushResult result =
          actors.queue->push(ReleaseItem{rng.next(), rng.uniform(4),
                                         static_cast<HandleKind>(rng.uniform(5))});
      switch (result) {
        case ReleasePushResult::EnqueuedWake:
        case ReleasePushResult::EnqueuedNoWake:
          actors.pushedReleases += 1;
          break;
        case ReleasePushResult::DroppedOverflow:
          actors.overflowReleases += 1;
          break;
        case ReleasePushResult::DroppedClosed:
          actors.closedRejections += 1;
          break;
      }
      break;
    }
    case 1: {
      const uint32_t released = actors.queue->drain(actors.sink);
      RW_ASSERT(released <= actors.queue->capacity());
      RW_ASSERT(actors.sink.lockViolations == 0);
      break;
    }
    case 2: {
      if (rng.uniform(8) == 0) {
        actors.queue->close();
        RW_ASSERT(actors.queue->state() == ReleaseQueueState::Closed);
        RW_ASSERT(actors.queue->pendingCount() == 0);
        // Every accepted push was either released or discarded with the runtime.
        RW_ASSERT(actors.queue->drainedCount() + actors.queue->droppedCount() ==
                  actors.pushedReleases);
        actors.retiredQueueDrained += actors.queue->drainedCount();
        actors.retiredQueueDropped += actors.queue->droppedCount();
        actors.retiredQueueRejectedClosed += actors.queue->rejectedClosedCount();
        actors.queue = std::make_unique<ReleaseQueue>(32);
        actors.pushedReleases = 0;
        actors.overflowReleases = 0;
        actors.closedRejections = 0;
        actors.sink = ProbeReleaseSink{};
      }
      break;
    }
    default:
      RW_UNREACHABLE();
  }
}

void stepRunLoop(Prng& rng, RuntimeActors& actors) {
  switch (rng.uniform(9)) {
    case 0:
      if (actors.loop->scheduleJob(*actors.tasks[rng.uniform(6)])) {
        actors.acceptedJobs += 1;
      }
      break;
    case 1:
      if (actors.loop->queueMicrotask(*actors.tasks[rng.uniform(6)])) {
        actors.acceptedMicrotasks += 1;
      }
      break;
    case 2:
      if (actors.loop->requestAnimationFrame(*actors.tasks[rng.uniform(6)])) {
        actors.acceptedFrames += 1;
      }
      break;
    case 3:
      if (actors.loop->requestAnimationFrameFinalizer(*actors.tasks[rng.uniform(6)])) {
        actors.acceptedFinalizers += 1;
      }
      break;
    case 4:
      (void)actors.loop->runOneJob();
      break;
    case 5:
      (void)actors.loop->runFrame();
      break;
    case 6:
      (void)actors.loop->runAvailableWork(4);
      break;
    case 7:
      if (rng.uniform(4) == 0) {
        (void)actors.loop->halt();
      }
      break;
    case 8:
      if (actors.loop->state() == RunLoopState::Halted) {
        actors.loop = std::make_unique<RunLoop>(64);
        actors.loop->bindFrameRequester(&actors.requester);
        actors.acceptedJobs = 0;
        actors.acceptedMicrotasks = 0;
        actors.acceptedFrames = 0;
        actors.acceptedFinalizers = 0;
      }
      break;
    default:
      RW_UNREACHABLE();
  }
  RW_ASSERT(actors.loop->executedJobs() <= actors.acceptedJobs);
  RW_ASSERT(actors.loop->executedMicrotasks() <= actors.acceptedMicrotasks);
  RW_ASSERT(actors.lockViolations == 0);
}

void stepBundleLoader(Prng& rng, RuntimeActors& actors) {
  switch (rng.uniform(6)) {
    case 0:
      if (actors.loader->enqueueJob(*actors.jobs[rng.uniform(6)])) {
        actors.acceptedBundleJobs += 1;
      }
      break;
    case 1:
      (void)actors.loader->load(actors.source, actors.evaluator);
      break;
    case 2:
      (void)actors.loader->reload(actors.source, actors.evaluator);
      break;
    case 3:
      actors.loader->runQueuedJobs(8);
      break;
    case 4:
      if (rng.uniform(8) == 0) {
        (void)actors.loader->abortAndDestroy(&actors.evaluator);
        actors.retiredBundleExecuted += actors.loader->executedJobs();
        actors.retiredBundleLoads += actors.loader->loadCount();
        actors.retiredBundleReloads += actors.loader->reloadCount();
        actors.retiredBundleDropped += actors.loader->droppedJobs();
        actors.loader = std::make_unique<BundleModeLoader>(8);
        actors.acceptedBundleJobs = 0;
      }
      break;
    case 5:
      RW_ASSERT(actors.loader->state() != BundleModeState::Destroyed ||
                actors.loader->queuedJobs() == 0);
      break;
    default:
      RW_UNREACHABLE();
  }
  RW_ASSERT(actors.loader->executedJobs() <= actors.acceptedBundleJobs);
  RW_ASSERT(actors.lockViolations == 0);
}

void stepOwnershipGraph(Prng& rng, RuntimeActors& actors) {
  const uint32_t runtime = rng.uniform(4);
  const uint32_t thread = rng.uniform(4);
  switch (rng.uniform(4)) {
    case 0:
      (void)actors.ownership.apply(OwnershipEvent::Acquire, thread, runtime);
      break;
    case 1:
      if (actors.ownership.canWake(thread)) {
        (void)actors.ownership.apply(OwnershipEvent::WakeWaiter, thread, runtime);
      }
      break;
    case 2:
      (void)actors.ownership.apply(OwnershipEvent::Release, thread, runtime);
      break;
    case 3:
      if (rng.uniform(32) == 0) {
        (void)actors.ownership.apply(OwnershipEvent::Destroy, thread, runtime);
      }
      break;
    default:
      RW_UNREACHABLE();
  }
}

void verifyLockRanking() {
  RankedMutex m1(LockRank::RuntimeLifecycle);
  RankedMutex m2(LockRank::ViewOverlay);
  assertNoCoreLockHeldForJsi();
  {
    ScopedLock g1(m1);
    ScopedLock g2(m2);
    RW_ASSERT(tlsCoreLockDepth == 2);
  }
  RW_ASSERT(tlsCoreLockDepth == 0);
  assertNoCoreLockHeldForJsi();
}

class DstMockAdapter final : public RNAdapter {
 public:
  void applyPropsOverlay(const std::vector<std::pair<ViewHandle, PropMap>>& batch) override {
    assertNoCoreLockHeldForJsi();
    appliedUpdates += batch.size();
  }
  void scheduleFrame() override { scheduledFrames += 1; }
  MeasuredRect measure(int32_t) override { return MeasuredRect{}; }
  void scrollTo(int32_t, double, double, bool) override {}
  void dispatchCommand(int32_t, const std::string&, const PropList&) override {}
  void removeDetachedView(int32_t tag) override {
    assertNoCoreLockHeldForJsi();
    removedTags[tag] += 1;
    RW_ASSERT(removedTags[tag] == 1);
  }
  uint64_t appliedUpdates{0};
  uint64_t scheduledFrames{0};
  std::unordered_map<int32_t, uint32_t> removedTags{};
};

void exerciseReanimatedEngine() {
  using namespace reanimated_core::reanimated;
  DstMockAdapter adapter;
  ReanimatedEngine engine(adapter);

  const ViewHandle v1 = engine.overlay().mountView(10);
  const ViewHandle v2 = engine.overlay().mountView(20);
  RW_ASSERT(v1.valid() && v2.valid());

  // Mapper fault isolation: throwing mapper faults while sibling succeeds.
  const uint64_t badId = engine.mappers().registerMapper(1, 0, []() {
    throw std::runtime_error("intentional mapper fault");
  });
  const uint64_t goodId = engine.mappers().registerMapper(1, 1, [&]() {
    PropMap props;
    props.emplace("opacity", PropValue(0.5));
    RW_ASSERT(engine.overlay().stageProps(v1, std::move(props)));
  });
  RW_ASSERT(badId != 0 && goodId != 0);

  // CSS transition + mid-flight interruption.
  CssTransitionSpec cssSpec{};
  cssSpec.view = v2;
  cssSpec.property = "translateX";
  cssSpec.initialValue = 0.0;
  cssSpec.targetValue = 100.0;
  cssSpec.durationMs = 200.0;
  cssSpec.timing.kind = CssTimingKind::Linear;
  RW_ASSERT(engine.css().startOrInterruptTransition(cssSpec, 0.0));

  // Layout exiting ownership.
  RW_ASSERT(engine.layout().mountView(30, false));
  RW_ASSERT(engine.layout().startExiting(30, 0.0, 100.0));

  const FrameTickSummary tick1 = engine.onFrameTick(100.0);
  RW_ASSERT(tick1.mappersSucceeded == 1);
  RW_ASSERT(engine.mappers().isFaulted(badId));
  RW_ASSERT(!engine.mappers().isFaulted(goodId));
  RW_ASSERT(tick1.viewsFlushed == 2);
  RW_ASSERT(tick1.detachedViewsRemoved == 1);

  double midVal = -1.0;
  RW_ASSERT(engine.css().currentValue(20, "translateX", &midVal));
  RW_ASSERT(midVal > 49.0 && midVal < 51.0);

  // Interrupt from ~50 -> 0 over 100ms; at t=150ms must be ~25 (never jumping to 0).
  cssSpec.targetValue = 0.0;
  cssSpec.durationMs = 100.0;
  RW_ASSERT(engine.css().startOrInterruptTransition(cssSpec, 100.0));
  (void)engine.onFrameTick(150.0);
  RW_ASSERT(engine.css().currentValue(20, "translateX", &midVal));
  RW_ASSERT(midVal > 24.0 && midVal < 26.0);

  // Settled recommit preservation + stale drop on unmount.
  RW_ASSERT(engine.overlay().settleView(v1));
  PropMap preserved;
  RW_ASSERT(engine.overlay().onReactCommit(10, &preserved));
  RW_ASSERT(preserved.count("opacity") == 1);
  RW_ASSERT(engine.overlay().unmountView(10));
  RW_ASSERT(!engine.overlay().stageProps(v1, PropMap{{"opacity", PropValue(1.0)}}));
  RW_ASSERT(engine.overlay().stats().droppedStaleCount >= 1);
  std::printf("  reanimated-engine: flushed=%llu removed=%zu staleDrops=%llu\n",
              static_cast<unsigned long long>(adapter.appliedUpdates),
              adapter.removedTags.size(),
              static_cast<unsigned long long>(engine.overlay().stats().droppedStaleCount));
}

} // namespace

int main(int argc, char** argv) {
  uint64_t seed = 1;
  uint64_t steps = 100000;

  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
      seed = std::strtoull(argv[++i], nullptr, 10);
    } else if (std::strcmp(argv[i], "--steps") == 0 && i + 1 < argc) {
      steps = std::strtoull(argv[++i], nullptr, 10);
    }
  }

  verifyLockRanking();
  verifyIllegalTransitions();
  exerciseHandleTable();
  exerciseReleaseQueue();
  exerciseRunLoop();
  exerciseBundleModeLoader();
  exerciseOwnershipDeadlockDetection();
  exerciseReanimatedEngine();

  Prng rng(seed);
  BundleModeMachine bundleSm(8);
  ViewOverlayMachine overlaySm;
  LayoutAnimationMachine layoutSm;
  MapperLifecycleMachine mapperSm;
  CssTransitionMachine cssSm;
  AsyncCallMachine asyncCallSm;
  ReleaseQueueMachine releaseSm(16);
  RunLoopMachine runLoopSm(16);
  RuntimeLifecycleMachine workerLifecycleSm(RuntimeKind::Worker, 16);
  RuntimeLifecycleMachine uiLifecycleSm(RuntimeKind::UI, 16);
  RuntimeLifecycleMachine rnLifecycleSm(RuntimeKind::RN, 16);
  OwnershipMachine ownershipSm(4, 4, 4);
  ShareableHostMachine shareableSm(8, 1);
  RuntimeActors actors;

  for (uint32_t i = 0; i < 4; ++i) {
    RW_ASSERT(ownershipSm.addRuntime() != OwnershipMachine::kNone);
    RW_ASSERT(ownershipSm.registerThread(i + 1) != OwnershipMachine::kNone);
  }

  for (uint64_t step = 0; step < steps; ++step) {
    switch (rng.uniform(18)) {
      case 0: stepBundleMode(rng, bundleSm); break;
      case 1: stepViewOverlay(rng, overlaySm); break;
      case 2: stepLayoutAnimation(rng, layoutSm); break;
      case 3: stepMapper(rng, mapperSm); break;
      case 4: stepCssTransition(rng, cssSm); break;
      case 5: stepAsyncCall(rng, asyncCallSm); break;
      case 6: stepReleaseQueueMachine(rng, releaseSm); break;
      case 7: stepRunLoopMachine(rng, runLoopSm); break;
      case 8: stepRuntimeLifecycle(rng, workerLifecycleSm); break;
      case 9: stepRuntimeLifecycle(rng, uiLifecycleSm); break;
      case 10: stepRuntimeLifecycle(rng, rnLifecycleSm); break;
      case 11: stepOwnership(rng, ownershipSm, 4, 4); break;
      case 12: stepShareableHost(rng, shareableSm); break;
      case 13: stepHandleTable(rng, actors); break;
      case 14: stepReleaseQueue(rng, actors); break;
      case 15: stepRunLoop(rng, actors); break;
      case 16: stepBundleLoader(rng, actors); break;
      case 17: stepOwnershipGraph(rng, actors); break;
      default: RW_UNREACHABLE();
    }
  }

  // Drain whatever the randomized phase left behind, then assert quiescence.
  (void)actors.loop->runAvailableWork(kMaxRunLoopSteps);
  const uint32_t drained = actors.queue->drain(actors.sink);
  RW_ASSERT(drained <= actors.queue->capacity());
  RW_ASSERT(actors.sink.lockViolations == 0);
  RW_ASSERT(actors.lockViolations == 0);

  std::printf(
      "DST OK: seed=%llu steps=%llu staleDrops=%llu mapperRuns=%u "
      "handleScopes=%u handleLive=%u\n",
      static_cast<unsigned long long>(seed), static_cast<unsigned long long>(steps),
      static_cast<unsigned long long>(overlaySm.droppedStaleCount()), mapperSm.runCount(),
      actors.table.openScopeCount(), actors.table.liveHandleCount());
  const uint64_t queueDrained = actors.retiredQueueDrained + actors.queue->drainedCount();
  const uint64_t queueDropped = actors.retiredQueueDropped + actors.queue->droppedCount();
  const uint64_t queueRejected =
      actors.retiredQueueRejectedClosed + actors.queue->rejectedClosedCount();
  const uint64_t bundleExecuted =
      actors.retiredBundleExecuted + actors.loader->executedJobs();
  const uint64_t bundleLoads = actors.retiredBundleLoads + actors.loader->loadCount();
  const uint64_t bundleReloads = actors.retiredBundleReloads + actors.loader->reloadCount();
  const uint64_t bundleDropped = actors.retiredBundleDropped + actors.loader->droppedJobs();

  // Negative space: the randomized phase must actually exercise every module.
  RW_ASSERT(actors.taskRuns > 0);
  RW_ASSERT(actors.table.releasedCount() > 0);
  RW_ASSERT(queueDrained > 0);
  RW_ASSERT(bundleLoads > 0);
  RW_ASSERT(actors.ownership.acquires() > 0);
  RW_ASSERT(actors.evaluator.installed >= bundleLoads);

  std::printf(
      "DST OK: taskRuns=%llu queueDrained=%llu queueDropped=%llu queueRejectedClosed=%llu "
      "handleReleased=%llu\n",
      static_cast<unsigned long long>(actors.taskRuns),
      static_cast<unsigned long long>(queueDrained),
      static_cast<unsigned long long>(queueDropped),
      static_cast<unsigned long long>(queueRejected),
      static_cast<unsigned long long>(actors.table.releasedCount()));
  std::printf(
      "DST OK: bundleExecuted=%llu bundleLoads=%llu bundleReloads=%llu bundleDropped=%llu "
      "ownershipAcquires=%u ownershipDeadlocks=%u\n",
      static_cast<unsigned long long>(bundleExecuted),
      static_cast<unsigned long long>(bundleLoads),
      static_cast<unsigned long long>(bundleReloads),
      static_cast<unsigned long long>(bundleDropped), actors.ownership.acquires(),
      actors.ownership.deadlocks());
  return 0;
}
