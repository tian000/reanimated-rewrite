#pragma once

#include <cstdint>

#include "reanimated_core/Assert.h"

namespace reanimated_core::sm {

// 1:1 mirror of specs/layout-animation/LayoutAnimation.tla (P1, #8422/#7493).
enum class LayoutAnimationState : uint8_t {
  Unmounted,
  Entering,
  Active,
  Transitioning,
  Exiting,
  Detached,
  Removed,
};

enum class LayoutAnimationEvent : uint8_t {
  MountDirect,
  MountWithEntering,
  EnteringFinish,
  StartLayoutTransition,
  FinishLayoutTransition,
  StartExiting,
  DetachExitedView,
  RemoveDetachedView,
  UnmountDirect,
  ResetForReuse,
};

class LayoutAnimationMachine {
 public:
  [[nodiscard]] LayoutAnimationState state() const noexcept { return state_; }
  [[nodiscard]] bool isOwnedByReanimated() const noexcept {
    return state_ == LayoutAnimationState::Exiting || state_ == LayoutAnimationState::Detached;
  }
  [[nodiscard]] uint32_t removedCount() const noexcept { return removedCount_; }

  bool apply(LayoutAnimationEvent event) noexcept {
    bool accepted = false;
    switch (event) {
      case LayoutAnimationEvent::MountDirect:
        if (state_ == LayoutAnimationState::Unmounted) {
          state_ = LayoutAnimationState::Active;
          accepted = true;
        }
        break;
      case LayoutAnimationEvent::MountWithEntering:
        if (state_ == LayoutAnimationState::Unmounted) {
          state_ = LayoutAnimationState::Entering;
          accepted = true;
        }
        break;
      case LayoutAnimationEvent::EnteringFinish:
        if (state_ == LayoutAnimationState::Entering) {
          state_ = LayoutAnimationState::Active;
          accepted = true;
        }
        break;
      case LayoutAnimationEvent::StartLayoutTransition:
        if (state_ == LayoutAnimationState::Active) {
          state_ = LayoutAnimationState::Transitioning;
          accepted = true;
        }
        break;
      case LayoutAnimationEvent::FinishLayoutTransition:
        if (state_ == LayoutAnimationState::Transitioning) {
          state_ = LayoutAnimationState::Active;
          accepted = true;
        }
        break;
      case LayoutAnimationEvent::StartExiting:
        if (state_ == LayoutAnimationState::Active || state_ == LayoutAnimationState::Entering ||
            state_ == LayoutAnimationState::Transitioning) {
          state_ = LayoutAnimationState::Exiting;
          accepted = true;
        }
        break;
      case LayoutAnimationEvent::DetachExitedView:
        if (state_ == LayoutAnimationState::Exiting) {
          state_ = LayoutAnimationState::Detached;
          accepted = true;
        }
        break;
      case LayoutAnimationEvent::RemoveDetachedView:
        if (state_ == LayoutAnimationState::Detached) {
          state_ = LayoutAnimationState::Removed;
          removedCount_ += 1;
          accepted = true;
        }
        break;
      case LayoutAnimationEvent::UnmountDirect:
        if (state_ == LayoutAnimationState::Active || state_ == LayoutAnimationState::Entering ||
            state_ == LayoutAnimationState::Transitioning) {
          state_ = LayoutAnimationState::Removed;
          removedCount_ += 1;
          accepted = true;
        }
        break;
      case LayoutAnimationEvent::ResetForReuse:
        if (state_ == LayoutAnimationState::Removed) {
          state_ = LayoutAnimationState::Unmounted;
          removedCount_ = 0;
          accepted = true;
        }
        break;
    }
    checkInvariants();
    return accepted;
  }

  void checkInvariants() const noexcept {
    RW_ASSERT(removedCount_ <= 1);
    if (state_ == LayoutAnimationState::Removed) {
      RW_ASSERT(removedCount_ == 1);
      RW_ASSERT(!isOwnedByReanimated());
    }
  }

 private:
  LayoutAnimationState state_{LayoutAnimationState::Unmounted};
  uint32_t removedCount_{0};
};

} // namespace reanimated_core::sm
