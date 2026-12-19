#pragma once

#include <cstdint>

#include "reanimated_core/Assert.h"
#include "reanimated_core/CoreLimits.h"

namespace reanimated_core::sm {

// 1:1 mirror of specs/runtime-ownership/Ownership.tla (P1, P3, P5).
//
// Every JSI call into a runtime acquires exclusive ownership of that runtime
// first and releases it on exit. Reentrancy from the owning thread increments
// a depth. Contention never blocks blindly: the machine registers the waiter in
// a wait-for graph and fails fast when the wait would close a cycle, so a
// cross-runtime deadlock is detected instead of hanging.
enum class OwnershipState : uint8_t { Idle, Owned, Destroyed };

enum class OwnershipEvent : uint8_t {
  Acquire,     // thread t attempts to take runtime r (or reenter it)
  WakeWaiter,  // woke waiter t: take r if Idle, observe Destroyed otherwise
  Release,     // thread t releases one reentry level of runtime r
  Destroy,     // destroy an idle runtime
};

enum class AcquireOutcome : uint8_t {
  NotApplicable,  // the event is not an acquire/wake event
  Acquired,       // fresh ownership
  Reentered,      // the calling thread already owned it
  Wait,           // caller must block: waitingOn[t] = r, no cycle
  WouldDeadlock,  // fail fast: the wait would close a wait-for cycle
  RejectedDestroyed,
  RejectedDepth,
  RejectedWaiting,  // the thread is already waiting elsewhere
  RejectedSlot,     // unknown runtime/thread slot
};

struct OwnershipResult {
  bool accepted{false};
  AcquireOutcome outcome{AcquireOutcome::NotApplicable};
};

class OwnershipMachine {
 public:
  static constexpr uint32_t kNone = 0xFFFFFFFFu;

  explicit OwnershipMachine(uint32_t maxRuntimes = kMaxOwnershipRuntimes,
                            uint32_t maxThreads = kMaxOwnershipThreads,
                            uint32_t maxDepth = kMaxOwnershipDepth) noexcept
      : maxRuntimes_(maxRuntimes), maxThreads_(maxThreads), maxDepth_(maxDepth) {
    RW_ASSERT(maxRuntimes_ > 0 && maxRuntimes_ <= kMaxOwnershipRuntimes);
    RW_ASSERT(maxThreads_ > 0 && maxThreads_ <= kMaxOwnershipThreads);
    RW_ASSERT(maxDepth_ > 0 && maxDepth_ <= kMaxOwnershipDepth);
    for (uint32_t i = 0; i < maxRuntimes_; ++i) {
      state_[i] = OwnershipState::Idle;
      owner_[i] = kNone;
      depth_[i] = 0;
    }
    for (uint32_t i = 0; i < maxThreads_; ++i) {
      waitingOn_[i] = kNone;
      threadTokens_[i] = 0;
      threadUsed_[i] = false;
    }
  }

  // --- table management (not TLA+ actions; they allocate the model's constants) ---

  // Releases a thread slot when a short-lived worker thread exits.
  void unregisterThread(uint32_t slot) noexcept {
    if (slot < threadCount_ && threadUsed_[slot] && waitingOn_[slot] == kNone) {
      threadUsed_[slot] = false;
      threadTokens_[slot] = 0;
    }
  }

  // Returns a stable slot for a thread token, or kNone when the table is full.
  uint32_t registerThread(uint64_t token) noexcept {
    RW_ASSERT(token != 0);
    uint32_t freeSlot = kNone;
    for (uint32_t i = 0; i < threadCount_; ++i) {
      if (threadUsed_[i] && threadTokens_[i] == token) {
        return i;
      }
      if (!threadUsed_[i] && freeSlot == kNone) {
        freeSlot = i;
      }
    }
    if (freeSlot != kNone) {
      threadTokens_[freeSlot] = token;
      threadUsed_[freeSlot] = true;
      waitingOn_[freeSlot] = kNone;
      return freeSlot;
    }
    if (threadCount_ >= maxThreads_) {
      return kNone;
    }
    const uint32_t slot = threadCount_;
    threadCount_ += 1;
    threadTokens_[slot] = token;
    threadUsed_[slot] = true;
    waitingOn_[slot] = kNone;
    return slot;
  }

  // Allocates a runtime slot, recycling any Destroyed slot with no waiters.
  uint32_t addRuntime() noexcept {
    if (runtimeCount_ < maxRuntimes_) {
      const uint32_t slot = runtimeCount_;
      runtimeCount_ += 1;
      return slot;
    }
    for (uint32_t i = 0; i < runtimeCount_; ++i) {
      if (state_[i] != OwnershipState::Destroyed) {
        continue;
      }
      bool hasWaiter = false;
      for (uint32_t t = 0; t < threadCount_; ++t) {
        if (threadUsed_[t] && waitingOn_[t] == i) {
          hasWaiter = true;
          break;
        }
      }
      if (!hasWaiter) {
        state_[i] = OwnershipState::Idle;
        owner_[i] = kNone;
        depth_[i] = 0;
        return i;
      }
    }
    return kNone;
  }

