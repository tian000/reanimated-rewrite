#include "reanimated_core/Frame/WorkletRegistry.h"

#include <utility>

namespace reanimated_core {

const char* workletCompileKindName(WorkletCompileKind kind) noexcept {
  switch (kind) {
    case WorkletCompileKind::Prepared:
      return "Prepared";
    case WorkletCompileKind::BundleMode:
      return "BundleMode";
    case WorkletCompileKind::EagerCompiled:
      return "EagerCompiled";
  }
  RW_UNREACHABLE();
}

CompiledCode::CompiledCode(uint64_t workletHash, WorkletCompileKind kind,
                           std::vector<uint8_t> bytecode)
    : workletHash_(workletHash), kind_(kind), bytecode_(std::move(bytecode)) {
  RW_ASSERT(workletHash_ != 0);
  RW_ASSERT(bytecode_.size() <= kCodeCacheMaxCodeBytes);
}

WorkletRegistry::WorkletRegistry(uint32_t maxEntries, size_t maxBytes, uint32_t maxPins,
                                 uint32_t maxMetadata)
    : maxEntries_(maxEntries),
      maxBytes_(maxBytes),
      maxPins_(maxPins),
      maxMetadata_(maxMetadata) {
  RW_ASSERT(maxEntries_ > 0);
  RW_ASSERT(maxBytes_ > 0);
  RW_ASSERT(maxPins_ > 0);
  RW_ASSERT(maxMetadata_ > 0);
  RW_ASSERT(maxEntries_ <= kKeyIndexMaxCapacity);
  RW_ASSERT(maxMetadata_ <= kKeyIndexMaxCapacity);
  entries_ = std::make_unique<CodeEntry[]>(maxEntries_);
  index_ = std::make_unique<KeySlotIndex>(maxEntries_);
  metadataTable_ = std::make_unique<WorkletMetadata[]>(maxMetadata_);
  metadataIndex_ = std::make_unique<KeySlotIndex>(maxMetadata_);
}

WorkletRegistry::~WorkletRegistry() = default;

void WorkletRegistry::linkFront(uint32_t slot) {
  CodeEntry& entry = entries_[slot];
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

void WorkletRegistry::unlink(uint32_t slot) {
  CodeEntry& entry = entries_[slot];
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

uint32_t WorkletRegistry::findLocked(uint64_t workletHash) const {
  const uint32_t slot = index_->find(workletHash);
  if (slot == kKeySlotNone) {
    return kKeySlotNone;
  }
  RW_ASSERT(slot < maxEntries_);
  RW_ASSERT(entries_[slot].used);
  RW_ASSERT(entries_[slot].workletHash == workletHash);
  return slot;
}

uint32_t WorkletRegistry::freeSlotLocked() const {
  for (uint32_t slot = 0; slot < maxEntries_; ++slot) {
    if (!entries_[slot].used) {
      return slot;
    }
  }
  return kKeySlotNone;
}

bool WorkletRegistry::evictOne() {
  // Walk from the LRU tail towards the head, skipping pinned entries: a pinned
  // entry is retained strongly no matter how cold it is.
  uint32_t slot = tail_;
  while (slot != kKeySlotNone) {
    if (entries_[slot].pinCount == 0) {
      RW_ASSERT(entries_[slot].code != nullptr);
      bytes_ -= entries_[slot].code->bytecodeBytes();
      const bool erased = index_->erase(entries_[slot].workletHash);
      RW_ASSERT(erased);
      unlink(slot);
      entries_[slot] = CodeEntry{};
      RW_ASSERT(liveEntries_ > 0);
      liveEntries_ -= 1;
      evictions_ += 1;
      return true;
    }
    slot = entries_[slot].prev;
  }
  rejectedPinned_ += 1;
  return false;
}

bool WorkletRegistry::pinEntryLocked(uint32_t slot) {
  CodeEntry& entry = entries_[slot];
  if (entry.pinCount != 0) {
    return true;
  }
  if (pins_ >= maxPins_ || pinnedEntries_ >= maxPins_) {
    rejectedPinned_ += 1;
    return false;
  }
  entry.pinCount += 1;
  pins_ += 1;
  pinnedEntries_ += 1;
  return true;
}

bool WorkletRegistry::registerMetadata(const WorkletMetadata& meta) {
  if (meta.workletHash == 0) {
    rejectedOverflow_ += 1;
    return false;
  }
  ScopedLock guard(mu_);
  const uint32_t existing = metadataIndex_->find(meta.workletHash);
  if (existing != kKeySlotNone) {
    metadataTable_[existing] = meta;
    return true;
  }
  if (liveMetadata_ >= maxMetadata_) {
    rejectedOverflow_ += 1;
    return false;
  }
  uint32_t slot = kKeySlotNone;
  for (uint32_t candidate = 0; candidate < maxMetadata_; ++candidate) {
    if (metadataTable_[candidate].workletHash == 0) {
      slot = candidate;
      break;
    }
  }
  if (slot == kKeySlotNone) {
    rejectedOverflow_ += 1;
    return false;
  }
  metadataTable_[slot] = meta;
  if (!metadataIndex_->insert(meta.workletHash, slot)) {
    metadataTable_[slot] = WorkletMetadata{};
    rejectedOverflow_ += 1;
    return false;
  }
  liveMetadata_ += 1;
  return true;
}

bool WorkletRegistry::metadata(uint64_t workletHash, WorkletMetadata& out) const {
  ScopedLock guard(mu_);
  const uint32_t slot = metadataIndex_->find(workletHash);
  if (slot == kKeySlotNone) {
    return false;
  }
  out = metadataTable_[slot];
  return true;
}

uint32_t WorkletRegistry::metadataCount() const {
  ScopedLock guard(mu_);
  return liveMetadata_;
}

bool WorkletRegistry::store(std::shared_ptr<const CompiledCode> code, bool pin) {
  if (code == nullptr || code->workletHash() == 0) {
    rejectedOverflow_ += 1;
    return false;
  }
  if (code->bytecodeBytes() > maxBytes_) {
    rejectedOverflow_ += 1;
    return false;
  }
  ScopedLock guard(mu_);
  const uint64_t workletHash = code->workletHash();
  const size_t codeBytes = code->bytecodeBytes();
  const uint32_t existing = findLocked(workletHash);
  if (existing != kKeySlotNone) {
    CodeEntry& entry = entries_[existing];
    bytes_ -= entry.code->bytecodeBytes();
    entry.code = std::move(code);
    bytes_ += codeBytes;
    if (pin) {
      (void)pinEntryLocked(existing);
    }
    unlink(existing);
    linkFront(existing);
    stores_ += 1;
    return true;
  }

  if (codeBytes > maxBytes_) {
    rejectedOverflow_ += 1;
    return false;
  }
  while (liveEntries_ >= maxEntries_ || bytes_ + codeBytes > maxBytes_) {
    if (!evictOne()) {
      return false;
    }
  }
  const uint32_t slot = freeSlotLocked();
  if (slot == kKeySlotNone) {
    rejectedOverflow_ += 1;
    return false;
  }
  CodeEntry& entry = entries_[slot];
  entry.code = std::move(code);
  entry.workletHash = workletHash;
  entry.used = true;
  entry.pinCount = 0;
  liveEntries_ += 1;
  bytes_ += codeBytes;
  linkFront(slot);
  if (!index_->insert(workletHash, slot)) {
    unlink(slot);
    bytes_ -= codeBytes;
    entries_[slot] = CodeEntry{};
    liveEntries_ -= 1;
    rejectedOverflow_ += 1;
    return false;
  }
  stores_ += 1;
  if (pin) {
    (void)pinEntryLocked(slot);
  }
  return true;
}

std::shared_ptr<const CompiledCode> WorkletRegistry::acquire(uint64_t workletHash, bool pinEntry) {
  ScopedLock guard(mu_);
  if (workletHash == 0) {
    misses_ += 1;
    return nullptr;
  }
  const uint32_t slot = findLocked(workletHash);
  if (slot == kKeySlotNone) {
    misses_ += 1;
    return nullptr;
  }
  CodeEntry& entry = entries_[slot];
  hits_ += 1;
  unlink(slot);
  linkFront(slot);
  if (pinEntry) {
    (void)pinEntryLocked(slot);
  }
  return entry.code;
}

bool WorkletRegistry::pin(uint64_t workletHash) {
  ScopedLock guard(mu_);
  const uint32_t slot = findLocked(workletHash);
  if (slot == kKeySlotNone) {
    misses_ += 1;
    return false;
  }
  return pinEntryLocked(slot);
}

bool WorkletRegistry::unpin(uint64_t workletHash) {
  ScopedLock guard(mu_);
  const uint32_t slot = findLocked(workletHash);
  if (slot == kKeySlotNone) {
    return false;
  }
  CodeEntry& entry = entries_[slot];
  if (entry.pinCount == 0) {
    return true;
  }
  entry.pinCount -= 1;
  RW_ASSERT(pins_ > 0);
  pins_ -= 1;
  if (entry.pinCount == 0) {
    RW_ASSERT(pinnedEntries_ > 0);
    pinnedEntries_ -= 1;
  }
  return true;
}

bool WorkletRegistry::erase(uint64_t workletHash) {
  ScopedLock guard(mu_);
  const uint32_t slot = findLocked(workletHash);
  if (slot == kKeySlotNone) {
    return false;
  }
  CodeEntry& entry = entries_[slot];
  bytes_ -= entry.code->bytecodeBytes();
  pins_ -= entry.pinCount;
  if (entry.pinCount != 0) {
    RW_ASSERT(pinnedEntries_ > 0);
    pinnedEntries_ -= 1;
  }
  (void)index_->erase(workletHash);
  unlink(slot);
  entries_[slot] = CodeEntry{};
  RW_ASSERT(liveEntries_ > 0);
  liveEntries_ -= 1;
  return true;
}

void WorkletRegistry::clear() {
  ScopedLock guard(mu_);
  for (uint32_t slot = 0; slot < maxEntries_; ++slot) {
    entries_[slot] = CodeEntry{};
  }
  for (uint32_t slot = 0; slot < maxMetadata_; ++slot) {
    metadataTable_[slot] = WorkletMetadata{};
  }
  index_->clear();
  metadataIndex_->clear();
  head_ = kKeySlotNone;
  tail_ = kKeySlotNone;
  liveEntries_ = 0;
  liveMetadata_ = 0;
  pinnedEntries_ = 0;
  pins_ = 0;
  bytes_ = 0;
}

uint32_t WorkletRegistry::entries() const {
  ScopedLock guard(mu_);
  return liveEntries_;
}

uint32_t WorkletRegistry::pinnedEntries() const {
  ScopedLock guard(mu_);
  return pinnedEntries_;
}

uint32_t WorkletRegistry::pins() const {
  ScopedLock guard(mu_);
  return pins_;
}

size_t WorkletRegistry::bytes() const {
  ScopedLock guard(mu_);
  return bytes_;
}

uint64_t WorkletRegistry::hits() const {
  ScopedLock guard(mu_);
  return hits_;
}

uint64_t WorkletRegistry::misses() const {
  ScopedLock guard(mu_);
  return misses_;
}

uint64_t WorkletRegistry::stores() const {
  ScopedLock guard(mu_);
  return stores_;
}

uint64_t WorkletRegistry::evictions() const {
  ScopedLock guard(mu_);
  return evictions_;
}

uint64_t WorkletRegistry::rejectedPinned() const {
  ScopedLock guard(mu_);
  return rejectedPinned_;
}

uint64_t WorkletRegistry::rejectedOverflow() const {
  ScopedLock guard(mu_);
  return rejectedOverflow_;
}

} // namespace reanimated_core
