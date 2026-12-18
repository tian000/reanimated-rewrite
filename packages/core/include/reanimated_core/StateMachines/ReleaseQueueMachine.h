#pragma once

#include <cstdint>

#include "reanimated_core/Assert.h"
#include "reanimated_core/CoreLimits.h"

namespace reanimated_core::sm {

// 1:1 mirror of specs/release-queue/ReleaseQueue.tla (P1, P3).
//
// Cross-runtime handle release queue with wake coalescing. Any thread may push
// a release item for a target runtime; at most one wake callback is scheduled
// at a time. The owner thread copies items out under the lock, processes them
// with the lock released, then re-checks the queue.
enum class ReleaseQueueState : uint8_t {
  Idle,
  WakeScheduled,
  Draining,
  Closed,
};

enum class ReleaseQueueEvent : uint8_t {
  Push,               // any thread enqueues one release item
  DrainStart,         // owner thread takes all pending items
  DrainComplete,      // owner thread finished the batch outside the lock
  DropStaleWake,      // wake delivered after Close
  FinishClosedBatch,  // drain finished after Close
  Close,              // runtime destroyed: discard everything pending
};

class ReleaseQueueMachine {
 public:
  explicit ReleaseQueueMachine(uint32_t maxPushes = kMaxReleaseQueueItems) noexcept
      : maxPushes_(maxPushes) {
    RW_ASSERT(maxPushes_ > 0);
  }

  [[nodiscard]] ReleaseQueueState state() const noexcept { return state_; }
  [[nodiscard]] uint32_t pending() const noexcept { return pending_; }
  [[nodiscard]] uint32_t inBatch() const noexcept { return inBatch_; }
  [[nodiscard]] uint32_t wakes() const noexcept { return wakes_; }
  [[nodiscard]] uint32_t pushes() const noexcept { return pushes_; }
  [[nodiscard]] uint32_t maxPushes() const noexcept { return maxPushes_; }
  [[nodiscard]] bool closed() const noexcept { return state_ == ReleaseQueueState::Closed; }

  bool apply(ReleaseQueueEvent event) noexcept {
    bool accepted = false;
    switch (event) {
      case ReleaseQueueEvent::Push:
        // TLA+ bounds pushes with MaxPushes only to keep TLC's state space
        // finite; the C++ counter saturates at the same bound (TypeOK) while a
        // live runtime keeps accepting releases.
        if (state_ != ReleaseQueueState::Closed) {
          if (pushes_ < maxPushes_) {
            pushes_ += 1;
          }
          // Caller guarantees capacity (ReleaseQueue rejects a full queue).
          RW_ASSERT(pending_ < maxPushes_);
          pending_ += 1;
          if (state_ == ReleaseQueueState::Idle) {
            state_ = ReleaseQueueState::WakeScheduled;
            wakes_ = 1;
          }
          accepted = true;
        } else if (pushes_ < maxPushes_) {
          pushes_ += 1;
        }
        break;
      case ReleaseQueueEvent::DrainStart:
        if (state_ == ReleaseQueueState::WakeScheduled && wakes_ == 1) {
          wakes_ = 0;
          inBatch_ = pending_;
          pending_ = 0;
          state_ = ReleaseQueueState::Draining;
          accepted = true;
        }
        break;
      case ReleaseQueueEvent::DrainComplete:
        if (state_ == ReleaseQueueState::Draining) {
          inBatch_ = 0;
          if (pending_ > 0) {
            state_ = ReleaseQueueState::WakeScheduled;
            wakes_ = 1;
          } else {
            state_ = ReleaseQueueState::Idle;
            wakes_ = 0;
          }
          accepted = true;
        }
        break;
      case ReleaseQueueEvent::DropStaleWake:
        if (state_ == ReleaseQueueState::Closed && wakes_ > 0) {
          wakes_ = 0;
          accepted = true;
        }
        break;
      case ReleaseQueueEvent::FinishClosedBatch:
        if (state_ == ReleaseQueueState::Closed && inBatch_ > 0) {
          inBatch_ = 0;
          accepted = true;
        }
        break;
      case ReleaseQueueEvent::Close:
        if (state_ != ReleaseQueueState::Closed) {
          state_ = ReleaseQueueState::Closed;
          pending_ = 0;
          accepted = true;
        }
        break;
    }
    checkInvariants();
    return accepted;
  }

  void checkInvariants() const noexcept {
    // TLA+ NoStrandedRelease: a pending item is never stranded in Idle.
    if (pending_ > 0 && state_ != ReleaseQueueState::Closed) {
      RW_ASSERT(state_ == ReleaseQueueState::WakeScheduled ||
                state_ == ReleaseQueueState::Draining);
    }
    // TLA+ WakeCoalesced: at most one wake in flight.
    if (state_ == ReleaseQueueState::WakeScheduled) {
      RW_ASSERT(wakes_ == 1);
    }
    // TLA+ ClosedHasNoPending.
    if (state_ == ReleaseQueueState::Closed) {
      RW_ASSERT(pending_ == 0);
    }
    // TLA+ TypeOK.
    RW_ASSERT(pending_ <= maxPushes_);
    RW_ASSERT(inBatch_ <= maxPushes_);
    RW_ASSERT(wakes_ <= 1);
    RW_ASSERT(pushes_ <= maxPushes_);
  }

 private:
  ReleaseQueueState state_{ReleaseQueueState::Idle};
  uint32_t maxPushes_{kMaxReleaseQueueItems};
  uint32_t pending_{0};
  uint32_t inBatch_{0};
  uint32_t wakes_{0};
  uint32_t pushes_{0};
};

} // namespace reanimated_core::sm