  [[nodiscard]] uint32_t runtimeCount() const noexcept { return runtimeCount_; }
  [[nodiscard]] uint32_t waitingThreadCount() const noexcept {
    uint32_t waiting = 0;
    for (uint32_t i = 0; i < threadCount_; ++i) {
      if (waitingOn_[i] != kNone) {
        waiting += 1;
      }
    }
    return waiting;
  }

  [[nodiscard]] OwnershipState state(uint32_t runtimeSlot) const noexcept {
    RW_ASSERT(runtimeSlot < runtimeCount_);
    return state_[runtimeSlot];
  }
  [[nodiscard]] uint32_t owner(uint32_t runtimeSlot) const noexcept {
    RW_ASSERT(runtimeSlot < runtimeCount_);
    return owner_[runtimeSlot];
  }
  [[nodiscard]] uint32_t depth(uint32_t runtimeSlot) const noexcept {
    RW_ASSERT(runtimeSlot < runtimeCount_);
    return depth_[runtimeSlot];
  }
  [[nodiscard]] uint32_t waitingOn(uint32_t threadSlot) const noexcept {
    RW_ASSERT(threadSlot < threadCount_);
    return waitingOn_[threadSlot];
  }
  [[nodiscard]] uint32_t deadlocks() const noexcept { return deadlocks_; }
  [[nodiscard]] uint32_t acquires() const noexcept { return acquires_; }

  // True when a waiter on `threadSlot` may proceed: its runtime became Idle or
  // Destroyed (TLA+ WakeWaiter guard).
  [[nodiscard]] bool canWake(uint32_t threadSlot) const noexcept {
    RW_ASSERT(threadSlot < threadCount_);
    const uint32_t r = waitingOn_[threadSlot];
    if (r == kNone) {
      return false;
    }
    RW_ASSERT(r < runtimeCount_);
    return state_[r] == OwnershipState::Idle || state_[r] == OwnershipState::Destroyed;
  }

  OwnershipResult apply(OwnershipEvent event, uint32_t threadSlot, uint32_t runtimeSlot) noexcept {
    OwnershipResult result{};
    switch (event) {
      case OwnershipEvent::Acquire:
        result = acquire(threadSlot, runtimeSlot);
        break;
      case OwnershipEvent::WakeWaiter:
        result = wakeWaiter(threadSlot);
        break;
      case OwnershipEvent::Release:
        result.accepted = release(threadSlot, runtimeSlot);
        break;
      case OwnershipEvent::Destroy:
        result.accepted = destroy(runtimeSlot);
        break;
    }
    checkInvariants();
    return result;
  }

  void checkInvariants() const noexcept {
    for (uint32_t r = 0; r < runtimeCount_; ++r) {
      // TLA+ DepthAndOwnerConsistent: state/owner/depth agree in both directions.
      const bool owned = state_[r] == OwnershipState::Owned;
      const bool sane = owner_[r] != kNone && depth_[r] >= 1 && depth_[r] <= maxDepth_;
      RW_ASSERT(owned == sane);
      if (state_[r] == OwnershipState::Idle || state_[r] == OwnershipState::Destroyed) {
        RW_ASSERT(owner_[r] == kNone);
        RW_ASSERT(depth_[r] == 0);
      }
    }
    // TLA+ NoWaitCycle: a registered wait never sits on a wait-for cycle.
    for (uint32_t t = 0; t < threadCount_; ++t) {
      const uint32_t r = waitingOn_[t];
      if (r == kNone) {
        continue;
      }
      RW_ASSERT(r < runtimeCount_);
      RW_ASSERT(!reaches(owner_[r], t, threadCount_));
    }
    // TLA+ TypeOK.
    RW_ASSERT(acquires_ <= kMaxOwnershipAcquires);
    for (uint32_t t = 0; t < threadCount_; ++t) {
      RW_ASSERT(waitingOn_[t] == kNone || waitingOn_[t] < runtimeCount_);
    }
  }

 private:
  // TLA+ Reaches(cur, target, fuel): follows owner -> waitingOn from cur.
  // Iterative with an explicit fuel bound (no unbounded recursion, P2).
  [[nodiscard]] bool reaches(uint32_t cur, uint32_t target, uint32_t fuel) const noexcept {
    while (true) {
      if (cur == kNone || fuel == 0) {
        return false;
      }
      if (cur == target) {
        return true;
      }
      RW_ASSERT(cur < threadCount_);
      const uint32_t r = waitingOn_[cur];
      if (r == kNone) {
        return false;
      }
      RW_ASSERT(r < runtimeCount_);
      cur = owner_[r];
      fuel -= 1;
    }
  }

