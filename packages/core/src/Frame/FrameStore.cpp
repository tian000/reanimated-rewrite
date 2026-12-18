#include "reanimated_core/Frame/FrameStore.h"

#include <utility>

namespace reanimated_core {

FrameStore::FrameStore(uint32_t maxEntries, size_t maxBytes)
    : maxEntries_(maxEntries), maxBytes_(maxBytes) {
  RW_ASSERT(maxEntries_ > 0);
  RW_ASSERT(maxBytes_ > 0);
  RW_ASSERT(maxEntries_ <= kKeyIndexMaxCapacity);
  entries_ = std::make_unique<StoreEntry[]>(maxEntries_);
  index_ = std::make_unique<KeySlotIndex>(maxEntries_);
}

FrameStore::~FrameStore() = default;

void FrameStore::linkFront(uint32_t slot) {
  StoreEntry& entry = entries_[slot];
  entry.prev = kKeySlotNone;
  entry.next = head_;
  if (head_ != kKeySlotNone) {
    entries_[head_].prev = slot;
  }
  head_ = slot;
  if (tail_ == kKeySlotNone) {
    tail_ = slot;
  }
}

void FrameStore::unlink(uint32_t slot) {
  StoreEntry& entry = entries_[slot];
  if (entry.prev != kKeySlotNone) {
    entries_[entry.prev].next = entry.next;
  } else {
    head_ = entry.next;
  }
  if (entry.next != kKeySlotNone) {
    entries_[entry.next].prev = entry.prev;
  } else {
    tail_ = entry.prev;
  }
  entry.prev = kKeySlotNone;
  entry.next = kKeySlotNone;
}

uint32_t FrameStore::freeSlotLocked() {
  for (uint32_t slot = 0; slot < maxEntries_; ++slot) {
    if (!entries_[slot].used) {
      return slot;
    }
  }
  return kKeySlotNone;
}

bool FrameStore::evictOne(uint32_t protectedSlot) {
  uint32_t slot = tail_;
  while (slot != kKeySlotNone) {
    if (slot != protectedSlot) {
      RW_ASSERT(entries_[slot].used);
      RW_ASSERT(entries_[slot].frame != nullptr);
      bytes_ -= entries_[slot].frame->size();
      const bool erased = index_->erase(entries_[slot].key);
      RW_ASSERT(erased);
      unlink(slot);
      entries_[slot] = StoreEntry{};
      RW_ASSERT(liveEntries_ > 0);
      liveEntries_ -= 1;
      evictions_ += 1;
      return true;
    }
    slot = entries_[slot].prev;
  }
  return false;
}

std::shared_ptr<const Frame> FrameStore::lookupLocked(uint64_t key, bool countMiss) {
  if (key == 0) {
    if (countMiss) {
      misses_ += 1;
    }
    return nullptr;
  }
  const uint32_t slot = index_->find(key);
  if (slot == kKeySlotNone) {
    if (countMiss) {
      misses_ += 1;
    }
    return nullptr;
  }
  RW_ASSERT(slot < maxEntries_);
  RW_ASSERT(entries_[slot].used);
  RW_ASSERT(entries_[slot].key == key);
  unlink(slot);
  linkFront(slot);
  hits_ += 1;
  return entries_[slot].frame;
}

std::shared_ptr<const Frame> FrameStore::peekLocked(uint64_t key) {
  // Counter-free lookup used to publish a racing encoder's identical frame.
  if (key == 0) {
    return nullptr;
  }
  const uint32_t slot = index_->find(key);
  if (slot == kKeySlotNone) {
    return nullptr;
  }
  RW_ASSERT(slot < maxEntries_);
  RW_ASSERT(entries_[slot].used);
  unlink(slot);
  linkFront(slot);
  return entries_[slot].frame;
}

bool FrameStore::putLocked(uint64_t key, const std::shared_ptr<const Frame>& frame) {
  if (key == 0 || frame == nullptr) {
    rejected_ += 1;
    return false;
  }
  const size_t frameBytes = frame->size();
  if (frameBytes > maxBytes_) {
    rejected_ += 1;
    return false;
  }
  const uint32_t existing = index_->find(key);
  if (existing != kKeySlotNone) {
    RW_ASSERT(entries_[existing].used);
    bytes_ -= entries_[existing].frame->size();
    entries_[existing].frame = frame;
    bytes_ += frameBytes;
    unlink(existing);
    linkFront(existing);
    return true;
  }
  while (liveEntries_ >= maxEntries_ || bytes_ + frameBytes > maxBytes_) {
    if (!evictOne(kKeySlotNone)) {
      rejected_ += 1;
      return false;
    }
  }
  const uint32_t slot = freeSlotLocked();
  if (slot == kKeySlotNone) {
    rejected_ += 1;
    return false;
  }
  entries_[slot].frame = frame;
  entries_[slot].key = key;
  entries_[slot].used = true;
  liveEntries_ += 1;
  bytes_ += frameBytes;
  linkFront(slot);
  if (!index_->insert(key, slot)) {
    // Probe budget exhausted: drop the entry instead of keeping it unindexed.
    unlink(slot);
    entries_[slot] = StoreEntry{};
    liveEntries_ -= 1;
    bytes_ -= frameBytes;
    rejected_ += 1;
    return false;
  }
  return true;
}

bool FrameStore::put(uint64_t key, std::shared_ptr<const Frame> frame) {
  ScopedLock guard(mu_);
  return putLocked(key, std::move(frame));
}

std::shared_ptr<const Frame> FrameStore::lookup(uint64_t key) {
  ScopedLock guard(mu_);
  return lookupLocked(key, true);
}

bool FrameStore::erase(uint64_t key) {
  ScopedLock guard(mu_);
  const uint32_t slot = index_->find(key);
  if (slot == kKeySlotNone) {
    return false;
  }
  RW_ASSERT(entries_[slot].used);
  bytes_ -= entries_[slot].frame->size();
  (void)index_->erase(key);
  unlink(slot);
  entries_[slot] = StoreEntry{};
  RW_ASSERT(liveEntries_ > 0);
  liveEntries_ -= 1;
  return true;
}

void FrameStore::clear() {
  ScopedLock guard(mu_);
  for (uint32_t slot = 0; slot < maxEntries_; ++slot) {
    entries_[slot] = StoreEntry{};
  }
  index_->clear();
  head_ = kKeySlotNone;
  tail_ = kKeySlotNone;
  liveEntries_ = 0;
  bytes_ = 0;
}

uint32_t FrameStore::entries() const {
  ScopedLock guard(mu_);
  return liveEntries_;
}

size_t FrameStore::bytes() const {
  ScopedLock guard(mu_);
  return bytes_;
}

uint64_t FrameStore::hits() const {
  ScopedLock guard(mu_);
  return hits_;
}

uint64_t FrameStore::misses() const {
  ScopedLock guard(mu_);
  return misses_;
}

uint64_t FrameStore::encodes() const {
  ScopedLock guard(mu_);
  return encodes_;
}

uint64_t FrameStore::evictions() const {
  ScopedLock guard(mu_);
  return evictions_;
}

uint64_t FrameStore::rejected() const {
  ScopedLock guard(mu_);
  return rejected_;
}

} // namespace reanimated_core
