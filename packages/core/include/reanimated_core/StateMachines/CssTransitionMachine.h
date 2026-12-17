#pragma once

#include <cstdint>

#include "reanimated_core/Assert.h"

namespace reanimated_core::sm {

// 1:1 mirror of specs/css-transition/CssTransition.tla (P1, P6).
enum class CssTransitionState : uint8_t {
  Idle,
  Running,
  Settled,
  Cancelled,
};

enum class CssTransitionEvent : uint8_t {
  Start,
  Interrupt,
  Step,
  Settle,
  Cancel,
  Reset,
};

class CssTransitionMachine {
 public:
  [[nodiscard]] CssTransitionState state() const noexcept { return state_; }
  [[nodiscard]] double startValue() const noexcept { return startValue_; }
  [[nodiscard]] double currentValue() const noexcept { return currentValue_; }
  [[nodiscard]] double targetValue() const noexcept { return targetValue_; }

  bool apply(CssTransitionEvent event, double value = 0.0) noexcept {
    bool accepted = false;
    switch (event) {
      case CssTransitionEvent::Start:
        if (state_ == CssTransitionState::Idle || state_ == CssTransitionState::Settled) {
          startValue_ = currentValue_;
          targetValue_ = value;
          state_ = CssTransitionState::Running;
          accepted = true;
        }
        break;
      case CssTransitionEvent::Interrupt:
        if (state_ == CssTransitionState::Running) {
          // Interruption always starts from the current displayed value, never stale start.
          startValue_ = currentValue_;
          targetValue_ = value;
          accepted = true;
        }
        break;
      case CssTransitionEvent::Step:
        if (state_ == CssTransitionState::Running) {
          currentValue_ = value;
          accepted = true;
        }
        break;
      case CssTransitionEvent::Settle:
        if (state_ == CssTransitionState::Running) {
          currentValue_ = targetValue_;
          state_ = CssTransitionState::Settled;
          accepted = true;
        }
        break;
      case CssTransitionEvent::Cancel:
        if (state_ == CssTransitionState::Running) {
          state_ = CssTransitionState::Cancelled;
          accepted = true;
        }
        break;
      case CssTransitionEvent::Reset:
        if (state_ == CssTransitionState::Settled || state_ == CssTransitionState::Cancelled) {
          state_ = CssTransitionState::Idle;
          accepted = true;
        }
        break;
    }
    checkInvariants();
    return accepted;
  }

  void checkInvariants() const noexcept {
    if (state_ == CssTransitionState::Settled) {
      RW_ASSERT(currentValue_ == targetValue_);
    }
  }

 private:
  CssTransitionState state_{CssTransitionState::Idle};
  double startValue_{0.0};
  double currentValue_{0.0};
  double targetValue_{0.0};
};

} // namespace reanimated_core::sm
