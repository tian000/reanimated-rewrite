#pragma once

#include <jsi/jsi.h>

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include "reanimated_core/Assert.h"
#include "reanimated_core/CoreLimits.h"
#include "reanimated_core/StateMachines/OwnershipMachine.h"
#include "reanimated_core/StateMachines/RuntimeLifecycleMachine.h"
#include "reanimated_core/ThreadSafety.h"

// Guarded JSI entry (P3, P5). This header is the ONLY place in the core that
// includes <jsi/jsi.h>, and it is not part of the reanimated_core static library,
// so the desktop DST runner keeps compiling without Hermes headers.
//
// Guarantees:
//   * at most one thread inside a facebook::jsi::Runtime at a time;
//   * nested reentry from the owning thread is allowed (depth);
//   * waiting for a runtime owned by another thread never deadlocks: the
//     wait-for graph is checked first and a cycle throws std::runtime_error;
//   * no core lock is held on JSI entry (assertNoCoreLockHeldForJsi);
//   * the runtime lifecycle is a RuntimeLifecycleMachine, never ad-hoc flags.

namespace reanimated_core {

// Process-wide ownership and wait-for-graph registry (TLA+ runtime-ownership).
// One registry is required because a wait-for cycle can span runtimes.
class OwnershipRegistry {
 public:
  static OwnershipRegistry& shared() {
    static OwnershipRegistry instance;
    return instance;
  }

  OwnershipRegistry(const OwnershipRegistry&) = delete;
  OwnershipRegistry& operator=(const OwnershipRegistry&) = delete;

  // Allocates a runtime slot; kNone when the bounded table is exhausted.
  uint32_t allocateRuntime() {
    std::lock_guard<std::mutex> lock(mu_);
    return machine_.addRuntime();
  }

  // Stable slot for the calling thread; recycled automatically on thread exit.
  uint32_t threadSlot() {
    struct ThreadSlotGuard {
      uint32_t slot{sm::OwnershipMachine::kNone};
      ~ThreadSlotGuard() {
        if (slot != sm::OwnershipMachine::kNone) {
          OwnershipRegistry::shared().releaseThread(slot);
        }
      }
    };
    static thread_local ThreadSlotGuard guard;
    if (guard.slot != sm::OwnershipMachine::kNone) {
      return guard.slot;
    }
    std::lock_guard<std::mutex> lock(mu_);
    nextToken_ += 1;
    const uint32_t slot = machine_.registerThread(nextToken_);
    if (slot != sm::OwnershipMachine::kNone) {
      guard.slot = slot;
    }
    return slot;
  }

  void releaseThread(uint32_t slot) {
    std::lock_guard<std::mutex> lock(mu_);
    machine_.unregisterThread(slot);
  }

  // TLA+ Acquire + WakeWaiter as one blocking operation.
  //
  // A waiter that is woken must take the runtime in the SAME critical section
  // that evaluates the wake predicate; otherwise a faster thread could take it
  // first and the waiter would lose its turn (a lost wakeup). So the fast path,
  // the armed wait, and the promotion all run under one lock here. Returns
  // Acquired / Reentered / WouldDeadlock / Rejected*; never returns Wait.
  sm::AcquireOutcome acquire(uint32_t runtimeSlot, uint32_t threadSlotIndex) {
    std::unique_lock<std::mutex> lock(mu_);
    sm::OwnershipResult result =
        machine_.apply(sm::OwnershipEvent::Acquire, threadSlotIndex, runtimeSlot);
    if (result.outcome != sm::AcquireOutcome::Wait) {
      return result.outcome;
    }
    // waitingOn[thread] == runtime is armed; block until it can be promoted.
    cv_.wait(lock, [this, threadSlotIndex]() { return machine_.canWake(threadSlotIndex); });
    result = machine_.apply(sm::OwnershipEvent::WakeWaiter, threadSlotIndex,
                            sm::OwnershipMachine::kNone);
    cv_.notify_all();
    return result.outcome;
  }

