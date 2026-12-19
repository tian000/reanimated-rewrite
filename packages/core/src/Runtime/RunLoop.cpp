#include "reanimated_core/Runtime/RunLoop.h"

namespace reanimated_core {

RunLoop::RunLoop(uint32_t maxEvents) : machine_(maxEvents) {
  RW_ASSERT(maxEvents > 0);
  RW_ASSERT(maxEvents <= kMaxRunLoopEvents);
}

RunLoop::~RunLoop() = default;

void RunLoop::bindFrameRequester(FrameRequester* requester) RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  requester_ = requester;
}

bool RunLoop::scheduleJob(RunLoopTask& task) RW_EXCLUDES(mu_) {
  bool accepted = false;
  {
    ScopedLock guard(mu_);
    accepted = enqueueLocked(RunLoopCallbackKind::Job, &task);
    assertConsistentLocked();
  }
  maybeRequestPlatformFrame();
  return accepted;
}

bool RunLoop::queueMicrotask(RunLoopTask& task) RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  const bool accepted = enqueueLocked(RunLoopCallbackKind::Microtask, &task);
  assertConsistentLocked();
  return accepted;
}

bool RunLoop::requestAnimationFrame(RunLoopTask& task) RW_EXCLUDES(mu_) {
  bool accepted = false;
  {
    ScopedLock guard(mu_);
    accepted = enqueueLocked(RunLoopCallbackKind::RafCallback, &task);
    assertConsistentLocked();
  }
  maybeRequestPlatformFrame();
  return accepted;
}

bool RunLoop::requestAnimationFrameFinalizer(RunLoopTask& task) RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  const bool accepted = enqueueLocked(RunLoopCallbackKind::RafFinalizer, &task);
  assertConsistentLocked();
  return accepted;
}

bool RunLoop::enqueueLocked(RunLoopCallbackKind kind, RunLoopTask* task) RW_REQUIRES(mu_) {
  RW_ASSERT(task != nullptr);
  switch (kind) {
    case RunLoopCallbackKind::Job:
      if (jobs_.full()) {
        droppedOverflow_ += 1;
        return false;
      }
      if (!machine_.apply(sm::RunLoopEvent::EnqueueJob)) {
        droppedAfterHalt_ += 1;
        return false;
      }
      RW_ASSERT(jobs_.push(task));
      return true;
    case RunLoopCallbackKind::Microtask:
      if (microtasks_.full()) {
        droppedOverflow_ += 1;
        return false;
      }
      if (!machine_.apply(sm::RunLoopEvent::EnqueueMicrotask)) {
        droppedAfterHalt_ += 1;
        return false;
      }
      RW_ASSERT(microtasks_.push(task));
      return true;
    case RunLoopCallbackKind::RafCallback:
      // A callback registered from inside the rAF callback or finalizer phase
      // belongs to the NEXT frame: EndFrameCallbacks clears the current frame's
      // callback counter, so queueing it now would silently drop it.
      if (machine_.state() == sm::RunLoopState::RunningFrame ||
          machine_.state() == sm::RunLoopState::RunningFinal) {
        if (deferredCallbacks_.full()) {
          droppedOverflow_ += 1;
          return false;
        }
        RW_ASSERT(deferredCallbacks_.push(task));
        deferredFrameRegistrations_ += 1;
        return true;
      }
      if (rafCallbacks_.full()) {
        droppedOverflow_ += 1;
        return false;
      }
      if (!machine_.apply(sm::RunLoopEvent::RequestAnimFrame)) {
        droppedAfterHalt_ += 1;
        return false;
      }
      RW_ASSERT(rafCallbacks_.push(task));
      return true;
    case RunLoopCallbackKind::RafFinalizer:
      // Same rule for finalizers registered from inside the finalizer phase.
      if (machine_.state() == sm::RunLoopState::RunningFinal) {
        if (deferredFinalizers_.full()) {
          droppedOverflow_ += 1;
          return false;
        }
        RW_ASSERT(deferredFinalizers_.push(task));
        deferredFrameRegistrations_ += 1;
        return true;
      }
      if (rafFinalizers_.full()) {
        droppedOverflow_ += 1;
        return false;
      }
      if (!machine_.apply(sm::RunLoopEvent::RequestAnimFinalizer)) {
        droppedAfterHalt_ += 1;
        return false;
      }
      RW_ASSERT(rafFinalizers_.push(task));
      return true;
  }
  RW_UNREACHABLE();
}

