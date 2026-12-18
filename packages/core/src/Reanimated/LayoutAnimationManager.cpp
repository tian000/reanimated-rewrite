#include "reanimated_core/Reanimated/LayoutAnimationManager.h"

#include "reanimated_core/Assert.h"

namespace reanimated_core::reanimated {

bool LayoutAnimationManager::mountView(int32_t tag,
                                       bool hasEntering,
                                       double nowMs,
                                       double enteringDurationMs) {
  RW_ASSERT(tag >= 0);
  ScopedLock lock(mu_);
  auto it = entries_.find(tag);
  if (it == entries_.end()) {
    if (entries_.size() >= kMaxViewsTracked) {
      return false;
    }
    auto [inserted, ok] = entries_.emplace(tag, LayoutEntry{});
    RW_ASSERT(ok);
    it = inserted;
  } else if (it->second.machine.state() == sm::LayoutAnimationState::Removed) {
    const bool reset = it->second.machine.apply(sm::LayoutAnimationEvent::ResetForReuse);
    RW_ASSERT(reset);
  }
  const auto ev = hasEntering ? sm::LayoutAnimationEvent::MountWithEntering
                              : sm::LayoutAnimationEvent::MountDirect;
  const bool accepted = it->second.machine.apply(ev);
  if (accepted && hasEntering) {
    it->second.endTimeMs = nowMs + (enteringDurationMs > 0.0 ? enteringDurationMs : 0.0);
  }
  return accepted;
}

bool LayoutAnimationManager::startLayoutTransition(int32_t tag, double nowMs, double durationMs) {
  ScopedLock lock(mu_);
  auto it = entries_.find(tag);
  if (it == entries_.end()) {
    return false;
  }
  const bool accepted = it->second.machine.apply(sm::LayoutAnimationEvent::StartLayoutTransition);
  if (accepted) {
    it->second.endTimeMs = nowMs + (durationMs > 0.0 ? durationMs : 0.0);
  }
  return accepted;
}

bool LayoutAnimationManager::startExiting(int32_t tag, double nowMs, double durationMs) {
  ScopedLock lock(mu_);
  auto it = entries_.find(tag);
  if (it == entries_.end()) {
    return false;
  }
  const bool accepted = it->second.machine.apply(sm::LayoutAnimationEvent::StartExiting);
  if (accepted) {
    it->second.endTimeMs = nowMs + (durationMs > 0.0 ? durationMs : 0.0);
  }
  return accepted;
}

bool LayoutAnimationManager::unmountDirect(int32_t tag) {
  ScopedLock lock(mu_);
  auto it = entries_.find(tag);
  if (it == entries_.end()) {
    return false;
  }
  if (it->second.machine.state() == sm::LayoutAnimationState::Removed) {
    duplicateRemovePrevented_ += 1;
    return false;
  }
  const bool accepted = it->second.machine.apply(sm::LayoutAnimationEvent::UnmountDirect);
  if (accepted) {
    totalRemoved_ += 1;
  }
  return accepted;
}

size_t LayoutAnimationManager::tick(double nowMs, RNAdapter& adapter) {
  std::vector<int32_t> toRemove;
  {
    ScopedLock lock(mu_);
    for (auto& [tag, entry] : entries_) {
      switch (entry.machine.state()) {
        case sm::LayoutAnimationState::Entering:
          if (nowMs >= entry.endTimeMs) {
            const bool ok = entry.machine.apply(sm::LayoutAnimationEvent::EnteringFinish);
            RW_ASSERT(ok);
          }
          break;
        case sm::LayoutAnimationState::Transitioning:
          if (nowMs >= entry.endTimeMs) {
            const bool ok = entry.machine.apply(sm::LayoutAnimationEvent::FinishLayoutTransition);
            RW_ASSERT(ok);
          }
          break;
        case sm::LayoutAnimationState::Exiting:
          if (nowMs >= entry.endTimeMs) {
            const bool detached = entry.machine.apply(sm::LayoutAnimationEvent::DetachExitedView);
            RW_ASSERT(detached);
            const bool removed = entry.machine.apply(sm::LayoutAnimationEvent::RemoveDetachedView);
            RW_ASSERT(removed);
            totalRemoved_ += 1;
            toRemove.push_back(tag);
          }
          break;
        case sm::LayoutAnimationState::Detached: {
          const bool removed = entry.machine.apply(sm::LayoutAnimationEvent::RemoveDetachedView);
          RW_ASSERT(removed);
          totalRemoved_ += 1;
          toRemove.push_back(tag);
          break;
        }
        case sm::LayoutAnimationState::Unmounted:
        case sm::LayoutAnimationState::Active:
        case sm::LayoutAnimationState::Removed:
          break;
      }
    }
  }

  // P5: invoke RNAdapter::removeDetachedView strictly outside any core lock.
  for (const int32_t tag : toRemove) {
    assertNoCoreLockHeldForJsi();
    adapter.removeDetachedView(tag);
  }
  return toRemove.size();
}

sm::LayoutAnimationState LayoutAnimationManager::stateOf(int32_t tag) const {
  ScopedLock lock(mu_);
  auto it = entries_.find(tag);
  if (it == entries_.end()) {
    return sm::LayoutAnimationState::Unmounted;
  }
  return it->second.machine.state();
}

LayoutAnimationStats LayoutAnimationManager::stats() const {
  ScopedLock lock(mu_);
  LayoutAnimationStats out{};
  out.trackedViews = static_cast<uint32_t>(entries_.size());
  out.totalRemoved = totalRemoved_;
  out.duplicateRemovePrevented = duplicateRemovePrevented_;
  for (const auto& [tag, entry] : entries_) {
    (void)tag;
    if (entry.machine.isOwnedByReanimated()) {
      out.activeExiting += 1;
    }
  }
  return out;
}

} // namespace reanimated_core::reanimated
