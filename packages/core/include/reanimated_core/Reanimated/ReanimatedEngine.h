#pragma once

#include <cstdint>

#include "reanimated_core/RNAdapter.h"
#include "reanimated_core/Reanimated/CssEngine.h"
#include "reanimated_core/Reanimated/LayoutAnimationManager.h"
#include "reanimated_core/Reanimated/MapperRegistry.h"
#include "reanimated_core/Reanimated/ViewOverlayStore.h"

namespace reanimated_core::reanimated {

struct FrameTickSummary {
  size_t mappersSucceeded{0};
  size_t cssTransitionsEvaluated{0};
  size_t viewsFlushed{0};
  size_t detachedViewsRemoved{0};
};

// Unified Reanimated Core Engine coordinator (P3, P5, P6, P7).
// Orchestrates ViewOverlayStore, MapperRegistry, LayoutAnimationManager, and CssEngine
// over a single narrow Fabric RNAdapter, never holding any core lock across JSI or
// adapter boundaries.
class ReanimatedEngine {
 public:
  explicit ReanimatedEngine(RNAdapter& adapter) noexcept : adapter_(adapter) {}
  ReanimatedEngine(const ReanimatedEngine&) = delete;
  ReanimatedEngine& operator=(const ReanimatedEngine&) = delete;

  [[nodiscard]] ViewOverlayStore& overlay() noexcept { return overlay_; }
  [[nodiscard]] MapperRegistry& mappers() noexcept { return mappers_; }
  [[nodiscard]] LayoutAnimationManager& layout() noexcept { return layout_; }
  [[nodiscard]] CssEngine& css() noexcept { return css_; }

  [[nodiscard]] FrameTickSummary onFrameTick(double nowMs);

 private:
  RNAdapter& adapter_;
  ViewOverlayStore overlay_{};
  MapperRegistry mappers_{};
  LayoutAnimationManager layout_{};
  CssEngine css_{};
};

} // namespace reanimated_core::reanimated
