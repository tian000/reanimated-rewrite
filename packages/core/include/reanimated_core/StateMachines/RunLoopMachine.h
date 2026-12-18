#pragma once

#include <cstdint>

#include "reanimated_core/Assert.h"
#include "reanimated_core/CoreLimits.h"

namespace reanimated_core::sm {

// 1:1 mirror of specs/run-loop/RunLoop.tla (P1, P6).
//
// The UI runtime run loop coordinates jobs, microtasks, timers, animation
// frames with finalizers, and halt. All user callbacks execute outside the
// run-loop lock (P5).
enum class RunLoopState : uint8_t {
  Idle,
  RunningJob,
  DrainingMicro,
  RunningFrame,
  RunningFinal,
  Halted,
};

enum class RunLoopEvent : uint8_t {
  EnqueueJob,
  EnqueueMicrotask,
  RequestAnimFrame,
  RequestAnimFinalizer,
  BeginJob,
  EndJob,
  DrainOneMicrotask,
  BeginFrame,
  EndFrameCallbacks,
  EndFrameFinalizers,
  Halt,
};

class RunLoopMachine {
 public:
  explicit RunLoopMachine(uint32_t maxEvents = kMaxRunLoopEvents) noexcept
      : maxEvents_(maxEvents) {
    RW_ASSERT(maxEvents_ > 0);
  }

  [[nodiscard]] RunLoopState state() const noexcept { return state_; }
  [[nodiscard]] uint32_t jobs() const noexcept { return jobs_; }
  [[nodiscard]] uint32_t microtasks() const noexcept { return microtasks_; }
  [[nodiscard]] uint32_t rafCallbacks() const noexcept { return rafCallbacks_; }
  [[nodiscard]] uint32_t rafFinalizers() const noexcept { return rafFinalizers_; }
  [[nodiscard]] bool frameRequested() const noexcept { return frameRequested_; }
  [[nodiscard]] uint32_t events() const noexcept { return events_; }
  [[nodiscard]] uint32_t maxEvents() const noexcept { return maxEvents_; }
  [[nodiscard]] bool halted() const noexcept { return state_ == RunLoopState::Halted; }

  bool apply(RunLoopEvent event) noexcept {
    bool accepted = false;
    switch (event) {
      case RunLoopEvent::EnqueueJob:
        if (canAcceptEvents() && jobs_ < maxEvents_) {
          jobs_ += 1;
          noteEvent();
          accepted = true;
        }
        break;
      case RunLoopEvent::EnqueueMicrotask:
        if (canAcceptEvents() && microtasks_ < maxEvents_) {
          microtasks_ += 1;
          noteEvent();
          accepted = true;
        }
        break;
      case RunLoopEvent::RequestAnimFrame:
        // TLA+ FinalizersRunAfterCallbacks forbids a non-zero callback count in
        // RunningFinal, so a callback registered during the finalizer phase
        // belongs to the next frame: it is refused here and deferred by the
        // RunLoop wrapper (which re-applies it after EndFrameFinalizers).
        if (canAcceptEvents() && state_ != RunLoopState::RunningFinal &&
            rafCallbacks_ < maxEvents_) {
          rafCallbacks_ += 1;
          frameRequested_ = true;
          noteEvent();
          accepted = true;
        }
        break;
      case RunLoopEvent::RequestAnimFinalizer:
        // Same rule: EndFrameFinalizers clears the counter for this frame, so a
        // finalizer registered inside the finalizer phase is deferred instead of
        // being silently dropped by that clear.
        if (canAcceptEvents() && state_ != RunLoopState::RunningFinal &&
            rafFinalizers_ < maxEvents_) {
          rafFinalizers_ += 1;
          noteEvent();
          accepted = true;
        }
        break;
      case RunLoopEvent::BeginJob:
        if (state_ == RunLoopState::Idle && jobs_ > 0) {
          jobs_ -= 1;
          state_ = RunLoopState::RunningJob;
          accepted = true;
        }
        break;
      case RunLoopEvent::EndJob:
        if (state_ == RunLoopState::RunningJob) {
          state_ = (microtasks_ > 0) ? RunLoopState::DrainingMicro : RunLoopState::Idle;
          accepted = true;
        }
        break;
      case RunLoopEvent::DrainOneMicrotask:
        if (state_ == RunLoopState::DrainingMicro && microtasks_ > 0) {
          microtasks_ -= 1;
          state_ = (microtasks_ == 0) ? RunLoopState::Idle : RunLoopState::DrainingMicro;
          accepted = true;
        }
        break;
      case RunLoopEvent::BeginFrame:
        if (state_ == RunLoopState::Idle && frameRequested_) {
          frameRequested_ = false;
          state_ = RunLoopState::RunningFrame;
          accepted = true;
        }
        break;
      case RunLoopEvent::EndFrameCallbacks:
        if (state_ == RunLoopState::RunningFrame) {
          rafCallbacks_ = 0;
          if (rafFinalizers_ > 0) {
            state_ = RunLoopState::RunningFinal;
          } else if (microtasks_ > 0) {
            state_ = RunLoopState::DrainingMicro;
          } else {
            state_ = RunLoopState::Idle;
          }
          accepted = true;
        }
        break;
      case RunLoopEvent::EndFrameFinalizers:
        if (state_ == RunLoopState::RunningFinal) {
          rafFinalizers_ = 0;
          state_ = (microtasks_ > 0) ? RunLoopState::DrainingMicro : RunLoopState::Idle;
          accepted = true;
        }
        break;
      case RunLoopEvent::Halt:
        if (state_ == RunLoopState::Idle) {
          state_ = RunLoopState::Halted;
          jobs_ = 0;
          microtasks_ = 0;
          rafCallbacks_ = 0;
          rafFinalizers_ = 0;
          frameRequested_ = false;
          accepted = true;
        }
        break;
    }
    checkInvariants();
    return accepted;
  }

  void checkInvariants() const noexcept {
    // TLA+ NoFrameRequestedAfterHalt.
    if (state_ == RunLoopState::Halted) {
      RW_ASSERT(!frameRequested_);
      RW_ASSERT(jobs_ == 0);
      RW_ASSERT(microtasks_ == 0);
      RW_ASSERT(rafCallbacks_ == 0);
      RW_ASSERT(rafFinalizers_ == 0);
    }
    // TLA+ FinalizersRunAfterCallbacks.
    if (state_ == RunLoopState::RunningFinal) {
      RW_ASSERT(rafCallbacks_ == 0);
    }
    // TLA+ TypeOK.
    RW_ASSERT(jobs_ <= maxEvents_);
    RW_ASSERT(microtasks_ <= maxEvents_);
    RW_ASSERT(rafCallbacks_ <= maxEvents_);
    RW_ASSERT(rafFinalizers_ <= maxEvents_);
  }

 private:
  // Enqueue/request events are legal in every state except Halted. A bounded
  // queue that is full rejects the event (the TLA+ model never exceeds the same
  // bound because it counts the enqueue attempts themselves).
  [[nodiscard]] bool canAcceptEvents() const noexcept { return state_ != RunLoopState::Halted; }

  void noteEvent() noexcept {
    if (events_ < maxEvents_) {
      events_ += 1;
    }
  }

  RunLoopState state_{RunLoopState::Idle};
  uint32_t maxEvents_{kMaxRunLoopEvents};
  uint32_t jobs_{0};
  uint32_t microtasks_{0};
  uint32_t rafCallbacks_{0};
  uint32_t rafFinalizers_{0};
  bool frameRequested_{false};
  uint32_t events_{0};
};

} // namespace reanimated_core::sm
