#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

#include "reanimated_core/CoreLimits.h"
#include "reanimated_core/RNAdapter.h"
#include "reanimated_core/StateMachines/LayoutAnimationMachine.h"
#include "reanimated_core/ThreadSafety.h"

namespace reanimated_core::reanimated {

struct LayoutAnimationStats {
  uint32_t trackedViews{0};
  uint32_t activeExiting{0};
  uint64_t totalRemoved{0};
  uint64_t duplicateRemovePrevented{0};
};

// Exiting/entering/transitioning view ownership manager backed by LayoutAnimationMachine
// (P1, P5, #8422, #7493). Guarantees every detached exiting view invokes
// RNAdapter::removeDetachedView(tag) at most once and always outside any lock.
class LayoutAnimationManager {
 public:
  LayoutAnimationManager() noexcept = default;
  LayoutAnimationManager(const LayoutAnimationManager&) = delete;
  LayoutAnimationManager& operator=(const LayoutAnimationManager&) = delete;

  bool mountView(int32_t tag, bool hasEntering, double nowMs = 0.0, double enteringDurationMs = 0.0)
      RW_EXCLUDES(mu_);
  bool startLayoutTransition(int32_t tag, double nowMs, double durationMs) RW_EXCLUDES(mu_);
  bool startExiting(int32_t tag, double nowMs, double durationMs) RW_EXCLUDES(mu_);
  bool unmountDirect(int32_t tag) RW_EXCLUDES(mu_);

  // Advances entering/transitioning/exiting timers, detaches finished exiting views,
  // and calls adapter.removeDetachedView(tag) outside the lock (at most once per view).
  size_t tick(double nowMs, RNAdapter& adapter) RW_EXCLUDES(mu_);

  [[nodiscard]] sm::LayoutAnimationState stateOf(int32_t tag) const RW_EXCLUDES(mu_);
  [[nodiscard]] LayoutAnimationStats stats() const RW_EXCLUDES(mu_);

 private:
  struct LayoutEntry {
    sm::LayoutAnimationMachine machine{};
    double endTimeMs{0.0};
  };

  mutable RankedMutex mu_{LockRank::LayoutAnimation};
  std::unordered_map<int32_t, LayoutEntry> entries_ RW_GUARDED_BY(mu_);
  uint64_t totalRemoved_ RW_GUARDED_BY(mu_){0};
  uint64_t duplicateRemovePrevented_ RW_GUARDED_BY(mu_){0};
};

} // namespace reanimated_core::reanimated