bool RunLoop::beginJobLocked(RunLoopTask*& taskOut) RW_REQUIRES(mu_) {
  if (!machine_.apply(sm::RunLoopEvent::BeginJob)) {
    return false;
  }
  taskOut = nullptr;
  RW_ASSERT(jobs_.pop(taskOut));
  RW_ASSERT(taskOut != nullptr);
  return true;
}

bool RunLoop::beginMicrotaskLocked(RunLoopTask*& taskOut) RW_REQUIRES(mu_) {
  if (machine_.state() != sm::RunLoopState::DrainingMicro) {
    return false;
  }
  if (!machine_.apply(sm::RunLoopEvent::DrainOneMicrotask)) {
    return false;
  }
  taskOut = nullptr;
  RW_ASSERT(microtasks_.pop(taskOut));
  RW_ASSERT(taskOut != nullptr);
  return true;
}

bool RunLoop::runOneJob() RW_EXCLUDES(mu_) {
  RunLoopTask* task = nullptr;
  {
    ScopedLock guard(mu_);
    if (!beginJobLocked(task)) {
      return false;
    }
    assertConsistentLocked();
  }
  // No core lock is held: user code may allocate, touch JSI, or re-enter.
  assertNoCoreLockHeldForJsi();
  task->run();
  assertNoCoreLockHeldForJsi();
  {
    ScopedLock guard(mu_);
    executedJobs_ += 1;
    RW_ASSERT(machine_.apply(sm::RunLoopEvent::EndJob));
    assertConsistentLocked();
  }
  drainMicrotasks();
  maybeRequestPlatformFrame();
  return true;
}

void RunLoop::drainMicrotasks() RW_EXCLUDES(mu_) {
  for (uint32_t step = 0; step < kMaxMicrotasksPerDrain; ++step) {
    RunLoopTask* task = nullptr;
    {
      ScopedLock guard(mu_);
      if (!beginMicrotaskLocked(task)) {
        assertConsistentLocked();
        return;
      }
      assertConsistentLocked();
    }
    assertNoCoreLockHeldForJsi();
    task->run();
    assertNoCoreLockHeldForJsi();
    ScopedLock guard(mu_);
    executedMicrotasks_ += 1;
    assertConsistentLocked();
  }
}

bool RunLoop::beginFrameLocked() RW_REQUIRES(mu_) {
  if (!machine_.apply(sm::RunLoopEvent::BeginFrame)) {
    return false;
  }
  // The frame is being delivered: the platform request is satisfied.
  platformFrameRequested_ = false;
  frameBatchTotal_ = machine_.rafCallbacks();
  RW_ASSERT(frameBatchTotal_ == rafCallbacks_.size());
  return true;
}

void RunLoop::runFrameBatch() RW_EXCLUDES(mu_) {
  for (uint32_t step = 0; step < kMaxRafCallbacks; ++step) {
    RunLoopTask* task = nullptr;
    {
      ScopedLock guard(mu_);
      if (machine_.state() != sm::RunLoopState::RunningFrame) {
        return;
      }
      if (rafCallbacks_.empty()) {
        return;
      }
      RW_ASSERT(rafCallbacks_.pop(task));
      RW_ASSERT(task != nullptr);
      assertConsistentLocked();
    }
    assertNoCoreLockHeldForJsi();
    task->run();
    assertNoCoreLockHeldForJsi();
    ScopedLock guard(mu_);
    executedFrameCallbacks_ += 1;
    assertConsistentLocked();
  }
}

bool RunLoop::endFrameCallbacksLocked() RW_REQUIRES(mu_) {
  if (machine_.state() != sm::RunLoopState::RunningFrame) {
    return false;
  }
  // Every callback of this frame ran; nothing new may be in the live queue
  // because registrations during RunningFrame are deferred.
  RW_ASSERT(rafCallbacks_.empty());
  RW_ASSERT(machine_.rafCallbacks() == frameBatchTotal_);
  frameBatchTotal_ = 0;
  RW_ASSERT(machine_.apply(sm::RunLoopEvent::EndFrameCallbacks));
  if (machine_.state() == sm::RunLoopState::RunningFinal) {
    finalizerBatchTotal_ = machine_.rafFinalizers();
    RW_ASSERT(finalizerBatchTotal_ == rafFinalizers_.size());
    return true;
  }
  return false;
}

