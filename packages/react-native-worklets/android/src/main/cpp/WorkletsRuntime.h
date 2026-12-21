#pragma once

// The live Worklet Runtimes of the Android bridge (P1, P3, P5).
//
// Two shapes exist:
//
//   * `UiRuntimeHost` owns the UI runtime, which lives on the Android main
//     thread. Its work is a core `RunLoop` (bounded job/microtask/frame queues -
//     the same state machine the TLA+ spec describes), drained at the next main
//     Looper turn and, for frame callbacks, at the next Choreographer vsync.
//   * `WorkerRuntimeHost` owns one dedicated thread per Worklet Runtime. Jobs are
//     queued to that thread and executed inside its `GuardedRuntime`, so two
//     threads can never be inside the same Hermes runtime at once.
//
// Both hosts are entered only through `GuardedRuntime::acquire()`, which is what
// gives the "at most one thread inside a runtime" guarantee and the cross-runtime
// deadlock detection of the core. No core lock is ever held across user code
// (P5): the run loop drops its lock before it runs a task.
//
// A synchronous call from another thread posts a job and waits on a bounded
// `SyncWaiter`. These waiters are the platform-level counterpart of the core's
// wait-for graph: they let the engine refuse a wait that would close a cycle
// between the Android main thread and the React Native JS thread instead of
// hanging both.

#include <jsi/jsi.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "WorkletsCodec.h"
#include "WorkletsCommon.h"
#include "WorkletsSerializable.h"
#include "reanimated_core/Assert.h"
#include "reanimated_core/Frame/Frame.h"
#include "reanimated_core/Runtime/JsiGuardedRuntime.h"
#include "reanimated_core/Runtime/RunLoop.h"
#include "reanimated_core/ThreadSafety.h"

namespace rnw {

class WorkletsEngine;

// The result of a synchronous cross-runtime call. The value travels as an
// immutable Frame, because it is produced in one runtime and consumed in another.
struct SyncOutcome {
  bool ok{false};
  std::string error;
  std::shared_ptr<const reanimated_core::Frame> frame;
};

// The body of a synchronous call: it runs inside the callee runtime and writes its
// result into the outcome.
using SyncBody = std::function<void(facebook::jsi::Runtime&, SyncOutcome&)>;

// One blocking rendezvous: `complete` runs on the callee thread, `wait` on the
// caller thread. Both are bounded.
class SyncWaiter {
 public:
  SyncWaiter() = default;
  ~SyncWaiter() = default;

  SyncWaiter(const SyncWaiter&) = delete;
  SyncWaiter& operator=(const SyncWaiter&) = delete;

  void complete(SyncOutcome outcome);
  // Returns false when the budget expired; the call is then abandoned, never
  // retried (a retry would double-execute user code).
  bool wait(uint32_t timeoutMs);

  [[nodiscard]] SyncOutcome outcome() const;

 private:
  mutable std::mutex mu_;
  std::condition_variable cv_;
  bool done_{false};
  SyncOutcome outcome_{};
};

// A bounded job queue with a blocking pop, used by worker runtimes.
class BlockingJobQueue {
 public:
  using Job = std::function<void(facebook::jsi::Runtime&)>;

  explicit BlockingJobQueue(uint32_t bound = kMaxWorkerQueueJobs);
  ~BlockingJobQueue() = default;

  BlockingJobQueue(const BlockingJobQueue&) = delete;
  BlockingJobQueue& operator=(const BlockingJobQueue&) = delete;

  bool push(Job job);
  // Blocks until a job is queued, `halt()` was called, or the budget expired.
  bool pop(Job& jobOut, uint32_t timeoutMs);
  void halt();
  [[nodiscard]] bool halted() const;
  [[nodiscard]] uint32_t size() const;

 private:
  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::deque<Job> jobs_;
  uint32_t bound_{kMaxWorkerQueueJobs};
  bool halted_{false};
};

// The kinds of task a UI runtime accepts. The core run loop's four queues are
// the only ones (P1: the run loop state machine owns the ordering).
enum class TaskSlot : uint8_t { Job, Microtask, Frame, FrameFinalizer };

// The UI runtime: Android main thread, core RunLoop, Choreographer frame source.
class UiRuntimeHost final : public reanimated_core::FrameRequester {
 public:
  UiRuntimeHost();
  ~UiRuntimeHost() override;

  UiRuntimeHost(const UiRuntimeHost&) = delete;
  UiRuntimeHost& operator=(const UiRuntimeHost&) = delete;

  // Creates the Hermes runtime and its guarded wrapper, then runs `onReady` on
  // the main thread with the runtime owned (globals + module proxy). MUST run on
  // the Android main thread: the Choreographer comes from the calling Looper.
  bool start(std::function<void(facebook::jsi::Runtime&)> onReady);
  // Tears the runtime down. MUST run on the Android main thread.
  void stop();

  // Queues work for the UI runtime and wakes the main Looper.
  bool postJob(std::function<void(facebook::jsi::Runtime&)> job);
  // Registers a callback for the next frame.
  bool postFrame(std::function<void(facebook::jsi::Runtime&)> callback);
  // Registers a callback for the end of the next frame.
  bool postFrameFinalizer(std::function<void(facebook::jsi::Runtime&)> callback);
  // Queues a microtask: it drains at the end of the current job or frame.
  bool postMicrotask(std::function<void(facebook::jsi::Runtime&)> job);

  // Runs everything that is due. Android main thread only. `frameDue` is true when
  // the call comes from the Choreographer vsync, so frame callbacks run at the
  // frame boundary instead of at an arbitrary Looper turn.
  void drain(bool frameDue);

