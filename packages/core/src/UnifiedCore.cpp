// Unified C++20 core translation unit: every state machine and runtime module
// header must be self-contained and warning-clean (P1, P2).

#include "reanimated_core/Assert.h"
#include "reanimated_core/CoreLimits.h"
#include "reanimated_core/RNAdapter.h"
#include "reanimated_core/Runtime/BoundedQueue.h"
#include "reanimated_core/Runtime/BundleModeLoader.h"
#include "reanimated_core/Runtime/HandleTable.h"
#include "reanimated_core/Runtime/ReleaseQueue.h"
#include "reanimated_core/Runtime/RunLoop.h"
#include "reanimated_core/StateMachines/AsyncCallMachine.h"
#include "reanimated_core/StateMachines/BundleModeMachine.h"
#include "reanimated_core/StateMachines/CssTransitionMachine.h"
#include "reanimated_core/StateMachines/LayoutAnimationMachine.h"
#include "reanimated_core/StateMachines/MapperLifecycleMachine.h"
#include "reanimated_core/StateMachines/OwnershipMachine.h"
#include "reanimated_core/StateMachines/ReleaseQueueMachine.h"
#include "reanimated_core/StateMachines/RunLoopMachine.h"
#include "reanimated_core/StateMachines/RuntimeLifecycleMachine.h"
#include "reanimated_core/StateMachines/ShareableHostMachine.h"
#include "reanimated_core/StateMachines/ViewOverlayMachine.h"
#include "reanimated_core/ThreadSafety.h"

namespace reanimated_core {

uint32_t coreProtocolVersion() noexcept {
  assertNoCoreLockHeldForJsi();
  return 1u;
}

} // namespace reanimated_core
