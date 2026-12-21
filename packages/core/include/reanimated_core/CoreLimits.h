#pragma once

#include <cstddef>
#include <cstdint>

namespace reanimated_core {

// TigerStyle explicit upper bounds (P2): no unbounded queues, caches, or recursion.
inline constexpr uint32_t kMaxSerializeDepth = 64;
inline constexpr size_t kMaxFrameBytes = 16u * 1024u * 1024u; // 16 MiB
inline constexpr uint32_t kPropNameCacheMaxEntries = 4096;
inline constexpr uint32_t kMaxQueuedBundleJobs = 4096;
inline constexpr uint32_t kMaxMappersPerFrame = 8192;
inline constexpr uint32_t kMaxOverlayBatchSize = 8192;
inline constexpr uint32_t kMaxPendingEventsPerFrame = 2048;
inline constexpr uint32_t kMaxViewsTracked = 65536;
inline constexpr uint32_t kMaxGuestsPerShareable = 64;

// --- Milestone 1 (Step 1): core runtime & Bundle Mode boot bounds (P2, P4, P5) ---

// Generation-checked handle table (P4): bounded slots plus bounded ownership scopes.
inline constexpr uint32_t kMaxHandles = 65536;
inline constexpr uint32_t kMaxOwnershipScopes = 4096;

// Cross-runtime release queue: bounded item storage, bounded drain rounds, bounded batch copy.
inline constexpr uint32_t kMaxReleaseQueueItems = 4096;
inline constexpr uint32_t kMaxReleaseDrainRounds = 8;

// UI run loop: bounded job / microtask / rAF queues and bounded work per drain call.
inline constexpr uint32_t kMaxRunLoopEvents = 4096;
inline constexpr uint32_t kMaxRunLoopJobs = 4096;
inline constexpr uint32_t kMaxRunLoopMicrotasks = 4096;
inline constexpr uint32_t kMaxRafCallbacks = 2048;
inline constexpr uint32_t kMaxRafFinalizers = 2048;
inline constexpr uint32_t kMaxRunLoopDeferredFrames = 2048;
inline constexpr uint32_t kMaxMicrotasksPerDrain = 1024;
inline constexpr uint32_t kMaxRunLoopSteps = 4096;

// Bundle Mode: bytecode bundle size plus bounded drain of queued pre-ready jobs.
inline constexpr size_t kMaxBundleBytes = 16u * 1024u * 1024u; // 16 MiB
inline constexpr uint32_t kMaxBundleJobDrainSteps = 1024;

// Runtime ownership wait-for graph (P3): bounded runtimes, threads, reentry depth, wait rounds.
inline constexpr uint32_t kMaxOwnershipRuntimes = 2048;
inline constexpr uint32_t kMaxOwnershipThreads = 2048;
inline constexpr uint32_t kMaxOwnershipDepth = 8;
inline constexpr uint32_t kMaxOwnershipAcquires = 1u << 24;

} // namespace reanimated_core
