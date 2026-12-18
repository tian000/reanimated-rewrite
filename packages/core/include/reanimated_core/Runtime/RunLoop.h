#pragma once

#include <cstdint>

#include "reanimated_core/Assert.h"
#include "reanimated_core/CoreLimits.h"
#include "reanimated_core/Runtime/BoundedQueue.h"
#include "reanimated_core/StateMachines/RunLoopMachine.h"
#include "reanimated_core/ThreadSafety.h"

namespace reanimated_core {

// One unit of user work executed by the run loop. run() executes with no core
// lock held (P5) and may re-enter the run loop (schedule a job, queue a
// microtask, request a frame).
class RunLoopTask {
 public:
  virtual ~RunLoopTask() = default;
  virtual void run() = 0;
};

// Platform frame source (CADisplayLink / Choreographer). requestPlatformFrame()
// is always called with no core lock held.
class FrameRequester {
 public:
  virtual ~FrameRequester() = default;
  virtual void requestPlatformFrame() = 0;
};

enum class RunLoopCallbackKind : uint8_t { Job, Microtask, RafCallback, RafFinalizer };

// UI runtime run loop (P1, P5): RunLoopMachine-backed, bounded queues, and every
// user callback executed outside the lock.
class RunLoop {
 public:
  explicit RunLoop(uint32_t maxEvents = kMaxRunLoopEvents);
  ~RunLoop();

  RunLoop(const RunLoop&) = delete;
  RunLoop& operator=(const RunLoop&) = delete;

  void bindFrameRequester(FrameRequester* requester) RW_EXCLUDES(mu_);

  // Enqueue/registration. Rejected after halt and when a bounded queue is full;
  // both are counted (droppedAfterHalt / droppedOverflow), never silent.
  bool scheduleJob(RunLoopTask& task) RW_EXCLUDES(mu_);
  // Microtasks drain at a job/frame boundary (TLA+ DrainOneMicrotask requires the
  // DrainingMicro phase), so one queued while the loop is Idle waits for the next
  // job end rather than running on its own.
  bool queueMicrotask(RunLoopTask& task) RW_EXCLUDES(mu_);
  bool requestAnimationFrame(RunLoopTask& task) RW_EXCLUDES(mu_);
  bool requestAnimationFrameFinalizer(RunLoopTask& task) RW_EXCLUDES(mu_);

  // Owner-thread execution. Returns true when one unit of work was executed.
  bool runOneJob() RW_EXCLUDES(mu_);
  bool runFrame() RW_EXCLUDES(mu_);
  // Runs jobs and frames until no work remains or maxSteps is reached.
  uint32_t runAvailableWork(uint32_t maxSteps = kMaxRunLoopSteps) RW_EXCLUDES(mu_);

  // Halt from Idle: drops every queued callback and never requests a frame again.
  bool halt() RW_EXCLUDES(mu_);

  [[nodiscard]] sm::RunLoopState state() const RW_EXCLUDES(mu_);
  [[nodiscard]] bool hasWork() const RW_EXCLUDES(mu_);
  [[nodiscard]] bool frameRequested() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint32_t queuedJobs() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint32_t queuedMicrotasks() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint32_t queuedFrameCallbacks() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint32_t queuedFrameFinalizers() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t executedJobs() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t executedMicrotasks() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t executedFrameCallbacks() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t executedFrameFinalizers() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t platformFrameRequests() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t deferredFrameRegistrations() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t droppedAfterHalt() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t droppedOverflow() const RW_EXCLUDES(mu_);

  // Negative-space assertion: machine counters and storage agree. Requires the lock.
  void assertConsistentLocked() const RW_REQUIRES(mu_);

 private:
  // Registration helper shared by all four enqueue paths. Requires the lock.
  [[nodiscard]] bool enqueueLocked(RunLoopCallbackKind kind, RunLoopTask* task) RW_REQUIRES(mu_);

  // Pops the next queued job (BeginJob is a single transition). Requires the lock.
  bool beginJobLocked(RunLoopTask*& taskOut) RW_REQUIRES(mu_);
  // Starts the frame phase (single BeginFrame transition). Requires the lock.
  // Returns false when the loop is not Idle or no frame was requested; a caller
  // already inside a frame phase therefore cannot re-enter it.
  bool beginFrameLocked() RW_REQUIRES(mu_);
  // Ends the callback phase; returns true when finalizers must run. Requires lock.
  bool endFrameCallbacksLocked() RW_REQUIRES(mu_);
  // Detaches the current frame's finalizers into the finalizer batch. Requires lock.
  uint32_t beginFinalizersLocked() RW_REQUIRES(mu_);
  // Pops one microtask (DrainOneMicrotask is a single transition). Requires lock.
  bool beginMicrotaskLocked(RunLoopTask*& taskOut) RW_REQUIRES(mu_);
  // Re-registers callbacks/finalizers deferred from the frame that just ended.
  [[nodiscard]] bool reapplyDeferredLocked() RW_REQUIRES(mu_);
  // Marks a platform frame request as due. Requires lock.
  [[nodiscard]] bool takeFrameRequestLocked() RW_REQUIRES(mu_);

  // Execute user code with no lock held (P5).
  void runFrameBatch() RW_EXCLUDES(mu_);
  void runFinalizerBatch() RW_EXCLUDES(mu_);
  void drainMicrotasks() RW_EXCLUDES(mu_);
  // Issues the platform frame request outside the lock when one is due.
  void maybeRequestPlatformFrame() RW_EXCLUDES(mu_);

  mutable RankedMutex mu_{LockRank::RuntimeLifecycle};
  sm::RunLoopMachine machine_;
  FixedQueue<RunLoopTask*, kMaxRunLoopJobs> jobs_;
  FixedQueue<RunLoopTask*, kMaxRunLoopMicrotasks> microtasks_;
  FixedQueue<RunLoopTask*, kMaxRafCallbacks> rafCallbacks_;
  FixedQueue<RunLoopTask*, kMaxRafFinalizers> rafFinalizers_;
  // Callbacks deferred out of the frame/finalizer phase they were registered in
  // (EndFrame* clears the machine counter for that phase).
  FixedQueue<RunLoopTask*, kMaxRunLoopDeferredFrames> deferredCallbacks_;
  FixedQueue<RunLoopTask*, kMaxRunLoopDeferredFrames> deferredFinalizers_;
  // Size of the frame / finalizer batch currently executing (machine counters
  // stay at the batch size until EndFrame* clears them).
  uint32_t frameBatchTotal_{0};
  uint32_t finalizerBatchTotal_{0};
  FrameRequester* requester_{nullptr};
  bool platformFrameRequested_{false};
  uint64_t executedJobs_{0};
  uint64_t executedMicrotasks_{0};
  uint64_t executedFrameCallbacks_{0};
  uint64_t executedFrameFinalizers_{0};
  uint64_t platformFrameRequests_{0};
  uint64_t deferredFrameRegistrations_{0};
  uint64_t droppedAfterHalt_{0};
  uint64_t droppedOverflow_{0};
};

} // namespace reanimated_core
