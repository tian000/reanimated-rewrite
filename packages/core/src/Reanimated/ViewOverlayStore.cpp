#include "reanimated_core/Reanimated/ViewOverlayStore.h"

#include "reanimated_core/Assert.h"

namespace reanimated_core::reanimated {

namespace {

void mergePropsInto(const PropMap& src, PropMap& dst) {
  for (const auto& [key, value] : src) {
    dst[key] = value;
  }
}

} // namespace

ViewHandle ViewOverlayStore::mountView(int32_t tag) {
  RW_ASSERT(tag >= 0);
  ScopedLock lock(mu_);
  auto it = views_.find(tag);
  if (it == views_.end()) {
    if (views_.size() >= kMaxViewsTracked) {
      return ViewHandle{-1, 0};
    }
    auto [inserted, ok] = views_.emplace(tag, ViewEntry{});
    RW_ASSERT(ok);
    it = inserted;
  }
  ViewEntry& entry = it->second;
  if (entry.machine.state() != sm::ViewOverlayState::Unmounted) {
    (void)entry.machine.apply(sm::ViewOverlayEvent::Unmount);
  }
  const sm::ViewOverlayResult res = entry.machine.apply(sm::ViewOverlayEvent::Mount);
  RW_ASSERT(res.accepted);
  entry.committedProps.clear();
  entry.pendingProps.clear();
  entry.settledProps.clear();
  entry.hasSettledProps = false;
  return ViewHandle{tag, res.generation};
}

bool ViewOverlayStore::unmountView(int32_t tag) {
  ScopedLock lock(mu_);
  auto it = views_.find(tag);
  if (it == views_.end()) {
    return false;
  }
  ViewEntry& entry = it->second;
  const sm::ViewOverlayResult res = entry.machine.apply(sm::ViewOverlayEvent::Unmount);
  if (res.accepted) {
    entry.pendingProps.clear();
    entry.committedProps.clear();
    entry.settledProps.clear();
    entry.hasSettledProps = false;
  }
  return res.accepted;
}

bool ViewOverlayStore::stageProps(ViewHandle handle, PropMap props) {
  ScopedLock lock(mu_);
  if (!handle.valid()) {
    droppedStaleUnknown_ += 1;
    return false;
  }
  auto it = views_.find(handle.tag);
  if (it == views_.end()) {
    droppedStaleUnknown_ += 1;
    return false;
  }
  ViewEntry& entry = it->second;
  const sm::ViewOverlayResult res =
      entry.machine.apply(sm::ViewOverlayEvent::StageUpdate, handle.generation);
  if (!res.accepted) {
    return false;
  }
  mergePropsInto(props, entry.pendingProps);
  if (globalEventDepth_ > 0) {
    deferredEventWrites_ += 1;
  }
  return true;
}

bool ViewOverlayStore::settleView(ViewHandle handle) {
  ScopedLock lock(mu_);
  if (!handle.valid()) {
    return false;
  }
  auto it = views_.find(handle.tag);
  if (it == views_.end()) {
    return false;
  }
  ViewEntry& entry = it->second;
  if (entry.machine.generation() != handle.generation) {
    return false;
  }
  const sm::ViewOverlayResult res = entry.machine.apply(sm::ViewOverlayEvent::Settle);
  if (!res.accepted) {
    return false;
  }
  mergePropsInto(entry.pendingProps, entry.committedProps);
  entry.settledProps = entry.committedProps;
  entry.hasSettledProps = !entry.settledProps.empty();
  return true;
}

bool ViewOverlayStore::onReactCommit(int32_t tag, PropMap* outPreservedProps) {
  ScopedLock lock(mu_);
  auto it = views_.find(tag);
  if (it == views_.end()) {
    return false;
  }
  ViewEntry& entry = it->second;
  if (entry.machine.state() == sm::ViewOverlayState::Settled) {
    const sm::ViewOverlayResult res = entry.machine.apply(sm::ViewOverlayEvent::CommitMerge);
    RW_ASSERT(res.accepted);
    if (entry.hasSettledProps) {
      mergePropsInto(entry.settledProps, entry.committedProps);
      settledPreservedCount_ += 1;
      if (outPreservedProps != nullptr) {
        *outPreservedProps = entry.settledProps;
      }
      return true;
    }
  }
  if (entry.hasSettledProps && entry.machine.state() != sm::ViewOverlayState::Unmounted) {
    settledPreservedCount_ += 1;
    if (outPreservedProps != nullptr) {
      *outPreservedProps = entry.settledProps;
    }
    return true;
  }
  return false;
}

void ViewOverlayStore::beginEventDispatch() {
  ScopedLock lock(mu_);
  globalEventDepth_ += 1;
  for (auto& [tag, entry] : views_) {
    (void)tag;
    (void)entry.machine.apply(sm::ViewOverlayEvent::EnterEvent);
  }
}

void ViewOverlayStore::endEventDispatch() {
  ScopedLock lock(mu_);
  RW_ASSERT(globalEventDepth_ > 0);
  globalEventDepth_ -= 1;
  for (auto& [tag, entry] : views_) {
    (void)tag;
    (void)entry.machine.apply(sm::ViewOverlayEvent::ExitEvent);
  }
}

size_t ViewOverlayStore::flushToAdapter(RNAdapter& adapter) {
  std::vector<std::pair<ViewHandle, PropMap>> batch;
  {
    ScopedLock lock(mu_);
    if (globalEventDepth_ > 0) {
      return 0;
    }
    for (auto& [tag, entry] : views_) {
      if (batch.size() >= kMaxOverlayBatchSize) {
        break;
      }
      if (entry.machine.state() != sm::ViewOverlayState::Dirty) {
        continue;
      }
      const sm::ViewOverlayResult res = entry.machine.apply(sm::ViewOverlayEvent::BeginFrameFlush);
      if (!res.accepted) {
        continue;
      }
      mergePropsInto(entry.pendingProps, entry.committedProps);
      batch.emplace_back(ViewHandle{tag, res.generation}, std::move(entry.pendingProps));
      entry.pendingProps.clear();
    }
  }

  if (batch.empty()) {
    return 0;
  }

  // P5: RNAdapter call runs strictly outside any core lock.
  assertNoCoreLockHeldForJsi();
  adapter.applyPropsOverlay(batch);

  {
    ScopedLock lock(mu_);
    for (const auto& [handle, props] : batch) {
      (void)props;
      auto it = views_.find(handle.tag);
      if (it != views_.end() && it->second.machine.state() == sm::ViewOverlayState::Flushing) {
        const sm::ViewOverlayResult done =
            it->second.machine.apply(sm::ViewOverlayEvent::CompleteFrameFlush);
        RW_ASSERT(done.accepted);
      }
    }
    flushedBatches_ += 1;
    flushedViewUpdates_ += batch.size();
  }
  return batch.size();
}

bool ViewOverlayStore::readEffectiveProps(ViewHandle handle, PropMap* outProps) const {
  RW_ASSERT(outProps != nullptr);
  ScopedLock lock(mu_);
  auto it = views_.find(handle.tag);
  if (it == views_.end() || it->second.machine.generation() != handle.generation ||
      it->second.machine.state() == sm::ViewOverlayState::Unmounted) {
    return false;
  }
  PropMap merged = it->second.committedProps;
  mergePropsInto(it->second.pendingProps, merged);
  *outProps = std::move(merged);
  return true;
}

ViewOverlayStats ViewOverlayStore::stats() const {
  ScopedLock lock(mu_);
  ViewOverlayStats out{};
  out.droppedStaleCount = droppedStaleUnknown_;
  out.deferredEventWrites = deferredEventWrites_;
  out.flushedBatches = flushedBatches_;
  out.flushedViewUpdates = flushedViewUpdates_;
  out.settledPreservedCount = settledPreservedCount_;
  for (const auto& [tag, entry] : views_) {
    (void)tag;
    out.droppedStaleCount += entry.machine.droppedStaleCount();
    if (entry.machine.state() != sm::ViewOverlayState::Unmounted) {
      out.mountedCount += 1;
    }
  }
  return out;
}

} // namespace reanimated_core::reanimated
