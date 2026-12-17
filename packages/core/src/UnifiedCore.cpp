#include "reanimated_core/Assert.h"
#include "reanimated_core/CoreLimits.h"
#include "reanimated_core/RNAdapter.h"
#include "reanimated_core/StateMachines/BundleModeMachine.h"
#include "reanimated_core/StateMachines/CssTransitionMachine.h"
#include "reanimated_core/StateMachines/LayoutAnimationMachine.h"
#include "reanimated_core/StateMachines/MapperLifecycleMachine.h"
#include "reanimated_core/StateMachines/ViewOverlayMachine.h"
#include "reanimated_core/ThreadSafety.h"

namespace reanimated_core {

uint32_t coreProtocolVersion() noexcept {
  assertNoCoreLockHeldForJsi();
  return 1u;
}

} // namespace reanimated_core