  // TLA+ WouldDeadlock(t, r).
  [[nodiscard]] bool wouldDeadlock(uint32_t threadSlot, uint32_t runtimeSlot) const noexcept {
    if (state_[runtimeSlot] != OwnershipState::Owned) {
      return false;
    }
    if (owner_[runtimeSlot] == threadSlot) {
      return false;
    }
    return reaches(owner_[runtimeSlot], threadSlot, threadCount_);
  }

  // TLA+ Acquire(t, r).
  OwnershipResult acquire(uint32_t threadSlot, uint32_t runtimeSlot) noexcept {
    OwnershipResult result{};
    if (threadSlot >= threadCount_ || runtimeSlot >= runtimeCount_) {
      result.outcome = AcquireOutcome::RejectedSlot;
      return result;
    }
    if (waitingOn_[threadSlot] != kNone) {
      result.outcome = AcquireOutcome::RejectedWaiting;
      return result;
    }
    if (state_[runtimeSlot] == OwnershipState::Destroyed) {
      result.outcome = AcquireOutcome::RejectedDestroyed;
      return result;
    }
    if (acquires_ < kMaxOwnershipAcquires) {
      acquires_ += 1;
    }
    if (state_[runtimeSlot] == OwnershipState::Idle) {
      state_[runtimeSlot] = OwnershipState::Owned;
      owner_[runtimeSlot] = threadSlot;
      depth_[runtimeSlot] = 1;
      result.accepted = true;
      result.outcome = AcquireOutcome::Acquired;
      return result;
    }
    if (owner_[runtimeSlot] == threadSlot) {
      if (depth_[runtimeSlot] >= maxDepth_) {
        result.outcome = AcquireOutcome::RejectedDepth;
        return result;
      }
      depth_[runtimeSlot] += 1;
      result.accepted = true;
      result.outcome = AcquireOutcome::Reentered;
      return result;
    }
    if (wouldDeadlock(threadSlot, runtimeSlot)) {
      deadlocks_ += 1;
      result.outcome = AcquireOutcome::WouldDeadlock;
      return result;
    }
    waitingOn_[threadSlot] = runtimeSlot;
    result.accepted = true;
    result.outcome = AcquireOutcome::Wait;
    return result;
  }

  // TLA+ WakeWaiter(t).
  OwnershipResult wakeWaiter(uint32_t threadSlot) noexcept {
    OwnershipResult result{};
    if (threadSlot >= threadCount_) {
      result.outcome = AcquireOutcome::RejectedSlot;
      return result;
    }
    const uint32_t r = waitingOn_[threadSlot];
    if (r == kNone) {
      return result;
    }
    RW_ASSERT(r < runtimeCount_);
    if (state_[r] == OwnershipState::Idle) {
      waitingOn_[threadSlot] = kNone;
      state_[r] = OwnershipState::Owned;
      owner_[r] = threadSlot;
      depth_[r] = 1;
      result.accepted = true;
      result.outcome = AcquireOutcome::Acquired;
      return result;
    }
    if (state_[r] == OwnershipState::Destroyed) {
      waitingOn_[threadSlot] = kNone;
      result.accepted = true;
      result.outcome = AcquireOutcome::RejectedDestroyed;
    }
    return result;
  }

  // TLA+ Release(t, r).
  bool release(uint32_t threadSlot, uint32_t runtimeSlot) noexcept {
    if (threadSlot >= threadCount_ || runtimeSlot >= runtimeCount_) {
      return false;
    }
    if (waitingOn_[threadSlot] != kNone) {
      return false;
    }
    if (state_[runtimeSlot] != OwnershipState::Owned || owner_[runtimeSlot] != threadSlot) {
      return false;
    }
    if (depth_[runtimeSlot] > 1) {
      depth_[runtimeSlot] -= 1;
      return true;
    }
    state_[runtimeSlot] = OwnershipState::Idle;
    owner_[runtimeSlot] = kNone;
    depth_[runtimeSlot] = 0;
    return true;
  }

  // TLA+ Destroy(r).
  bool destroy(uint32_t runtimeSlot) noexcept {
    if (runtimeSlot >= runtimeCount_) {
      return false;
    }
    if (state_[runtimeSlot] != OwnershipState::Idle) {
      return false;
    }
    state_[runtimeSlot] = OwnershipState::Destroyed;
    return true;
  }

  uint32_t maxRuntimes_;
  uint32_t maxThreads_;
  uint32_t maxDepth_;
  uint32_t runtimeCount_{0};
  uint32_t threadCount_{0};
  uint32_t acquires_{0};
  uint32_t deadlocks_{0};
  OwnershipState state_[kMaxOwnershipRuntimes]{};
  uint32_t owner_[kMaxOwnershipRuntimes]{};
  uint32_t depth_[kMaxOwnershipRuntimes]{};
  uint32_t waitingOn_[kMaxOwnershipThreads]{};
  uint64_t threadTokens_[kMaxOwnershipThreads]{};
  bool threadUsed_[kMaxOwnershipThreads]{};
};

} // namespace reanimated_core::sm