void RunLoop::runFinalizerBatch() RW_EXCLUDES(mu_) {
  for (uint32_t step = 0; step < kMaxRafFinalizers; ++step) {
    RunLoopTask* task = nullptr;
    {
      ScopedLock guard(mu_);
      if (machine_.state() != sm::RunLoopState::RunningFinal) {
        return;
      }
      if (rafFinalizers_.empty()) {
        return;
      }
      RW_ASSERT(rafFinalizers_.pop(task));
      RW_ASSERT(task != nullptr);
      assertConsistentLocked();
    }
    assertNoCoreLockHeldForJsi();
    task->run();
    assertNoCoreLockHeldForJsi();
    ScopedLock guard(mu_);
    executedFrameFinalizers_ += 1;
    assertConsistentLocked();
  }
}

bool RunLoop::reapplyDeferredLocked() RW_REQUIRES(mu_) {
  bool any = false;
  while (!deferredCallbacks_.empty()) {
    RunLoopTask* task = nullptr;
    RW_ASSERT(deferredCallbacks_.pop(task));
    if (rafCallbacks_.full() || !machine_.apply(sm::RunLoopEvent::RequestAnimFrame)) {
      droppedOverflow_ += 1;
      continue;
    }
    RW_ASSERT(rafCallbacks_.push(task));
    any = true;
  }
  while (!deferredFinalizers_.empty()) {
    RunLoopTask* task = nullptr;
    RW_ASSERT(deferredFinalizers_.pop(task));
    if (rafFinalizers_.full() || !machine_.apply(sm::RunLoopEvent::RequestAnimFinalizer)) {
      droppedOverflow_ += 1;
      continue;
    }
    RW_ASSERT(rafFinalizers_.push(task));
    any = true;
  }
  return any;
}

bool RunLoop::runFrame() RW_EXCLUDES(mu_) {
  {
    ScopedLock guard(mu_);
    if (!beginFrameLocked()) {
      assertConsistentLocked();
      return false;
    }
    assertConsistentLocked();
  }
  runFrameBatch();
  // Drain microtasks queued by rAF callbacks BEFORE frame finalizers run.
  drainMicrotasks();
  bool hasFinalizers = false;
  {
    ScopedLock guard(mu_);
    hasFinalizers = endFrameCallbacksLocked();
    assertConsistentLocked();
  }
  if (hasFinalizers) {
    runFinalizerBatch();
    ScopedLock guard(mu_);
    RW_ASSERT(rafFinalizers_.empty());
    RW_ASSERT(machine_.rafFinalizers() == finalizerBatchTotal_);
    finalizerBatchTotal_ = 0;
    RW_ASSERT(machine_.apply(sm::RunLoopEvent::EndFrameFinalizers));
    assertConsistentLocked();
  }
  {
    ScopedLock guard(mu_);
    (void)reapplyDeferredLocked();
    assertConsistentLocked();
  }
  drainMicrotasks();
  maybeRequestPlatformFrame();
  return true;
}

uint32_t RunLoop::runAvailableWork(uint32_t maxSteps) RW_EXCLUDES(mu_) {
  uint32_t executed = 0;
  for (uint32_t step = 0; step < maxSteps; ++step) {
    bool frameDue = false;
    bool jobDue = false;
    {
      ScopedLock guard(mu_);
      if (machine_.state() == sm::RunLoopState::Halted) {
        break;
      }
      frameDue = machine_.state() == sm::RunLoopState::Idle && machine_.frameRequested();
      jobDue = machine_.state() == sm::RunLoopState::Idle && machine_.jobs() > 0;
    }
    if (frameDue) {
      if (!runFrame()) {
        break;
      }
      executed += 1;
      continue;
    }
    if (jobDue) {
      if (!runOneJob()) {
        break;
      }
      executed += 1;
      continue;
    }
    bool microtaskPhase = false;
    {
      ScopedLock guard(mu_);
      microtaskPhase = machine_.state() == sm::RunLoopState::DrainingMicro;
    }
    if (microtaskPhase) {
      // A long microtask chain can exceed one bounded drain; continue it here so
      // queued microtasks are never stranded.
      drainMicrotasks();
      executed += 1;
      continue;
    }
    break;
  }
  return executed;
}

