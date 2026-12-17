#pragma once

#include <cstdint>

#include "reanimated_core/Assert.h"

namespace reanimated_core::sm {

// 1:1 mirror of specs/mapper-lifecycle/MapperLifecycle.tla (P1, P6).
enum class MapperState : uint8_t {
  Idle,
  Dirty,
  Running,
  Faulted,
  Stopped,
};

enum class MapperEvent : uint8_t {
  MarkDirty,
  BeginRun,
  RunSuccess,
  RunFault,
  Stop,
};

class MapperLifecycleMachine {
 public:
  [[nodiscard]] MapperState state() const noexcept { return state_; }
  [[nodiscard]] bool isFaulted() const noexcept { return state_ == MapperState::Faulted; }
  [[nodiscard]] bool isStopped() const noexcept { return state_ == MapperState::Stopped; }
  [[nodiscard]] uint32_t runCount() const noexcept { return runCount_; }

  bool apply(MapperEvent event) noexcept {
    bool accepted = false;
    switch (event) {
      case MapperEvent::MarkDirty:
        if (state_ == MapperState::Idle) {
          state_ = MapperState::Dirty;
          accepted = true;
        }
        break;
      case MapperEvent::BeginRun:
        if (state_ == MapperState::Dirty) {
          state_ = MapperState::Running;
          runCount_ += 1;
          accepted = true;
        }
        break;
      case MapperEvent::RunSuccess:
        if (state_ == MapperState::Running) {
          state_ = MapperState::Idle;
          accepted = true;
        }
        break;
      case MapperEvent::RunFault:
        if (state_ == MapperState::Running) {
          state_ = MapperState::Faulted;
          accepted = true;
        }
        break;
      case MapperEvent::Stop:
        if (state_ != MapperState::Running && state_ != MapperState::Stopped) {
          state_ = MapperState::Stopped;
          accepted = true;
        }
        break;
    }
    checkInvariants();
    return accepted;
  }

  void checkInvariants() const noexcept {
    // Once Faulted or Stopped, a mapper can never be Running.
    if (state_ == MapperState::Faulted || state_ == MapperState::Stopped) {
      RW_ASSERT(state_ != MapperState::Running);
    }
  }

 private:
  MapperState state_{MapperState::Idle};
  uint32_t runCount_{0};
};

} // namespace reanimated_core::sm
