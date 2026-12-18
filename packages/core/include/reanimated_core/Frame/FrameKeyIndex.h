#pragma once

// Bounded open-addressing key -> slot index used by the Frame subsystem's two
// caches (shared graph store, compiled code cache).
//
// TigerStyle (P2): the table never grows past its construction-time capacity,
// never probes further than kFrameKeyIndexProbeLimit, and reports "full" instead
// of spinning. Deletion uses backward-shift removal so the table never degrades
// into tombstone chains.
//
// Locking is the caller's business: every method is non-blocking and expects the
// owning cache's mutex to be held.

#include <cstdint>
#include <memory>
#include <vector>

#include "reanimated_core/Assert.h"
#include "reanimated_core/Frame/FrameLimits.h"

namespace reanimated_core {

inline constexpr uint32_t kKeySlotNone = 0xFFFFFFFFu;

class KeySlotIndex {
 public:
  // Capacity is the number of distinct keys the index must hold; the bucket
  // array is sized at 4x that (load factor <= 25%) and rounded to a power of two.
  explicit KeySlotIndex(uint32_t capacity) : capacity_(capacity) {
    RW_ASSERT(capacity > 0);
    RW_ASSERT(capacity <= kKeyIndexMaxCapacity);
    const size_t bucketsCount = bucketCountFor(capacity);
    RW_ASSERT((bucketsCount & (bucketsCount - 1)) == 0);
    buckets_.assign(bucketsCount, 0);
    slots_.assign(bucketsCount, kKeySlotNone);
    used_.assign(bucketsCount, 0);
  }

  KeySlotIndex(const KeySlotIndex&) = delete;
  KeySlotIndex& operator=(const KeySlotIndex&) = delete;
  ~KeySlotIndex() = default;

  // Slot previously registered for `key`, or kKeySlotNone.
  [[nodiscard]] uint32_t find(uint64_t key) const noexcept {
    const size_t mask = buckets_.size() - 1;
    size_t bucket = home(key) & mask;
    for (uint32_t probe = 0; probe < kFrameKeyIndexProbeLimit; ++probe) {
      if (used_[bucket] == 0) {
        return kKeySlotNone;
      }
      if (buckets_[bucket] == key) {
        return slots_[bucket];
      }
      bucket = (bucket + 1) & mask;
    }
    return kKeySlotNone;
  }

  // Registers key -> slot. Returns false when the key already exists or the
  // probe budget is exhausted.
  [[nodiscard]] bool insert(uint64_t key, uint32_t slot) {
    RW_ASSERT(slot != kKeySlotNone);
    const size_t mask = buckets_.size() - 1;
    size_t bucket = home(key) & mask;
    for (uint32_t probe = 0; probe < kFrameKeyIndexProbeLimit; ++probe) {
      if (used_[bucket] == 0) {
        used_[bucket] = 1;
        buckets_[bucket] = key;
        slots_[bucket] = slot;
        count_ += 1;
        RW_ASSERT(count_ <= capacity_);
        return true;
      }
      if (buckets_[bucket] == key) {
        return false;
      }
      bucket = (bucket + 1) & mask;
    }
    return false;
  }

  // Removes `key`, re-homing the entries that had clustered behind it.
  [[nodiscard]] bool erase(uint64_t key) {
    const size_t mask = buckets_.size() - 1;
    size_t bucket = home(key) & mask;
    for (uint32_t probe = 0; probe < kFrameKeyIndexProbeLimit; ++probe) {
      if (used_[bucket] == 0) {
        return false;
      }
      if (buckets_[bucket] == key) {
        break;
      }
      bucket = (bucket + 1) & mask;
    }
    if (used_[bucket] == 0 || buckets_[bucket] != key) {
      return false;
    }
    removeAt(bucket, mask);
    return true;
  }

  void clear() noexcept {
    for (size_t index = 0; index < buckets_.size(); ++index) {
      used_[index] = 0;
    }
    count_ = 0;
  }

  [[nodiscard]] uint32_t count() const noexcept { return count_; }
  [[nodiscard]] uint32_t capacity() const noexcept { return capacity_; }
  [[nodiscard]] size_t bucketCount() const noexcept { return buckets_.size(); }

 private:
  [[nodiscard]] static size_t bucketCountFor(uint32_t capacity) noexcept {
    size_t buckets = kFrameKeyIndexMinBuckets;
    const size_t wanted = static_cast<size_t>(capacity) * kFrameKeyIndexLoadFactor;
    while (buckets < wanted && buckets < kFrameKeyIndexMaxBuckets) {
      buckets <<= 1;
    }
    return buckets;
  }

  [[nodiscard]] static uint64_t home(uint64_t key) noexcept {
    // 64-bit mix so adjacent worklet hashes do not cluster in one bucket.
    uint64_t mixed = key * 0x9E3779B97F4A7C15ull;
    mixed ^= mixed >> 29;
    mixed *= 0xBF58476D1CE4E5B9ull;
    mixed ^= mixed >> 32;
    return mixed;
  }

  void removeAt(size_t hole, size_t mask) {
    used_[hole] = 0;
    count_ -= 1;
    size_t probe = (hole + 1) & mask;
    while (used_[probe] != 0) {
      const uint64_t key = buckets_[probe];
      const size_t wanted = static_cast<size_t>(home(key) & mask);
      // Move the entry back into the hole when its home slot lies cyclically
      // in (hole, probe].
      const bool movable = (hole <= probe) ? (wanted <= hole || wanted > probe)
                                          : (wanted <= hole && wanted > probe);
      if (movable) {
        buckets_[hole] = key;
        slots_[hole] = slots_[probe];
        used_[hole] = 1;
        used_[probe] = 0;
        hole = probe;
      }
      probe = (probe + 1) & mask;
    }
  }

  uint32_t capacity_{0};
  std::vector<uint64_t> buckets_;
  std::vector<uint32_t> slots_;
  std::vector<uint8_t> used_;
  uint32_t count_{0};
};

} // namespace reanimated_core