  // TLA+ Release.
  bool release(uint32_t runtimeSlot, uint32_t threadSlotIndex) {
    std::lock_guard<std::mutex> lock(mu_);
    const sm::OwnershipResult result =
        machine_.apply(sm::OwnershipEvent::Release, threadSlotIndex, runtimeSlot);
    cv_.notify_all();
    return result.accepted;
  }

  // TLA+ Destroy (only legal on an Idle runtime).
  bool destroy(uint32_t runtimeSlot) {
    std::lock_guard<std::mutex> lock(mu_);
    const sm::OwnershipResult result = machine_.apply(
        sm::OwnershipEvent::Destroy, sm::OwnershipMachine::kNone, runtimeSlot);
    cv_.notify_all();
    return result.accepted;
  }

  void notifyAll() {
    std::lock_guard<std::mutex> lock(mu_);
    cv_.notify_all();
  }

  [[nodiscard]] uint32_t waitingThreads() {
    std::lock_guard<std::mutex> lock(mu_);
    return machine_.waitingThreadCount();
  }

  [[nodiscard]] uint32_t deadlocks() {
    std::lock_guard<std::mutex> lock(mu_);
    return machine_.deadlocks();
  }

  [[nodiscard]] uint32_t acquires() {
    std::lock_guard<std::mutex> lock(mu_);
    return machine_.acquires();
  }

  [[nodiscard]] sm::OwnershipState ownershipState(uint32_t runtimeSlot) {
    std::lock_guard<std::mutex> lock(mu_);
    return machine_.state(runtimeSlot);
  }

 private:
  OwnershipRegistry() = default;

  std::mutex mu_;
  std::condition_variable cv_;
  sm::OwnershipMachine machine_;
  uint64_t nextToken_{0};
};

// A guarded wrapper around one facebook::jsi::Runtime.
class GuardedRuntime {
 public:
  // RAII exclusive access. Move-only; releases ownership when destroyed.
  class Access {
   public:
    Access() = default;
    Access(GuardedRuntime* owner, facebook::jsi::Runtime* runtime, uint32_t threadSlotIndex)
        : owner_(owner), runtime_(runtime), threadSlotIndex_(threadSlotIndex) {}

    Access(const Access&) = delete;
    Access& operator=(const Access&) = delete;

    Access(Access&& other) noexcept
        : owner_(other.owner_),
          runtime_(other.runtime_),
          threadSlotIndex_(other.threadSlotIndex_) {
      other.owner_ = nullptr;
      other.runtime_ = nullptr;
    }

    Access& operator=(Access&& other) noexcept {
      if (this != &other) {
        release();
        owner_ = other.owner_;
        runtime_ = other.runtime_;
        threadSlotIndex_ = other.threadSlotIndex_;
        other.owner_ = nullptr;
        other.runtime_ = nullptr;
      }
      return *this;
    }

    ~Access() { release(); }

    // Entering JSI: no core lock may be held (P5).
    facebook::jsi::Runtime& runtime() const {
      assertNoCoreLockHeldForJsi();
      RW_ASSERT(runtime_ != nullptr);
      return *runtime_;
    }

    facebook::jsi::Runtime* operator->() const { return &runtime(); }

    [[nodiscard]] bool valid() const noexcept { return owner_ != nullptr; }

   private:
    void release() noexcept {
      if (owner_ != nullptr) {
        owner_->releaseOwnership(threadSlotIndex_);
        owner_ = nullptr;
        runtime_ = nullptr;
      }
    }

    GuardedRuntime* owner_{nullptr};
    facebook::jsi::Runtime* runtime_{nullptr};
    uint32_t threadSlotIndex_{0};
  };

  explicit GuardedRuntime(facebook::jsi::Runtime& runtime,
                          sm::RuntimeKind kind = sm::RuntimeKind::UI)
      : runtime_(runtime), machine_(kind) {
    slot_ = OwnershipRegistry::shared().allocateRuntime();
    if (slot_ == sm::OwnershipMachine::kNone) {
      throw std::runtime_error("reanimated_core: ownership runtime table exhausted");
    }
    if (kind != sm::RuntimeKind::Worker) {
      // UI/RN: install globals and attach to the host thread.
      RW_ASSERT(machine_.apply(sm::RuntimeLifecycleEvent::StartHost));
    }
  }

