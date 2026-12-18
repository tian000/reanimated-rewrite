#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "reanimated_core/CoreLimits.h"
#include "reanimated_core/RNAdapter.h"
#include "reanimated_core/StateMachines/ViewOverlayMachine.h"
#include "reanimated_core/ThreadSafety.h"

namespace reanimated_core::reanimated {

struct ViewOverlayStats {
  uint64_t mountedCount{0};
  uint64_t droppedStaleCount{0};
  uint64_t deferredEventWrites{0};
  uint64_t flushedBatches{0};
  uint64_t flushedViewUpdates{0};
  uint64_t settledPreservedCount{0};
};

// Generation-checked view props overlay backed by ViewOverlayMachine (P1, P5, P6).
// - Stale writes to unmounted views or old generations are dropped silently (#10280).
// - Updates during native event dispatch are staged in Dirty and never flushed inline.
// - Settled props persist across subsequent Fabric React re-commits (#9635).
// - flushToAdapter() copies the dirty batch under lock, releases the lock, and calls
//   RNAdapter::applyPropsOverlay() with zero core locks held (P5).
class ViewOverlayStore {
 public:
  ViewOverlayStore() noexcept = default;
  ViewOverlayStore(const ViewOverlayStore&) = delete;
  ViewOverlayStore& operator=(const ViewOverlayStore&) = delete;

  [[nodiscard]] ViewHandle mountView(int32_t tag) RW_EXCLUDES(mu_);
  bool unmountView(int32_t tag) RW_EXCLUDES(mu_);

  bool stageProps(ViewHandle handle, PropMap props) RW_EXCLUDES(mu_);
  bool settleView(ViewHandle handle) RW_EXCLUDES(mu_);

  // Called by the narrow Fabric commit hook (P5): merges React commit without
  // clobbering settled animated props and returns any overlay props that must
  // be preserved on top of the committed ShadowNode.
  bool onReactCommit(int32_t tag, PropMap* outPreservedProps) RW_EXCLUDES(mu_);

  void beginEventDispatch() RW_EXCLUDES(mu_);
  void endEventDispatch() RW_EXCLUDES(mu_);

  // Copies up to kMaxOverlayBatchSize dirty views under lock, releases lock,
  // and applies to RNAdapter outside the lock. Returns number of views flushed.
  size_t flushToAdapter(RNAdapter& adapter) RW_EXCLUDES(mu_);

  [[nodiscard]] bool readEffectiveProps(ViewHandle handle, PropMap* outProps) const RW_EXCLUDES(mu_);
  [[nodiscard]] ViewOverlayStats stats() const RW_EXCLUDES(mu_);

 private:
  struct ViewEntry {
    sm::ViewOverlayMachine machine{};
    PropMap committedProps{};
    PropMap pendingProps{};
    PropMap settledProps{};
    bool hasSettledProps{false};
  };

  mutable RankedMutex mu_{LockRank::ViewOverlay};
  std::unordered_map<int32_t, ViewEntry> views_ RW_GUARDED_BY(mu_);
  uint32_t globalEventDepth_ RW_GUARDED_BY(mu_){0};
  uint64_t droppedStaleUnknown_ RW_GUARDED_BY(mu_){0};
  uint64_t deferredEventWrites_ RW_GUARDED_BY(mu_){0};
  uint64_t flushedBatches_ RW_GUARDED_BY(mu_){0};
  uint64_t flushedViewUpdates_ RW_GUARDED_BY(mu_){0};
  uint64_t settledPreservedCount_ RW_GUARDED_BY(mu_){0};
};

} // namespace reanimated_core::reanimated
