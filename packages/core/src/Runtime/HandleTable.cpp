#include "reanimated_core/Runtime/HandleTable.h"

#include <utility>

namespace reanimated_core {

HandleTable::HandleTable(uint32_t maxHandles, uint32_t maxScopes)
    : maxHandles_(maxHandles), maxScopes_(maxScopes) {
  RW_ASSERT(maxHandles_ > 0);
  RW_ASSERT(maxScopes_ > 0);
  RW_ASSERT(maxHandles_ <= kMaxHandles);
  RW_ASSERT(maxScopes_ <= kMaxOwnershipScopes);
  handles_ = std::make_unique<HandleEntry[]>(maxHandles_);
  scopes_ = std::make_unique<ScopeEntry[]>(maxScopes_);
  freeHandles_.reserve(maxHandles_);
  freeScopes_.reserve(maxScopes_);
  // Slots are handed out low-to-high first; the generation starts at 1 so a
  // zero generation is never a valid handle.
  for (uint32_t slot = maxHandles_; slot > 0; --slot) {
    RW_ASSERT(freeHandles_.size() < maxHandles_);
    freeHandles_.push_back(slot - 1);
  }
  for (uint32_t slot = maxScopes_; slot > 0; --slot) {
    RW_ASSERT(freeScopes_.size() < maxScopes_);
    freeScopes_.push_back(slot - 1);
  }
}

HandleTable::~HandleTable() = default;

uint32_t HandleTable::nextGeneration(uint32_t generation) noexcept {
  const uint32_t next = generation + 1;
  // Generation 0 is reserved for "invalid", so wrap past it.
  return next == 0 ? 1 : next;
}

ScopeId HandleTable::openScope(OwnershipScopeKind kind) RW_EXCLUDES(mu_) {
  ScopeId id{};
  ScopedLock guard(mu_);
  if (freeScopes_.empty()) {
    rejectedOverflowCount_ += 1;
    return id;
  }
  const uint32_t slot = freeScopes_.back();
  freeScopes_.pop_back();
  RW_ASSERT(slot < maxScopes_);
  ScopeEntry& entry = scopes_[slot];
  RW_ASSERT(!entry.live);
  entry.live = true;
  entry.kind = kind;
  entry.head = kInvalidSlot;
  entry.liveCount = 0;
  entry.generation = nextGeneration(entry.generation);
  openScopes_ += 1;
  return ScopeId{slot, entry.generation};
}

HandleId HandleTable::insert(ScopeId scope, HandleKind kind, uint64_t payloadId) RW_EXCLUDES(mu_) {
  HandleId id{};
  ScopedLock guard(mu_);
  if (!scope.valid() || scope.slot >= maxScopes_) {
    rejectedStaleCount_ += 1;
    return id;
  }
  ScopeEntry& scopeEntry = scopes_[scope.slot];
  if (!scopeEntry.live || scopeEntry.generation != scope.generation) {
    rejectedStaleCount_ += 1;
    return id;
  }
  if (freeHandles_.empty()) {
    rejectedOverflowCount_ += 1;
    return id;
  }
  const uint32_t slot = freeHandles_.back();
  freeHandles_.pop_back();
  RW_ASSERT(slot < maxHandles_);
  HandleEntry& entry = handles_[slot];
  RW_ASSERT(!entry.live);
  entry.live = true;
  entry.kind = kind;
  entry.payloadId = payloadId;
  entry.generation = nextGeneration(entry.generation);
  entry.scopeSlot = scope.slot;
  entry.prevInScope = kInvalidSlot;
  entry.nextInScope = scopeEntry.head;
  if (scopeEntry.head != kInvalidSlot) {
    RW_ASSERT(scopeEntry.head < maxHandles_);
    handles_[scopeEntry.head].prevInScope = slot;
  }
  scopeEntry.head = slot;
  scopeEntry.liveCount += 1;
  liveHandles_ += 1;
  return HandleId{slot, entry.generation};
}

bool HandleTable::lookup(HandleId id, uint64_t& payloadIdOut) RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  if (!id.valid() || id.slot >= maxHandles_) {
    rejectedStaleCount_ += 1;
    return false;
  }
  const HandleEntry& entry = handles_[id.slot];
  if (!entry.live || entry.generation != id.generation) {
    rejectedStaleCount_ += 1;
    return false;
  }
  payloadIdOut = entry.payloadId;
  return true;
}