  ~GuardedRuntime() {
    RW_ASSERT(depth_ == 0);
    if (depth_ == 0 && !destroyed_) {
      markDestroyed();
    }
  }

  GuardedRuntime(const GuardedRuntime&) = delete;
  GuardedRuntime& operator=(const GuardedRuntime&) = delete;

  // Takes exclusive ownership, reentrant on the owning thread. Throws
  // std::runtime_error when the runtime is destroyed, the tables are full, or
  // the wait would close a cross-runtime cycle.
  [[nodiscard]] Access acquire() RW_EXCLUDES(mu_) {
    assertNoCoreLockHeldForJsi();
    const uint32_t threadSlotIndex = OwnershipRegistry::shared().threadSlot();
    if (threadSlotIndex == sm::OwnershipMachine::kNone) {
      throw std::runtime_error("reanimated_core: ownership thread table exhausted");
    }
    bool fresh = false;
    const sm::AcquireOutcome outcome = acquireOwnership(threadSlotIndex, fresh);
    switch (outcome) {
      case sm::AcquireOutcome::Acquired:
      case sm::AcquireOutcome::Reentered:
        break;
      case sm::AcquireOutcome::WouldDeadlock:
        throw std::runtime_error(
            "reanimated_core: cross-runtime wait cycle detected (deadlock avoided)");
      case sm::AcquireOutcome::RejectedDestroyed:
        throw std::runtime_error("reanimated_core: runtime is destroyed");
      case sm::AcquireOutcome::RejectedDepth:
        throw std::runtime_error("reanimated_core: reentry depth limit reached");
      case sm::AcquireOutcome::RejectedWaiting:
        throw std::runtime_error("reanimated_core: thread is already waiting on a runtime");
      case sm::AcquireOutcome::RejectedSlot:
        throw std::runtime_error("reanimated_core: invalid ownership slot");
      case sm::AcquireOutcome::NotApplicable:
        throw std::runtime_error("reanimated_core: acquire rejected");
      case sm::AcquireOutcome::Wait:
        throw std::runtime_error("reanimated_core: timed out waiting for runtime ownership");
    }
    enterLifecycle(fresh, threadSlotIndex);
    return Access(this, &runtime_, threadSlotIndex);
  }

  template <typename Fn>
  decltype(auto) withRuntime(Fn&& fn) {
    Access access = acquire();
    return std::forward<Fn>(fn)(access.runtime());
  }

  // Runtime teardown: the lifecycle goes Created/Running -> (Stopping) -> Destroyed
  // and every later acquire throws instead of touching a dead runtime.
  void markDestroyed() RW_EXCLUDES(mu_) {
    bool destroyNow = false;
    {
      ScopedLock guard(mu_);
      if (machine_.state() != sm::RuntimeLifecycleState::Destroyed) {
        // AbortOrTeardown is a single transition: it either destroys an idle
        // runtime or parks it in Stopping until the in-flight callback returns.
        RW_ASSERT(machine_.apply(sm::RuntimeLifecycleEvent::AbortOrTeardown));
      }
      destroyed_ = true;
      destroyNow = depth_ == 0;
    }
    if (destroyNow) {
      (void)OwnershipRegistry::shared().destroy(slot_);
    }
    OwnershipRegistry::shared().notifyAll();
  }

  [[nodiscard]] sm::RuntimeLifecycleState state() const RW_EXCLUDES(mu_) {
    ScopedLock guard(mu_);
    return machine_.state();
  }
  [[nodiscard]] uint32_t depth() const RW_EXCLUDES(mu_) {
    ScopedLock guard(mu_);
    return depth_;
  }
  [[nodiscard]] bool destroyed() const RW_EXCLUDES(mu_) {
    ScopedLock guard(mu_);
    return destroyed_;
  }
  [[nodiscard]] uint64_t acquisitions() const RW_EXCLUDES(mu_) {
    ScopedLock guard(mu_);
    return acquisitions_;
  }
  [[nodiscard]] uint64_t deadlockDetections() const RW_EXCLUDES(mu_) {
    ScopedLock guard(mu_);
    return deadlockDetections_;
  }
  [[nodiscard]] uint32_t slot() const noexcept { return slot_; }
  [[nodiscard]] facebook::jsi::Runtime& raw() const {
    assertNoCoreLockHeldForJsi();
    return runtime_;
  }

