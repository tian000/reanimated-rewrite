#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

#include "reanimated_core/Assert.h"
#include "reanimated_core/Frame/Frame.h"
#include "reanimated_core/Frame/FrameKeyIndex.h"
#include "reanimated_core/Frame/FrameLimits.h"
#include "reanimated_core/ThreadSafety.h"

namespace reanimated_core {

// Bounded, thread-safe cache of immutable encoded frames keyed by native
// identity (P2, P4). This is what makes `desktop/resend-shared-graph` cheap: a
// captured graph is encoded once and the same immutable Frame is handed out on
// every resend instead of rebuilding the graph.
//
// Locking: one leaf mutex. `getOrEncode` runs the encoder with NO lock held
// (P5) and re-checks the cache afterwards, so a slow encoder can never block a
// reader and two threads encoding the same key at most duplicate work once.
//
// Rank note: the Frame subsystem must not edit ThreadSafety.h (owned by another
// lane), so its leaf locks reuse the highest global rank. Never acquire another
// core lock while holding one.
class FrameStore {
 public:
  explicit FrameStore(uint32_t maxEntries = kSharedGraphCacheMaxEntries,
                      size_t maxBytes = kSharedGraphCacheMaxBytes);
  ~FrameStore();

  FrameStore(const FrameStore&) = delete;
  FrameStore& operator=(const FrameStore&) = delete;

  // Caches `frame` under `key` and moves it to most-recently-used. Returns false
  // for key 0, a null frame, or a frame larger than the whole byte budget.
  bool put(uint64_t key, std::shared_ptr<const Frame> frame) RW_EXCLUDES(mu_);

  // Most-recently-used lookup. Returns nullptr on a miss (counted).
  std::shared_ptr<const Frame> lookup(uint64_t key) RW_EXCLUDES(mu_);

  // Encodes exactly once per key: `encode` returns the frame to cache (may
  // return nullptr to record a miss without caching).
  template <typename EncodeFn>
  std::shared_ptr<const Frame> getOrEncode(uint64_t key, EncodeFn&& encode) RW_EXCLUDES(mu_) {
    std::shared_ptr<const Frame> cached = lookup(key);
    if (cached != nullptr) {
      return cached;
    }
    // No lock held across the encoder: it may touch JSI (P5).
    assertNoCoreLockHeldForJsi();
    std::shared_ptr<const Frame> encoded = encode();
    if (encoded == nullptr) {
      return nullptr;
    }
    {
      ScopedLock guard(mu_);
      encodes_ += 1;
      // Two threads may have encoded the same key concurrently: the first one
      // published wins, so every caller sees the SAME immutable frame identity.
      const std::shared_ptr<const Frame> raced = peekLocked(key);
      if (raced != nullptr) {
        return raced;
      }
      if (!putLocked(key, encoded)) {
        // Budget rejected the entry: the freshly encoded frame is still usable.
        return encoded;
      }
      const std::shared_ptr<const Frame> published = peekLocked(key);
      return published != nullptr ? published : encoded;
    }
  }

  bool erase(uint64_t key) RW_EXCLUDES(mu_);
  void clear() RW_EXCLUDES(mu_);

  [[nodiscard]] uint32_t entries() const RW_EXCLUDES(mu_);
  [[nodiscard]] size_t bytes() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t hits() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t misses() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t encodes() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t evictions() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t rejected() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint32_t maxEntries() const noexcept { return maxEntries_; }
  [[nodiscard]] size_t maxBytes() const noexcept { return maxBytes_; }

 private:
  struct StoreEntry {
    std::shared_ptr<const Frame> frame;
    uint64_t key{0};
    uint32_t prev{kKeySlotNone};
    uint32_t next{kKeySlotNone};
    bool used{false};
  };

  std::shared_ptr<const Frame> lookupLocked(uint64_t key, bool countMiss) RW_REQUIRES(mu_);
  std::shared_ptr<const Frame> peekLocked(uint64_t key) RW_REQUIRES(mu_);
  bool putLocked(uint64_t key, const std::shared_ptr<const Frame>& frame) RW_REQUIRES(mu_);
  void linkFront(uint32_t slot) RW_REQUIRES(mu_);
  void unlink(uint32_t slot) RW_REQUIRES(mu_);
  bool evictOne(uint32_t protectedSlot) RW_REQUIRES(mu_);
  [[nodiscard]] uint32_t freeSlotLocked() RW_REQUIRES(mu_);

  mutable RankedMutex mu_{LockRank::CssEngine};
  std::unique_ptr<StoreEntry[]> entries_;
  std::unique_ptr<KeySlotIndex> index_;
  uint32_t maxEntries_{kSharedGraphCacheMaxEntries};
  size_t maxBytes_{kSharedGraphCacheMaxBytes};
  uint32_t liveEntries_{0};
  uint32_t head_{kKeySlotNone};
  uint32_t tail_{kKeySlotNone};
  size_t bytes_{0};
  uint64_t hits_{0};
  uint64_t misses_{0};
  uint64_t encodes_{0};
  uint64_t evictions_{0};
  uint64_t rejected_{0};
};

} // namespace reanimated_core
