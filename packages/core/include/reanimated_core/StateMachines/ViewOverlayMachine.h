#pragma once

#include <cstdint>

#include "reanimated_core/Assert.h"

namespace reanimated_core::sm {

// 1:1 mirror of specs/view-overlay/ViewOverlay.tla (P1, P6).
enum class ViewOverlayState : uint8_t {
  Unmounted,
  Mounted,
  Dirty,
  Flushing,
  Settled,
};

enum class ViewOverlayEvent : uint8_t {
  Mount,
  StageUpdate,
  EnterEvent,
  ExitEvent,
  BeginFrameFlush,
  CompleteFrameFlush,
  Settle,
  CommitMerge,
  Unmount,
};

struct ViewOverlayResult {
  bool accepted{false};
  uint64_t generation{0};
};

class ViewOverlayMachine {
 public:
  [[nodiscard]] ViewOverlayState state() const noexcept { return state_; }
  [[nodiscard]] uint64_t generation() const noexcept { return generation_; }
  [[nodiscard]] uint32_t eventDepth() const noexcept { return eventDepth_; }
  [[nodiscard]] uint64_t droppedStaleCount() const noexcept { return droppedStaleCount_; }

  ViewOverlayResult apply(ViewOverlayEvent event, uint64_t handleGeneration = 0) noexcept {
    bool accepted = false;
    switch (event) {
      case ViewOverlayEvent::Mount:
        if (state_ == ViewOverlayState::Unmounted) {
          generation_ += 1;
          state_ = ViewOverlayState::Mounted;
          accepted = true;
        }
        break;
      case ViewOverlayEvent::StageUpdate:
        if (state_ == ViewOverlayState::Unmounted || handleGeneration != generation_) {
          droppedStaleCount_ += 1;
        } else if (state_ == ViewOverlayState::Mounted || state_ == ViewOverlayState::Dirty ||
                   state_ == ViewOverlayState::Settled) {
          state_ = ViewOverlayState::Dirty;
          accepted = true;
        }
        break;
      case ViewOverlayEvent::EnterEvent:
        if (state_ != ViewOverlayState::Flushing) {
          eventDepth_ += 1;
          accepted = true;
        }
        break;
      case ViewOverlayEvent::ExitEvent:
        if (eventDepth_ > 0) {
          eventDepth_ -= 1;
          accepted = true;
        }
        break;
      case ViewOverlayEvent::BeginFrameFlush:
        if (state_ == ViewOverlayState::Dirty && eventDepth_ == 0) {
          state_ = ViewOverlayState::Flushing;
          accepted = true;
        }
        break;
      case ViewOverlayEvent::CompleteFrameFlush:
        if (state_ == ViewOverlayState::Flushing) {
          state_ = ViewOverlayState::Mounted;
          accepted = true;
        }
        break;
      case ViewOverlayEvent::Settle:
        if (state_ == ViewOverlayState::Mounted || state_ == ViewOverlayState::Dirty) {
          state_ = ViewOverlayState::Settled;
          accepted = true;
        }
        break;
      case ViewOverlayEvent::CommitMerge:
        if (state_ == ViewOverlayState::Settled) {
          state_ = ViewOverlayState::Mounted;
          accepted = true;
        }
        break;
      case ViewOverlayEvent::Unmount:
        if (state_ != ViewOverlayState::Unmounted && state_ != ViewOverlayState::Flushing) {
          generation_ += 1;
          state_ = ViewOverlayState::Unmounted;
          accepted = true;
        }
        break;
    }
    checkInvariants();
    return ViewOverlayResult{accepted, generation_};
  }

  void checkInvariants() const noexcept {
    // Never flushing while inside a native event callback (Glide bug class).
    if (state_ == ViewOverlayState::Flushing) {
      RW_ASSERT(eventDepth_ == 0);
    }
  }

 private:
  ViewOverlayState state_{ViewOverlayState::Unmounted};
  uint64_t generation_{0};
  uint32_t eventDepth_{0};
  uint64_t droppedStaleCount_{0};
};

} // namespace reanimated_core::sm
