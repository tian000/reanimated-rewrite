#pragma once

#include <cstdint>

#include "reanimated_core/Assert.h"
#include "reanimated_core/CoreLimits.h"

namespace reanimated_core::sm {

// 1:1 mirror of specs/runtime-lifecycle/RuntimeLifecycle.tla (P1, P3).
//
// One lifecycle machine for all three runtime variants: Worker (owns a
// dedicated thread), UI (platform main thread), and RN (React Native JS
// thread). "May I schedule?" and "schedule" are a single transition, so a
// teardown can never race a late job into an orphan thread.
enum class RuntimeKind : uint8_t { Worker, UI, RN };

enum class RuntimeThreadState : uint8_t { None, Running, Exited };

enum class RuntimeLifecycleState : uint8_t { Created, Running, Stopping, Destroyed };

enum class RuntimeLifecycleEvent : uint8_t {
  StartHost,   // UI/RN: install globals and attach to the host thread.
  Schedule,    // atomic check-then-act: queue a job (Worker also starts its thread).
  WorkerBeginJob,
  HostBeginJob,
  FinishJob,
  AbortOrTeardown,
  WorkerStop,  // worker thread observes Stopping and exits.
};

class RuntimeLifecycleMachine {
 public:
  explicit RuntimeLifecycleMachine(RuntimeKind kind, uint32_t maxJobs = kMaxRunLoopJobs) noexcept
      : kind_(kind), maxJobs_(maxJobs) {
    RW_ASSERT(maxJobs_ > 0);
  }

  [[nodiscard]] RuntimeKind kind() const noexcept { return kind_; }
  [[nodiscard]] RuntimeLifecycleState state() const noexcept { return state_; }
  [[nodiscard]] RuntimeThreadState thread() const noexcept { return thread_; }
  [[nodiscard]] uint32_t jobs() const noexcept { return jobs_; }
  [[nodiscard]] uint32_t inFlight() const noexcept { return inFlight_; }
  [[nodiscard]] uint32_t schedules() const noexcept { return schedules_; }

  // TLA+ IsAlive / AcceptsJobs: one answer to "alive?" derived from one enum.
  [[nodiscard]] bool isAlive() const noexcept {
    return state_ == RuntimeLifecycleState::Created || state_ == RuntimeLifecycleState::Running;
  }
  [[nodiscard]] bool acceptsJobs() const noexcept { return isAlive(); }
  [[nodiscard]] bool isHostKind() const noexcept {
    return kind_ == RuntimeKind::UI || kind_ == RuntimeKind::RN;
  }

  bool apply(RuntimeLifecycleEvent event) noexcept {
    bool accepted = false;
    switch (event) {
      case RuntimeLifecycleEvent::StartHost:
        if (isHostKind() && state_ == RuntimeLifecycleState::Created) {
          state_ = RuntimeLifecycleState::Running;
          accepted = true;
        }
        break;
      case RuntimeLifecycleEvent::Schedule:
        accepted = schedule();
        break;
      case RuntimeLifecycleEvent::WorkerBeginJob:
        if (kind_ == RuntimeKind::Worker && thread_ == RuntimeThreadState::Running &&
            state_ == RuntimeLifecycleState::Running && jobs_ > 0 && inFlight_ == 0) {
          jobs_ -= 1;
          inFlight_ = 1;
          accepted = true;
        }
        break;
      case RuntimeLifecycleEvent::HostBeginJob:
        if (isHostKind() && state_ == RuntimeLifecycleState::Running && jobs_ > 0 &&
            inFlight_ == 0) {
          jobs_ -= 1;
          inFlight_ = 1;
          accepted = true;
        }
        break;
      case RuntimeLifecycleEvent::FinishJob:
        if (inFlight_ == 1) {
          inFlight_ = 0;
          if (isHostKind() && state_ == RuntimeLifecycleState::Stopping) {
            state_ = RuntimeLifecycleState::Destroyed;
          }
          accepted = true;
        }
        break;
      case RuntimeLifecycleEvent::AbortOrTeardown:
        if (isAlive()) {
          jobs_ = 0;
          if (kind_ == RuntimeKind::Worker) {
            state_ = (thread_ == RuntimeThreadState::Running) ? RuntimeLifecycleState::Stopping
                                                             : RuntimeLifecycleState::Destroyed;
          } else {
            state_ = (inFlight_ == 1) ? RuntimeLifecycleState::Stopping
                                      : RuntimeLifecycleState::Destroyed;
          }
          accepted = true;
        }
        break;
      case RuntimeLifecycleEvent::WorkerStop:
        if (kind_ == RuntimeKind::Worker && thread_ == RuntimeThreadState::Running &&
            state_ == RuntimeLifecycleState::Stopping && inFlight_ == 0) {
          state_ = RuntimeLifecycleState::Destroyed;
          thread_ = RuntimeThreadState::Exited;
          accepted = true;
        }
        break;
    }
    checkInvariants();
    return accepted;
  }

  void checkInvariants() const noexcept {
    // TLA+ NoOrphanThread / NoJobStartedAfterDestroy.
    if (state_ == RuntimeLifecycleState::Destroyed) {
      RW_ASSERT(thread_ != RuntimeThreadState::Running);
      RW_ASSERT(jobs_ == 0);
      RW_ASSERT(inFlight_ == 0);
    }
    // TLA+ HostNeverHasWorkerThread.
    if (isHostKind()) {
      RW_ASSERT(thread_ == RuntimeThreadState::None);
    }
    // TLA+ TypeOK.
    RW_ASSERT(inFlight_ <= 1);
    RW_ASSERT(jobs_ <= maxJobs_);
  }

 private:
  // One atomic check-then-act transition: a late job can never start a thread
  // (or queue work) after teardown began.
  bool schedule() noexcept {
    // Saturation keeps TLA+ TypeOK (schedules \in 0..MaxJobs) without rejecting
    // live work; the queue-depth bound below is the real backpressure.
    if (schedules_ < maxJobs_) {
      schedules_ += 1;
    }
    if (kind_ == RuntimeKind::Worker) {
      if (!acceptsJobs() || jobs_ >= maxJobs_) {
        return false;
      }
      jobs_ += 1;
      state_ = RuntimeLifecycleState::Running;
      if (thread_ == RuntimeThreadState::None) {
        thread_ = RuntimeThreadState::Running;
      }
      return true;
    }
    if (state_ != RuntimeLifecycleState::Running || jobs_ >= maxJobs_) {
      return false;
    }
    jobs_ += 1;
    return true;
  }

  RuntimeKind kind_;
  uint32_t maxJobs_{kMaxRunLoopJobs};
  RuntimeLifecycleState state_{RuntimeLifecycleState::Created};
  RuntimeThreadState thread_{RuntimeThreadState::None};
  uint32_t jobs_{0};
  uint32_t inFlight_{0};
  uint32_t schedules_{0};
};

} // namespace reanimated_core::sm
