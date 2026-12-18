#pragma once

#include <cstddef>
#include <cstdint>

#include "reanimated_core/CoreLimits.h"

// TigerStyle explicit upper bounds for the Frame subsystem (P2).
//
// Every bound this lane introduces lives here so parallel lanes never need to
// edit the same file. Bounds that already exist as process-wide caps in
// CoreLimits.h are *aliased*, never redefined, so there is exactly one owner
// for each name.

namespace reanimated_core {

// --- Frame codec -------------------------------------------------------------

// Maximum nesting of containers inside one frame. Aliases the core-wide
// serialization cap: the encoder refuses to descend further and the decoder
// refuses to accept a deeper frame.
inline constexpr uint32_t kFrameMaxDepth = kMaxSerializeDepth;

// Maximum encoded frame size. Aliases the core-wide frame cap.
inline constexpr size_t kFrameMaxBytes = kMaxFrameBytes;

static_assert(kFrameMaxDepth == kMaxSerializeDepth,
              "frame depth must stay the core serialization cap");
static_assert(kFrameMaxBytes == kMaxFrameBytes, "frame bytes must stay the core frame cap");

// Wire header: magic "RWF" (3) + version (1) + node count (4) + reserved (4).
inline constexpr uint32_t kFrameVersion = 1;
inline constexpr size_t kFrameHeaderBytes = 12;
inline constexpr size_t kFrameInitialBytes = 4u * 1024u;

// One frame may hold at most this many values (nodes).
inline constexpr uint32_t kFrameMaxNodes = 1u << 20;

// Upper bound on the validator's iterative walk steps (values + container
// closes + object property names). Never a loop bound at runtime: exceeding it
// reports Malformed instead of spinning.
inline constexpr uint32_t kFrameMaxWalkSteps = kFrameMaxNodes * 4u;

// One container may declare at most this many entries (a Map declares 2 values
// per entry on the wire).
inline constexpr uint32_t kFrameMaxContainerEntries = 1u << 18;

// Longest single UTF-8 string / property name, and largest byte blob
// (ArrayBuffer or TypedArray payload) a frame may carry.
inline constexpr size_t kFrameMaxStringBytes = 1u * 1024u * 1024u;
inline constexpr size_t kFrameMaxBlobBytes = 8u * 1024u * 1024u;

// --- Shared graph cache (gate desktop/resend-shared-graph retarget) ----------
//
// Immutable encoded frames kept by native identity so resending a captured
// worklet graph never re-encodes it.

inline constexpr uint32_t kSharedGraphCacheMaxEntries = 512;
inline constexpr size_t kSharedGraphCacheMaxBytes = 32u * 1024u * 1024u;

// --- Worklet registry: compiled code cache -----------------------------------

// Entries kept in the LRU (pinned entries are never evicted).
inline constexpr uint32_t kCodeCacheMaxEntries = 4096;

// Total compiled bytecode bytes the cache may retain.
inline constexpr size_t kCodeCacheMaxBytes = 64u * 1024u * 1024u;

// Strong pins: a pinned entry survives GC and remounts (desktop/code-cache-after-gc).
inline constexpr uint32_t kCodeCacheMaxPins = 4096;

// Immutable per-worklet metadata rows.
inline constexpr uint32_t kCodeCacheMaxMetadata = 4096;

// Largest single compiled-code blob a worklet may register.
inline constexpr size_t kCodeCacheMaxCodeBytes = 4u * 1024u * 1024u;


// --- Bounded key -> slot index (FrameKeyIndex.h) ----------------------------
//
// Used by both Frame caches. The bucket array is kFrameKeyIndexLoadFactor times
// the entry capacity (load <= 12.5%), and a lookup never probes past
// kFrameKeyIndexProbeLimit buckets.

inline constexpr uint32_t kFrameKeyIndexProbeLimit = 32;
inline constexpr uint32_t kFrameKeyIndexLoadFactor = 8;
inline constexpr uint32_t kKeyIndexMaxCapacity = 1u << 20;
inline constexpr size_t kFrameKeyIndexMinBuckets = 64;
inline constexpr size_t kFrameKeyIndexMaxBuckets = 1u << 24;

// --- Shareables / synchronizables -------------------------------------------

// Guests per shareable mirrors the TLA+ verified shareable-host machine bound.
inline constexpr uint32_t kShareableMaxGuests = kMaxGuestsPerShareable;

// Blocking synchronizable gets: bounded waiters and a bounded wait.
inline constexpr uint32_t kSynchronizableMaxWaiters = 128;
inline constexpr uint32_t kSynchronizableDefaultTimeoutMs = 16;
inline constexpr uint32_t kSynchronizableMaxTimeoutMs = 1000;

// --- Stable 0.12.1 interop shim ---------------------------------------------

// Shareables a third-party native consumer may register through StableApi.
inline constexpr uint32_t kStableApiMaxShareables = 1024;

} // namespace reanimated_core