bool RunLoop::halt() RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  if (!machine_.apply(sm::RunLoopEvent::Halt)) {
    return false;
  }
  droppedAfterHalt_ += static_cast<uint64_t>(jobs_.size() + microtasks_.size() +
                                             rafCallbacks_.size() + rafFinalizers_.size() +
                                             deferredCallbacks_.size() +
                                             deferredFinalizers_.size());
  jobs_.clear();
  microtasks_.clear();
  rafCallbacks_.clear();
  rafFinalizers_.clear();
  deferredCallbacks_.clear();
  deferredFinalizers_.clear();
  frameBatchTotal_ = 0;
  finalizerBatchTotal_ = 0;
  platformFrameRequested_ = false;
  assertConsistentLocked();
  return true;
}

bool RunLoop::takeFrameRequestLocked() RW_REQUIRES(mu_) {
  if (!machine_.frameRequested() || platformFrameRequested_) {
    return false;
  }
  platformFrameRequested_ = true;
  platformFrameRequests_ += 1;
  return true;
}

void RunLoop::maybeRequestPlatformFrame() RW_EXCLUDES(mu_) {
  FrameRequester* requester = nullptr;
  bool due = false;
  {
    ScopedLock guard(mu_);
    due = takeFrameRequestLocked();
    requester = requester_;
  }
  if (!due) {
    return;
  }
  // Platform frame scheduling is outside the core lock (it may enter Fabric).
  assertNoCoreLockHeldForJsi();
  if (requester != nullptr) {
    requester->requestPlatformFrame();
  }
  assertNoCoreLockHeldForJsi();
}

sm::RunLoopState RunLoop::state() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return machine_.state();
}

bool RunLoop::hasWork() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return machine_.state() != sm::RunLoopState::Halted &&
         (machine_.jobs() > 0 || machine_.microtasks() > 0 || machine_.rafCallbacks() > 0 ||
          machine_.rafFinalizers() > 0 || machine_.frameRequested());
}

bool RunLoop::frameRequested() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return machine_.frameRequested();
}

uint32_t RunLoop::queuedJobs() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return jobs_.size();
}

uint32_t RunLoop::queuedMicrotasks() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return microtasks_.size();
}

uint32_t RunLoop::queuedFrameCallbacks() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return machine_.rafCallbacks();
}

uint32_t RunLoop::queuedFrameFinalizers() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return machine_.rafFinalizers();
}

uint64_t RunLoop::executedJobs() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return executedJobs_;
}

uint64_t RunLoop::executedMicrotasks() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return executedMicrotasks_;
}

uint64_t RunLoop::executedFrameCallbacks() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return executedFrameCallbacks_;
}

uint64_t RunLoop::executedFrameFinalizers() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return executedFrameFinalizers_;
}

uint64_t RunLoop::platformFrameRequests() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return platformFrameRequests_;
}

uint64_t RunLoop::deferredFrameRegistrations() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return deferredFrameRegistrations_;
}

uint64_t RunLoop::droppedAfterHalt() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return droppedAfterHalt_;
}

uint64_t RunLoop::droppedOverflow() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return droppedOverflow_;
}

void RunLoop::assertConsistentLocked() const RW_REQUIRES(mu_) {
  RW_ASSERT(machine_.jobs() == jobs_.size());
  RW_ASSERT(machine_.microtasks() == microtasks_.size());
  if (machine_.state() == sm::RunLoopState::RunningFrame) {
    // Callbacks of the current frame stay in the live queue while they run; the
    // machine counter is the frame's total, so it never disagrees with storage.
    RW_ASSERT(machine_.rafCallbacks() == frameBatchTotal_);
    RW_ASSERT(rafCallbacks_.size() <= frameBatchTotal_);
  } else {
    RW_ASSERT(machine_.rafCallbacks() == rafCallbacks_.size());
  }
  if (machine_.state() == sm::RunLoopState::RunningFinal) {
    RW_ASSERT(machine_.rafFinalizers() == finalizerBatchTotal_);
    RW_ASSERT(rafFinalizers_.size() <= finalizerBatchTotal_);
  } else {
    RW_ASSERT(machine_.rafFinalizers() == rafFinalizers_.size());
  }
  if (machine_.state() == sm::RunLoopState::Halted) {
    RW_ASSERT(jobs_.empty());
    RW_ASSERT(microtasks_.empty());
    RW_ASSERT(rafCallbacks_.empty());
    RW_ASSERT(rafFinalizers_.empty());
    RW_ASSERT(deferredCallbacks_.empty());
    RW_ASSERT(deferredFinalizers_.empty());
    RW_ASSERT(!platformFrameRequested_);
  }
  RW_ASSERT(!platformFrameRequested_ || machine_.frameRequested());
}

} // namespace reanimated_core
