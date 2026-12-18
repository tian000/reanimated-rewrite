#pragma once

#include <cstdint>

#include "reanimated_core/Assert.h"

namespace reanimated_core::sm {

// 1:1 mirror of specs/async-call/AsyncCall.tla (P1, P3).
//
// A cross-runtime async call (runOnUIAsync / runOnRuntimeAsync): the caller
// runtime C creates a promise and schedules a job on the target runtime T.
enum class AsyncCallState : uint8_t {
  Pending,
  Running,
  Settling,
  Settled,
  Dropped,
};

enum class AsyncCallEvent : uint8_t {
  StartRun,              // T starts executing the queued call.
  FinishRun,             // T finished; posts settle back to C if C is alive.
  TargetAbortOrDestroy,  // T aborted/destroyed while the call was Pending.
  SettleOnCaller,        // C resolves/rejects the promise on C's thread.
  CallerDestroyOrReload, // C destroyed or reloaded at any point.
};

class AsyncCallMachine {
 public:
  [[nodiscard]] AsyncCallState state() const noexcept { return state_; }
  [[nodiscard]] uint32_t settleCount() const noexcept { return settleCount_; }
  [[nodiscard]] bool callerAlive() const noexcept { return callerAlive_; }
  [[nodiscard]] bool targetAlive() const noexcept { return targetAlive_; }
  [[nodiscard]] bool promiseRetained() const noexcept { return promiseRetained_; }

  // TLA+ IsActive: state \in {"Pending", "Running", "Settling"}.
  [[nodiscard]] bool isActive() const noexcept {
    return state_ == AsyncCallState::Pending || state_ == AsyncCallState::Running ||
           state_ == AsyncCallState::Settling;
  }
  [[nodiscard]] bool isTerminal() const noexcept {
    return state_ == AsyncCallState::Settled || state_ == AsyncCallState::Dropped;
  }

  bool apply(AsyncCallEvent event) noexcept {
    bool accepted = false;
    switch (event) {
      case AsyncCallEvent::StartRun:
        if (state_ == AsyncCallState::Pending && targetAlive_) {
          state_ = AsyncCallState::Running;
          accepted = true;
        }
        break;
      case AsyncCallEvent::FinishRun:
        if (state_ == AsyncCallState::Running) {
          dropOrBeginSettle();
          accepted = true;
        }
        break;
      case AsyncCallEvent::TargetAbortOrDestroy:
        if (targetAlive_) {
          targetAlive_ = false;
          if (state_ == AsyncCallState::Pending) {
            dropOrBeginSettle();
          }
          accepted = true;
        }
        break;
      case AsyncCallEvent::SettleOnCaller:
        if (state_ == AsyncCallState::Settling) {
          if (callerAlive_) {
            state_ = AsyncCallState::Settled;
            promiseRetained_ = false;
            settleCount_ += 1;
          } else {
            state_ = AsyncCallState::Dropped;
            promiseRetained_ = false;
          }
          accepted = true;
        }
        break;
      case AsyncCallEvent::CallerDestroyOrReload:
        if (callerAlive_) {
          callerAlive_ = false;
          promiseRetained_ = false;
          if (isActive()) {
            state_ = AsyncCallState::Dropped;
          }
          accepted = true;
        }
        break;
    }
    checkInvariants();
    return accepted;
  }

  void checkInvariants() const noexcept {
    // TLA+ TypeOK: settleCount \in 0..1, terminal states are terminal, and the
    // safety flag "settled into a dead runtime" never trips.
    RW_ASSERT(settleCount_ <= 1);
    if (state_ == AsyncCallState::Settled) {
      // TLA+ SettledMeansOnce (the caller may be destroyed after settling).
      RW_ASSERT(settleCount_ == 1);
    }
    // TLA+ PromiseRetainedOnlyWhileActive: retention <=> (active /\ callerAlive).
    RW_ASSERT(promiseRetained_ == (isActive() && callerAlive_));
    // TLA+ LegalTransitions: Dropped/Settled never go back to an active state.
    if (isTerminal()) {
      RW_ASSERT(!promiseRetained_);
    }
  }

 private:
  // Target finished (or died) while the call was active: settle back to the
  // caller if it is alive, otherwise drop the call so nothing touches a dead runtime.
  void dropOrBeginSettle() noexcept {
    if (callerAlive_) {
      state_ = AsyncCallState::Settling;
    } else {
      state_ = AsyncCallState::Dropped;
      promiseRetained_ = false;
    }
  }

  AsyncCallState state_{AsyncCallState::Pending};
  bool callerAlive_{true};
  bool targetAlive_{true};
  bool promiseRetained_{true};
  uint32_t settleCount_{0};
};

} // namespace reanimated_core::sm
