#include "reanimated_core/Reanimated/CssEngine.h"

#include <algorithm>
#include <cmath>

#include "reanimated_core/Assert.h"

namespace reanimated_core::reanimated {

namespace {

double sampleBezier(double p1, double p2, double t) noexcept {
  const double inv = 1.0 - t;
  return 3.0 * inv * inv * t * p1 + 3.0 * inv * t * t * p2 + t * t * t;
}

double solveCubicBezier(double x1, double y1, double x2, double y2, double x) noexcept {
  if (x <= 0.0) {
    return 0.0;
  }
  if (x >= 1.0) {
    return 1.0;
  }
  double lo = 0.0;
  double hi = 1.0;
  double mid = x;
  for (uint32_t iter = 0; iter < 16; ++iter) {
    mid = 0.5 * (lo + hi);
    const double est = sampleBezier(x1, x2, mid);
    if (est < x) {
      lo = mid;
    } else {
      hi = mid;
    }
  }
  return sampleBezier(y1, y2, mid);
}

} // namespace

double CssEngine::evaluateTiming(const CssTimingConfig& cfg, double progress) noexcept {
  const double clamped = std::clamp(progress, 0.0, 1.0);
  switch (cfg.kind) {
    case CssTimingKind::Linear:
      return clamped;
    case CssTimingKind::Ease:
      return solveCubicBezier(0.25, 0.1, 0.25, 1.0, clamped);
    case CssTimingKind::EaseIn:
      return solveCubicBezier(0.42, 0.0, 1.0, 1.0, clamped);
    case CssTimingKind::EaseOut:
      return solveCubicBezier(0.0, 0.0, 0.58, 1.0, clamped);
    case CssTimingKind::EaseInOut:
      return solveCubicBezier(0.42, 0.0, 0.58, 1.0, clamped);
    case CssTimingKind::CubicBezier:
      return solveCubicBezier(cfg.x1, cfg.y1, cfg.x2, cfg.y2, clamped);
    case CssTimingKind::Steps: {
      const uint32_t steps = cfg.stepCount > 0 ? cfg.stepCount : 1;
      const double scaled = clamped * static_cast<double>(steps);
      const double stepped =
          cfg.stepJumpStart ? std::ceil(scaled) : std::floor(scaled);
      return std::clamp(stepped / static_cast<double>(steps), 0.0, 1.0);
    }
  }
  RW_UNREACHABLE();
}

bool CssEngine::startOrInterruptTransition(const CssTransitionSpec& spec, double nowMs) {
  if (!spec.view.valid() || spec.property.empty()) {
    return false;
  }
  ScopedLock lock(mu_);
  const TransitionKey key{spec.view.tag, spec.property};
  auto it = transitions_.find(key);
  if (it == transitions_.end()) {
    if (transitions_.size() >= kMaxViewsTracked) {
      return false;
    }
    ActiveTransition entry{};
    entry.view = spec.view;
    entry.startTimeMs = nowMs;
    entry.durationMs = spec.durationMs > 0.0 ? spec.durationMs : 0.0;
    entry.delayMs = spec.delayMs > 0.0 ? spec.delayMs : 0.0;
    entry.timing = spec.timing;
    // Seed currentValue to spec.initialValue by starting and stepping if needed.
    RW_ASSERT(entry.machine.apply(sm::CssTransitionEvent::Start, spec.initialValue));
    RW_ASSERT(entry.machine.apply(sm::CssTransitionEvent::Settle));
    RW_ASSERT(entry.machine.apply(sm::CssTransitionEvent::Start, spec.targetValue));
    transitions_.emplace(key, std::move(entry));
    totalStarted_ += 1;
    return true;
  }

  ActiveTransition& entry = it->second;
  entry.view = spec.view;
  entry.startTimeMs = nowMs;
  entry.durationMs = spec.durationMs > 0.0 ? spec.durationMs : 0.0;
  entry.delayMs = spec.delayMs > 0.0 ? spec.delayMs : 0.0;
  entry.timing = spec.timing;

  switch (entry.machine.state()) {
    case sm::CssTransitionState::Running: {
      // Smooth mid-flight interruption: startValue becomes currentValue (never stale start).
      const bool ok = entry.machine.apply(sm::CssTransitionEvent::Interrupt, spec.targetValue);
      RW_ASSERT(ok);
      totalInterruptions_ += 1;
      return true;
    }
    case sm::CssTransitionState::Idle:
    case sm::CssTransitionState::Settled: {
      const bool ok = entry.machine.apply(sm::CssTransitionEvent::Start, spec.targetValue);
      RW_ASSERT(ok);
      totalStarted_ += 1;
      return true;
    }
    case sm::CssTransitionState::Cancelled: {
      RW_ASSERT(entry.machine.apply(sm::CssTransitionEvent::Reset));
      RW_ASSERT(entry.machine.apply(sm::CssTransitionEvent::Start, spec.targetValue));
      totalStarted_ += 1;
      return true;
    }
  }
  RW_UNREACHABLE();
}

bool CssEngine::cancelTransition(int32_t viewTag, const std::string& property) {
  ScopedLock lock(mu_);
  auto it = transitions_.find(TransitionKey{viewTag, property});
  if (it == transitions_.end()) {
    return false;
  }
  return it->second.machine.apply(sm::CssTransitionEvent::Cancel);
}

void CssEngine::removeView(int32_t viewTag) {
  ScopedLock lock(mu_);
  for (auto it = transitions_.begin(); it != transitions_.end();) {
    if (it->first.viewTag == viewTag) {
      it = transitions_.erase(it);
    } else {
      ++it;
    }
  }
}

size_t CssEngine::tick(double nowMs, ViewOverlayStore& overlay) {
  struct StagedUpdate {
    ViewHandle view{};
    std::string property{};
    double value{0.0};
    bool settled{false};
  };

  std::vector<StagedUpdate> updates;
  {
    ScopedLock lock(mu_);
    for (auto& [key, entry] : transitions_) {
      if (entry.machine.state() != sm::CssTransitionState::Running) {
        continue;
      }
      const double elapsed = nowMs - (entry.startTimeMs + entry.delayMs);
      if (elapsed < 0.0) {
        continue;
      }
      if (entry.durationMs <= 0.0 || elapsed >= entry.durationMs) {
        const bool settled = entry.machine.apply(sm::CssTransitionEvent::Settle);
        RW_ASSERT(settled);
        totalSettled_ += 1;
        updates.push_back(StagedUpdate{entry.view, key.property, entry.machine.currentValue(), true});
      } else {
        const double rawProgress = elapsed / entry.durationMs;
        const double eased = evaluateTiming(entry.timing, rawProgress);
        const double nextVal =
            entry.machine.startValue() +
            (entry.machine.targetValue() - entry.machine.startValue()) * eased;
        const bool stepped = entry.machine.apply(sm::CssTransitionEvent::Step, nextVal);
        RW_ASSERT(stepped);
        updates.push_back(StagedUpdate{entry.view, key.property, nextVal, false});
      }
    }
  }

  // P5: stage into ViewOverlayStore strictly after releasing CssEngine lock (respects lock rank!).
  for (const StagedUpdate& update : updates) {
    PropMap props;
    props.emplace(update.property, PropValue(update.value));
    (void)overlay.stageProps(update.view, std::move(props));
    if (update.settled) {
      (void)overlay.settleView(update.view);
    }
  }
  return updates.size();
}

bool CssEngine::currentValue(int32_t viewTag, const std::string& property, double* outValue) const {
  RW_ASSERT(outValue != nullptr);
  ScopedLock lock(mu_);
  auto it = transitions_.find(TransitionKey{viewTag, property});
  if (it == transitions_.end()) {
    return false;
  }
  *outValue = it->second.machine.currentValue();
  return true;
}

CssEngineStats CssEngine::stats() const {
  ScopedLock lock(mu_);
  CssEngineStats out{};
  out.totalStarted = totalStarted_;
  out.totalInterruptions = totalInterruptions_;
  out.totalSettled = totalSettled_;
  for (const auto& [key, entry] : transitions_) {
    (void)key;
    if (entry.machine.state() == sm::CssTransitionState::Running) {
      out.activeTransitions += 1;
    }
  }
  return out;
}

} // namespace reanimated_core::reanimated
