#pragma once

#include <cstdint>

#include "reanimated_core/Assert.h"
#include "reanimated_core/CoreLimits.h"

namespace reanimated_core::sm {

// 1:1 mirror of specs/bundle-mode/BundleModeLifecycle.tla (P1, P7).
enum class BundleModeState : uint8_t {
  Created,
  LoadingBundle,
  Ready,
  Reloading,
  Destroyed,
};

enum class BundleModeEvent : uint8_t {
  StartBundleLoad,
  EnqueueJob,
  BundleLoadSucceed,
  BundleLoadFail,
  BeginJob,
  FinishJob,
  BeginReload,
  CompleteReload,
  Destroy,
};

class BundleModeMachine {
 public:
  explicit BundleModeMachine(uint32_t maxJobs = kMaxQueuedBundleJobs) noexcept
      : maxJobs_(maxJobs) {
    RW_ASSERT(maxJobs_ > 0);
  }

  [[nodiscard]] BundleModeState state() const noexcept { return state_; }
  [[nodiscard]] bool threadAlive() const noexcept {
    return state_ == BundleModeState::LoadingBundle || state_ == BundleModeState::Ready ||
           state_ == BundleModeState::Reloading;
  }
  [[nodiscard]] bool bundleLoaded() const noexcept {
    return state_ == BundleModeState::Ready || state_ == BundleModeState::Reloading;
  }
  [[nodiscard]] uint32_t queuedJobs() const noexcept { return queuedJobs_; }
  [[nodiscard]] uint32_t runningJobs() const noexcept { return runningJobs_; }

  bool apply(BundleModeEvent event) noexcept {
    bool accepted = false;
    switch (event) {
      case BundleModeEvent::StartBundleLoad:
        if (state_ == BundleModeState::Created) {
          state_ = BundleModeState::LoadingBundle;
          accepted = true;
        }
        break;
      case BundleModeEvent::EnqueueJob:
        if ((state_ == BundleModeState::LoadingBundle || state_ == BundleModeState::Ready) &&
            queuedJobs_ < maxJobs_) {
          queuedJobs_ += 1;
          accepted = true;
        }
        break;
      case BundleModeEvent::BundleLoadSucceed:
        if (state_ == BundleModeState::LoadingBundle) {
          state_ = BundleModeState::Ready;
          accepted = true;
        }
        break;
      case BundleModeEvent::BundleLoadFail:
        if (state_ == BundleModeState::LoadingBundle) {
          state_ = BundleModeState::Destroyed;
          queuedJobs_ = 0;
          runningJobs_ = 0;
          accepted = true;
        }
        break;
      case BundleModeEvent::BeginJob:
        if (state_ == BundleModeState::Ready && queuedJobs_ > 0 && runningJobs_ == 0) {
          queuedJobs_ -= 1;
          runningJobs_ = 1;
          accepted = true;
        }
        break;
      case BundleModeEvent::FinishJob:
        if ((state_ == BundleModeState::Ready || state_ == BundleModeState::Reloading) &&
            runningJobs_ == 1) {
          runningJobs_ = 0;
          accepted = true;
        }
        break;
      case BundleModeEvent::BeginReload:
        if (state_ == BundleModeState::Ready) {
          state_ = BundleModeState::Reloading;
          queuedJobs_ = 0;
          accepted = true;
        }
        break;
      case BundleModeEvent::CompleteReload:
        if (state_ == BundleModeState::Reloading && runningJobs_ == 0) {
          state_ = BundleModeState::LoadingBundle;
          accepted = true;
        }
        break;
      case BundleModeEvent::Destroy:
        if (state_ != BundleModeState::Destroyed && runningJobs_ == 0) {
          state_ = BundleModeState::Destroyed;
          queuedJobs_ = 0;
          accepted = true;
        }
        break;
    }
    checkInvariants();
    return accepted;
  }

  void checkInvariants() const noexcept {
    // TLA+ NoJobBeforeBundleReady
    if (runningJobs_ > 0) {
      RW_ASSERT(bundleLoaded());
      RW_ASSERT(state_ == BundleModeState::Ready || state_ == BundleModeState::Reloading);
    }
    // TLA+ NoOrphanAfterDestroy
    if (state_ == BundleModeState::Destroyed) {
      RW_ASSERT(!threadAlive());
      RW_ASSERT(!bundleLoaded());
      RW_ASSERT(queuedJobs_ == 0);
      RW_ASSERT(runningJobs_ == 0);
    }
    RW_ASSERT(queuedJobs_ <= maxJobs_);
    RW_ASSERT(runningJobs_ <= 1);
  }

 private:
  BundleModeState state_{BundleModeState::Created};
  uint32_t maxJobs_{kMaxQueuedBundleJobs};
  uint32_t queuedJobs_{0};
  uint32_t runningJobs_{0};
};

} // namespace reanimated_core::sm