 private:
  friend class Access;

  // A cycle never blocks: the machine reports WouldDeadlock and we throw.
  sm::AcquireOutcome acquireOwnership(uint32_t threadSlotIndex, bool& fresh) {
    const sm::AcquireOutcome outcome = OwnershipRegistry::shared().acquire(slot_, threadSlotIndex);
    fresh = outcome == sm::AcquireOutcome::Acquired;
    if (outcome == sm::AcquireOutcome::WouldDeadlock) {
      ScopedLock guard(mu_);
      deadlockDetections_ += 1;
    }
    return outcome;
  }

  void enterLifecycle(bool fresh, uint32_t threadSlotIndex) {
    bool ok = true;
    {
      ScopedLock guard(mu_);
      if (fresh) {
        ok = machine_.apply(sm::RuntimeLifecycleEvent::Schedule);
        if (ok) {
          ok = machine_.apply(machine_.kind() == sm::RuntimeKind::Worker
                                  ? sm::RuntimeLifecycleEvent::WorkerBeginJob
                                  : sm::RuntimeLifecycleEvent::HostBeginJob);
        }
        if (ok) {
          acquisitions_ += 1;
        }
      }
      if (ok) {
        depth_ += 1;
        RW_ASSERT(depth_ <= kMaxOwnershipDepth);
      }
    }
    if (!ok) {
      // The lifecycle refused (teardown started while we were acquiring): give
      // ownership back and make sure a requested teardown still lands, so no
      // later acquire can observe a live slot for a destroyed runtime.
      (void)OwnershipRegistry::shared().release(slot_, threadSlotIndex);
      bool destroyNow = false;
      {
        ScopedLock guard(mu_);
        destroyNow = destroyed_ && depth_ == 0;
      }
      if (destroyNow) {
        (void)OwnershipRegistry::shared().destroy(slot_);
      }
      OwnershipRegistry::shared().notifyAll();
      throw std::runtime_error("reanimated_core: runtime is no longer accepting work");
    }
  }

  void releaseOwnership(uint32_t threadSlotIndex) {
    {
      ScopedLock guard(mu_);
      RW_ASSERT(depth_ > 0);
      depth_ -= 1;
      // The lifecycle's in-flight job spans the whole reentry chain: it ends
      // when the last level is released, whatever order the Access objects go.
      if (depth_ == 0) {
        RW_ASSERT(machine_.apply(sm::RuntimeLifecycleEvent::FinishJob));
        if (machine_.kind() == sm::RuntimeKind::Worker &&
            machine_.state() == sm::RuntimeLifecycleState::Stopping) {
          RW_ASSERT(machine_.apply(sm::RuntimeLifecycleEvent::WorkerStop));
        }
      }
    }
    (void)OwnershipRegistry::shared().release(slot_, threadSlotIndex);
    bool destroyNow = false;
    {
      ScopedLock guard(mu_);
      destroyNow = destroyed_ && depth_ == 0;
    }
    if (destroyNow) {
      (void)OwnershipRegistry::shared().destroy(slot_);
    }
    OwnershipRegistry::shared().notifyAll();
  }

  facebook::jsi::Runtime& runtime_;
  uint32_t slot_{sm::OwnershipMachine::kNone};
  mutable RankedMutex mu_{LockRank::RuntimeLifecycle};
  sm::RuntimeLifecycleMachine machine_;
  uint32_t depth_{0};
  bool destroyed_{false};
  uint64_t acquisitions_{0};
  uint64_t deadlockDetections_{0};
};

} // namespace reanimated_core
