#include "reanimated_core/Runtime/ReleaseQueue.h"

namespace reanimated_core {

ReleaseQueue::ReleaseQueue(uint32_t maxItems) : machine_(maxItems) {
  RW_ASSERT(maxItems > 0);
  RW_ASSERT(maxItems <= kMaxReleaseQueueItems);
}

ReleaseQueue::~ReleaseQueue() = default;

ReleasePushResult ReleaseQueue::push(const ReleaseItem& item) RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  const bool wasIdle = machine_.state() == sm::ReleaseQueueState::Idle;
  if (items_.full()) {
    // Bounded queue: drop loudly rather than grow without bound (P2).
    overflowCount_ += 1;
    assertConsistentLocked();
    return ReleasePushResult::DroppedOverflow;
  }
  const bool accepted = machine_.apply(sm::ReleaseQueueEvent::Push);
  if (!accepted) {
    // Closed runtime: the payload is discarded with the runtime.
    rejectedClosedCount_ += 1;
    assertConsistentLocked();
    return ReleasePushResult::DroppedClosed;
  }
  RW_ASSERT(items_.push(item));
  assertConsistentLocked();
  if (wasIdle && machine_.state() == sm::ReleaseQueueState::WakeScheduled) {
    wakeCount_ += 1;
    return ReleasePushResult::EnqueuedWake;
  }
  return ReleasePushResult::EnqueuedNoWake;
}

uint32_t ReleaseQueue::beginDrainLocked() RW_REQUIRES(mu_) {
  uint32_t count = 0;
  while (!items_.empty()) {
    ReleaseItem item{};
    RW_ASSERT(items_.pop(item));
    RW_ASSERT(batch_.push(item));
    count += 1;
  }
  return count;
}

namespace {
// Clears the drainer-only reentrancy flag on every exit path.
struct DrainGuard {
  explicit DrainGuard(bool& draining) : draining_(draining) {
    RW_ASSERT(!draining_);
    draining_ = true;
  }
  ~DrainGuard() { draining_ = false; }
  DrainGuard(const DrainGuard&) = delete;
  DrainGuard& operator=(const DrainGuard&) = delete;

  bool& draining_;
};
} // namespace

uint32_t ReleaseQueue::drain(ReleaseSink& sink) RW_EXCLUDES(mu_) {
  DrainGuard drainGuard(draining_);
  uint32_t released = 0;
  for (uint32_t round = 0; round < kMaxReleaseDrainRounds; ++round) {
    uint32_t batchSize = 0;
    {
      ScopedLock guard(mu_);
      if (!machine_.apply(sm::ReleaseQueueEvent::DrainStart)) {
        assertConsistentLocked();
        return released;
      }
      batchSize = beginDrainLocked();
      RW_ASSERT(batchSize == machine_.inBatch());
      assertConsistentLocked();
    }
    // No core lock is held here: releases may allocate or touch JSI.
    assertNoCoreLockHeldForJsi();
    for (uint32_t i = 0; i < batchSize; ++i) {
      ReleaseItem item{};
      RW_ASSERT(batch_.pop(item));
      sink.onRelease(item);
      assertNoCoreLockHeldForJsi();
      released += 1;
    }
    {
      ScopedLock guard(mu_);
      drainedCount_ += batchSize;
      if (machine_.state() == sm::ReleaseQueueState::Closed) {
        RW_ASSERT(machine_.apply(sm::ReleaseQueueEvent::FinishClosedBatch));
        RW_ASSERT(machine_.apply(sm::ReleaseQueueEvent::DropStaleWake));
      } else {
        RW_ASSERT(machine_.apply(sm::ReleaseQueueEvent::DrainComplete));
      }
      assertConsistentLocked();
    }
  }
  return released;
}

void ReleaseQueue::close() RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  if (machine_.state() == sm::ReleaseQueueState::Closed) {
    return;
  }
  // Discard every pending release: the runtime that owned the payloads is gone.
  droppedCount_ += items_.size();
  items_.clear();
  RW_ASSERT(machine_.apply(sm::ReleaseQueueEvent::Close));
  // Close may land in the middle of a drain (TLA+ FinishClosedBatch) or with a
  // wake already in flight (TLA+ DropStaleWake); both are budgeted cleanups.
  if (machine_.inBatch() > 0) {
    RW_ASSERT(machine_.apply(sm::ReleaseQueueEvent::FinishClosedBatch));
  }
  if (machine_.wakes() > 0) {
    RW_ASSERT(machine_.apply(sm::ReleaseQueueEvent::DropStaleWake));
  }
  assertConsistentLocked();
}

sm::ReleaseQueueState ReleaseQueue::state() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return machine_.state();
}

uint32_t ReleaseQueue::pendingCount() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return items_.size();
}

uint64_t ReleaseQueue::drainedCount() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return drainedCount_;
}

uint64_t ReleaseQueue::droppedCount() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return droppedCount_;
}

uint64_t ReleaseQueue::wakeCount() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return wakeCount_;
}

uint64_t ReleaseQueue::overflowCount() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return overflowCount_;
}

uint64_t ReleaseQueue::rejectedClosedCount() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return rejectedClosedCount_;
}

void ReleaseQueue::assertConsistentLocked() const RW_REQUIRES(mu_) {
  RW_ASSERT(machine_.pending() == items_.size());
  RW_ASSERT(machine_.wakes() == 0 || machine_.state() == sm::ReleaseQueueState::WakeScheduled);
  if (machine_.state() == sm::ReleaseQueueState::Closed) {
    RW_ASSERT(items_.empty());
  }
}

} // namespace reanimated_core