  // Synchronous call from another thread; bounded by kSyncWaitTimeoutMs.
  SyncOutcome runSync(SyncBody body);

  // Executes `fn` while holding `guarded_->acquire()` (TLA+ OwnershipMachine).
  void withGuardedRuntime(void (*fn)(facebook::jsi::Runtime&, void*), void* ctx);

  // reanimated_core::FrameRequester (called with no core lock held, P5).
  void requestPlatformFrame() override;

  [[nodiscard]] RuntimeContext& context() noexcept { return context_; }
  [[nodiscard]] bool running() const noexcept { return running_.load(std::memory_order_acquire); }
  // Pause/resume UI frame & timer execution when host is backgrounded with no
  // active Headless JS tasks.
  void setPaused(bool paused);
  [[nodiscard]] bool isPaused() const noexcept { return paused_.load(std::memory_order_acquire); }
  [[nodiscard]] bool paused() const noexcept { return paused_.load(std::memory_order_acquire); }
  [[nodiscard]] bool onMainThread() const noexcept;
  [[nodiscard]] reanimated_core::RunLoop& runLoop() noexcept { return runLoop_; }
  [[nodiscard]] facebook::jsi::Runtime* activeRuntime() const noexcept { return activeRuntime_; }
  [[nodiscard]] uint64_t executedJobs() const noexcept {
    return executedJobs_.load(std::memory_order_acquire);
  }

 private:
  // A run loop task that deletes itself once it ran: the core run loop owns raw
  // pointers, so exactly one side may own the storage.
  class Task final : public reanimated_core::RunLoopTask {
   public:
    Task(UiRuntimeHost& host, std::function<void(facebook::jsi::Runtime&)> fn)
        : host_(host), fn_(std::move(fn)) {}
    void run() override;

   private:
    UiRuntimeHost& host_;
    std::function<void(facebook::jsi::Runtime&)> fn_;
  };

  bool enqueueTask(std::function<void(facebook::jsi::Runtime&)> fn, TaskSlot slot);
  void wakeMainLooper();
  bool armChoreographerFrame();
  bool runFrameCallbacks();
  void runDueWork();
  static void choreographerCallback(long frameTimeNanos, void* data);

  std::unique_ptr<facebook::jsi::Runtime> runtime_;
  std::unique_ptr<reanimated_core::GuardedRuntime> guarded_;
  reanimated_core::RunLoop runLoop_{reanimated_core::kMaxRunLoopEvents};
  RuntimeContext context_;
  std::atomic<bool> running_{false};
  std::atomic<bool> paused_{false};
  std::atomic<bool> frameArmed_{false};
  std::atomic<uint64_t> executedJobs_{0};
  // Set while this thread owns the guarded runtime, so a queued task can reach it
  // without acquiring again (the run loop already holds the runtime for the whole
  // drain, and `GuardedRuntime::Access` is reentrant on its owner thread).
  facebook::jsi::Runtime* activeRuntime_{nullptr};
  void* choreographer_{nullptr};
  std::thread::id mainThreadId_{};
};

// One Worklet Runtime on its own dedicated thread.
class WorkerRuntimeHost final {
 public:
  WorkerRuntimeHost(uint32_t runtimeId,
                    std::string name,
                    bool enableEventLoop,
                    bool abortable,
                    bool enableNetworking = true);
  ~WorkerRuntimeHost();

  WorkerRuntimeHost(const WorkerRuntimeHost&) = delete;
  WorkerRuntimeHost& operator=(const WorkerRuntimeHost&) = delete;

  // Starts the thread and waits (bounded) until its runtime is ready. `onReady`
  // runs on the worker thread with the runtime owned (globals, proxy,
  // initializer) before any queued job is executed.
  bool start(std::function<void(facebook::jsi::Runtime&)> onReady,
             std::string* errorOut = nullptr);
  // Aborts the runtime. Only an `abortable` runtime may be aborted.
  bool abort();

  bool postJob(std::function<void(facebook::jsi::Runtime&)> job);
  SyncOutcome runSync(SyncBody body);

  [[nodiscard]] uint32_t runtimeId() const noexcept { return runtimeId_; }
  [[nodiscard]] const std::string& name() const noexcept { return name_; }
  [[nodiscard]] bool alive() const noexcept { return alive_.load(std::memory_order_acquire); }
  [[nodiscard]] bool abortable() const noexcept { return abortable_; }
  [[nodiscard]] bool enableEventLoop() const noexcept { return enableEventLoop_; }
  [[nodiscard]] bool enableNetworking() const noexcept { return enableNetworking_; }
  [[nodiscard]] RuntimeContext& context() noexcept { return context_; }
  [[nodiscard]] uint64_t executedJobs() const noexcept {
    return executedJobs_.load(std::memory_order_acquire);
  }

 private:
  void threadMain(std::shared_ptr<SyncWaiter> ready,
                  std::function<void(facebook::jsi::Runtime&)> onReady);

  uint32_t runtimeId_{0};
  std::string name_;
  bool enableEventLoop_{true};
  bool enableNetworking_{true};
  bool abortable_{false};
  std::atomic<bool> alive_{false};
  std::atomic<bool> abortRequested_{false};
  std::atomic<uint64_t> executedJobs_{0};
  std::thread::id workerThreadId_{};
  BlockingJobQueue queue_{kMaxWorkerQueueJobs};
  std::thread thread_{};
  std::unique_ptr<facebook::jsi::Runtime> runtime_;
  std::unique_ptr<reanimated_core::GuardedRuntime> guarded_;
  RuntimeContext context_;
};

}  // namespace rnw
