#include "reanimated_core/Reanimated/ReanimatedEngine.h"

#include "reanimated_core/ThreadSafety.h"

namespace reanimated_core::reanimated {

FrameTickSummary ReanimatedEngine::onFrameTick(double nowMs) {
  assertNoCoreLockHeldForJsi();

  FrameTickSummary summary{};
  summary.mappersSucceeded = mappers_.runDirtyMappers();
  summary.cssTransitionsEvaluated = css_.tick(nowMs, overlay_);
  summary.viewsFlushed = overlay_.flushToAdapter(adapter_);
  summary.detachedViewsRemoved = layout_.tick(nowMs, adapter_);

  assertNoCoreLockHeldForJsi();
  return summary;
}

} // namespace reanimated_core::reanimated
