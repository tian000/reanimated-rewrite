#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "reanimated_core/CoreLimits.h"
#include "reanimated_core/RNAdapter.h"
#include "reanimated_core/Reanimated/ViewOverlayStore.h"
#include "reanimated_core/StateMachines/CssTransitionMachine.h"
#include "reanimated_core/ThreadSafety.h"

namespace reanimated_core::reanimated {

enum class CssTimingKind : uint8_t {
  Linear,
  Ease,
  EaseIn,
  EaseOut,
  EaseInOut,
  CubicBezier,
  Steps,
};

struct CssTimingConfig {
  CssTimingKind kind{CssTimingKind::Ease};
  double x1{0.25};
  double y1{0.1};
  double x2{0.25};
  double y2{1.0};
  uint32_t stepCount{1};
  bool stepJumpStart{false};
};

struct CssTransitionSpec {
  ViewHandle view{};
  std::string property{};
  double initialValue{0.0};
  double targetValue{0.0};
  double durationMs{300.0};
  double delayMs{0.0};
  CssTimingConfig timing{};
};

struct CssEngineStats {
  uint32_t activeTransitions{0};
  uint64_t totalStarted{0};
  uint64_t totalInterruptions{0};
  uint64_t totalSettled{0};
};

// Native C++ declarative CSS transition evaluator backed by CssTransitionMachine (P1, P6).
// Executes with zero JS wakeups per frame. Mid-flight interruptions always re-target
// from the current displayed value rather than jumping to a stale start value.
class CssEngine {
 public:
  CssEngine() noexcept = default;
  CssEngine(const CssEngine&) = delete;
  CssEngine& operator=(const CssEngine&) = delete;

  // Starts a new transition or smoothly interrupts an in-flight transition for
  // (spec.view.tag, spec.property) starting from its current displayed value.
  bool startOrInterruptTransition(const CssTransitionSpec& spec, double nowMs) RW_EXCLUDES(mu_);
  bool cancelTransition(int32_t viewTag, const std::string& property) RW_EXCLUDES(mu_);
  void removeView(int32_t viewTag) RW_EXCLUDES(mu_);

  // Evaluates all running transitions at nowMs and stages computed props into overlay.
  // Returns the number of transitions stepped or settled.
  size_t tick(double nowMs, ViewOverlayStore& overlay) RW_EXCLUDES(mu_);

  [[nodiscard]] bool currentValue(int32_t viewTag,
                                  const std::string& property,
                                  double* outValue) const RW_EXCLUDES(mu_);
  [[nodiscard]] CssEngineStats stats() const RW_EXCLUDES(mu_);

  [[nodiscard]] static double evaluateTiming(const CssTimingConfig& cfg, double progress) noexcept;

 private:
  struct TransitionKey {
    int32_t viewTag{-1};
    std::string property{};

    bool operator==(const TransitionKey& other) const noexcept {
      return viewTag == other.viewTag && property == other.property;
    }
  };

  struct TransitionKeyHash {
    size_t operator()(const TransitionKey& key) const noexcept {
      const size_t h1 = std::hash<int32_t>{}(key.viewTag);
      const size_t h2 = std::hash<std::string>{}(key.property);
      return h1 ^ (h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2));
    }
  };

  struct ActiveTransition {
    ViewHandle view{};
    sm::CssTransitionMachine machine{};
    double startTimeMs{0.0};
    double durationMs{300.0};
    double delayMs{0.0};
    CssTimingConfig timing{};
  };

  mutable RankedMutex mu_{LockRank::CssEngine};
  std::unordered_map<TransitionKey, ActiveTransition, TransitionKeyHash> transitions_
      RW_GUARDED_BY(mu_);
  uint64_t totalStarted_ RW_GUARDED_BY(mu_){0};
  uint64_t totalInterruptions_ RW_GUARDED_BY(mu_){0};
  uint64_t totalSettled_ RW_GUARDED_BY(mu_){0};
};

} // namespace reanimated_core::reanimated