bool HandleTable::erase(HandleId id, ReleasedHandle& released) RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  if (!id.valid() || id.slot >= maxHandles_) {
    rejectedStaleCount_ += 1;
    return false;
  }
  HandleEntry& entry = handles_[id.slot];
  if (!entry.live || entry.generation != id.generation) {
    rejectedStaleCount_ += 1;
    return false;
  }
  const uint32_t scopeSlot = entry.scopeSlot;
  RW_ASSERT(scopeSlot < maxScopes_);
  RW_ASSERT(scopes_[scopeSlot].live);
  released = ReleasedHandle{entry.payloadId, entry.kind, scopes_[scopeSlot].kind};
  unlinkLocked(id.slot);
  return true;
}

bool HandleTable::closeScope(ScopeId scope, std::vector<ReleasedHandle>& released) RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  if (!scope.valid() || scope.slot >= maxScopes_) {
    rejectedStaleCount_ += 1;
    return false;
  }
  ScopeEntry& scopeEntry = scopes_[scope.slot];
  if (!scopeEntry.live || scopeEntry.generation != scope.generation) {
    rejectedStaleCount_ += 1;
    return false;
  }
  // Walk the scope chain, collecting each payload before unlinking it.
  uint32_t walked = 0;
  while (scopeEntry.head != kInvalidSlot) {
    const uint32_t cursor = scopeEntry.head;
    RW_ASSERT(cursor < maxHandles_);
    RW_ASSERT(walked < maxHandles_);
    walked += 1;
    const HandleEntry& entry = handles_[cursor];
    released.push_back(ReleasedHandle{entry.payloadId, entry.kind, scopeEntry.kind});
    unlinkLocked(cursor);
  }
  RW_ASSERT(scopeEntry.liveCount == 0);
  RW_ASSERT(scopeEntry.head == kInvalidSlot);
  scopeEntry.live = false;
  openScopes_ -= 1;
  return true;
}

void HandleTable::unlinkLocked(uint32_t handleSlot) RW_REQUIRES(mu_) {
  RW_ASSERT(handleSlot < maxHandles_);
  HandleEntry& entry = handles_[handleSlot];
  RW_ASSERT(entry.live);
  RW_ASSERT(entry.scopeSlot < maxScopes_);
  ScopeEntry& scopeEntry = scopes_[entry.scopeSlot];
  RW_ASSERT(scopeEntry.live);
  RW_ASSERT(scopeEntry.liveCount > 0);
  // O(1) detach from the scope chain.
  if (entry.prevInScope == kInvalidSlot) {
    scopeEntry.head = entry.nextInScope;
  } else {
    RW_ASSERT(entry.prevInScope < maxHandles_);
    handles_[entry.prevInScope].nextInScope = entry.nextInScope;
  }
  if (entry.nextInScope != kInvalidSlot) {
    RW_ASSERT(entry.nextInScope < maxHandles_);
    handles_[entry.nextInScope].prevInScope = entry.prevInScope;
  }
  scopeEntry.liveCount -= 1;
  entry.live = false;
  entry.payloadId = 0;
  entry.nextInScope = kInvalidSlot;
  entry.prevInScope = kInvalidSlot;
  entry.scopeSlot = kInvalidSlot;
  RW_ASSERT(freeHandles_.size() < maxHandles_);
  freeHandles_.push_back(handleSlot);
  liveHandles_ -= 1;
  releasedCount_ += 1;
}

uint32_t HandleTable::liveHandleCount() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return liveHandles_;
}

uint32_t HandleTable::openScopeCount() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return openScopes_;
}

uint32_t HandleTable::liveHandleCountIn(ScopeId scope) const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  if (!scope.valid() || scope.slot >= maxScopes_) {
    return 0;
  }
  const ScopeEntry& entry = scopes_[scope.slot];
  if (!entry.live || entry.generation != scope.generation) {
    return 0;
  }
  return entry.liveCount;
}

uint64_t HandleTable::releasedCount() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return releasedCount_;
}

uint64_t HandleTable::rejectedStaleCount() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return rejectedStaleCount_;
}

uint64_t HandleTable::rejectedOverflowCount() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return rejectedOverflowCount_;
}

} // namespace reanimated_core
