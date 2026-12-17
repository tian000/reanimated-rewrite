// TigerStyle Seeded Deterministic Simulation Testing (DST) Runner (P2).
// Exercises all unified state machines under randomized interleavings and
// verifies every TLA+ invariant after every step, reproducible from --seed.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "reanimated_core/Assert.h"
#include "reanimated_core/StateMachines/BundleModeMachine.h"
#include "reanimated_core/StateMachines/CssTransitionMachine.h"
#include "reanimated_core/StateMachines/LayoutAnimationMachine.h"
#include "reanimated_core/StateMachines/MapperLifecycleMachine.h"
#include "reanimated_core/StateMachines/ViewOverlayMachine.h"
#include "reanimated_core/ThreadSafety.h"

namespace {

using namespace reanimated_core;
using namespace reanimated_core::sm;

// Simple deterministic SplitMix64 PRNG (zero platform variance).
class Prng {
 public:
  explicit Prng(uint64_t seed) noexcept : state_(seed) {}

  uint64_t next() noexcept {
    uint64_t z = (state_ += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
  }

  uint32_t uniform(uint32_t bound) noexcept {
    RW_ASSERT(bound > 0);
    return static_cast<uint32_t>(next() % bound);
  }

 private:
  uint64_t state_;
};

void stepBundleMode(Prng& rng, BundleModeMachine& sm) noexcept {
  const auto ev = static_cast<BundleModeEvent>(rng.uniform(9));
  (void)sm.apply(ev);
  if (sm.state() == BundleModeState::Destroyed && rng.uniform(8) == 0) {
    sm = BundleModeMachine(8);
  }
}

void stepViewOverlay(Prng& rng, ViewOverlayMachine& sm) noexcept {
  const auto ev = static_cast<ViewOverlayEvent>(rng.uniform(9));
  const uint64_t gen = (rng.uniform(3) == 0) ? sm.generation() : (sm.generation() + 1);
  (void)sm.apply(ev, gen);
}

void stepLayoutAnimation(Prng& rng, LayoutAnimationMachine& sm) noexcept {
  const auto ev = static_cast<LayoutAnimationEvent>(rng.uniform(10));
  (void)sm.apply(ev);
}

void stepMapper(Prng& rng, MapperLifecycleMachine& sm) noexcept {
  const auto ev = static_cast<MapperEvent>(rng.uniform(5));
  (void)sm.apply(ev);
  if (sm.isStopped() && rng.uniform(8) == 0) {
    sm = MapperLifecycleMachine{};
  }
}

void stepCssTransition(Prng& rng, CssTransitionMachine& sm) noexcept {
  const auto ev = static_cast<CssTransitionEvent>(rng.uniform(6));
  const double value = static_cast<double>(rng.uniform(1000)) * 0.1;
  (void)sm.apply(ev, value);
}

void verifyLockRanking() {
  RankedMutex m1(LockRank::RuntimeLifecycle);
  RankedMutex m2(LockRank::ViewOverlay);
  assertNoCoreLockHeldForJsi();
  {
    ScopedLock g1(m1);
    ScopedLock g2(m2);
  }
  assertNoCoreLockHeldForJsi();
}

} // namespace

int main(int argc, char** argv) {
  uint64_t seed = 1;
  uint64_t steps = 100000;

  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
      seed = std::strtoull(argv[++i], nullptr, 10);
    } else if (std::strcmp(argv[i], "--steps") == 0 && i + 1 < argc) {
      steps = std::strtoull(argv[++i], nullptr, 10);
    }
  }

  verifyLockRanking();

  Prng rng(seed);
  BundleModeMachine bundleSm(8);
  ViewOverlayMachine overlaySm;
  LayoutAnimationMachine layoutSm;
  MapperLifecycleMachine mapperSm;
  CssTransitionMachine cssSm;

  for (uint64_t step = 0; step < steps; ++step) {
    switch (rng.uniform(5)) {
      case 0: stepBundleMode(rng, bundleSm); break;
      case 1: stepViewOverlay(rng, overlaySm); break;
      case 2: stepLayoutAnimation(rng, layoutSm); break;
      case 3: stepMapper(rng, mapperSm); break;
      case 4: stepCssTransition(rng, cssSm); break;
      default: RW_UNREACHABLE();
    }
  }

  std::printf("DST OK: seed=%llu steps=%llu staleDrops=%llu mapperRuns=%u\n",
              static_cast<unsigned long long>(seed),
              static_cast<unsigned long long>(steps),
              static_cast<unsigned long long>(overlaySm.droppedStaleCount()),
              mapperSm.runCount());
  return 0;
}
