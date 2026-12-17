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

} // namespace reanimated_core
