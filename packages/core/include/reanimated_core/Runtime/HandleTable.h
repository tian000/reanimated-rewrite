#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "reanimated_core/Assert.h"
#include "reanimated_core/CoreLimits.h"
#include "reanimated_core/ThreadSafety.h"

namespace reanimated_core {

// Generation-checked cross-runtime handles belong to one ownership scope (P4).
// Scopes are closed deterministically: closing a component scope on unmount (or
// a call scope on settlement) releases every handle it owns.
enum class OwnershipScopeKind : uint8_t {
  Component,
  Call,
  Explicit,
};

enum class HandleKind : uint8_t {
  RemoteFunction,
  Worklet,
  Mapper,
  SharedValue,
  HostObject,
};

inline constexpr uint32_t kInvalidSlot = 0xFFFFFFFFu;

struct HandleId {
  uint32_t slot{kInvalidSlot};
  uint32_t generation{0};

  [[nodiscard]] bool valid() const noexcept {
    return slot != kInvalidSlot && generation != 0;
  }
  friend bool operator==(const HandleId& a, const HandleId& b) noexcept {
    return a.slot == b.slot && a.generation == b.generation;
  }
};

struct ScopeId {
  uint32_t slot{kInvalidSlot};
  uint32_t generation{0};

  [[nodiscard]] bool valid() const noexcept {
    return slot != kInvalidSlot && generation != 0;
  }
};

// A handle released from the table. `payloadId` identifies the native payload
// (remote function, mapper, host object ...) that must be torn down by the
// caller with no core lock held (P5).
struct ReleasedHandle {
  uint64_t payloadId{0};
  HandleKind kind{HandleKind::Worklet};
  OwnershipScopeKind scopeKind{OwnershipScopeKind::Call};
};

// Handle table (P4): flat slot array + free lists, guarded by a ranked mutex.
// Every mutation is a single transition under the lock; nothing calls out while
// the lock is held.
class HandleTable {
 public:
  explicit HandleTable(uint32_t maxHandles = kMaxHandles,
                       uint32_t maxScopes = kMaxOwnershipScopes);
  ~HandleTable();

  HandleTable(const HandleTable&) = delete;
  HandleTable& operator=(const HandleTable&) = delete;

  // Opens a new ownership scope. Returns an invalid ScopeId when full.
  ScopeId openScope(OwnershipScopeKind kind) RW_EXCLUDES(mu_);

  // Inserts a handle into a live scope. Returns an invalid HandleId when the
  // scope is stale or the table is full.
  HandleId insert(ScopeId scope, HandleKind kind, uint64_t payloadId) RW_EXCLUDES(mu_);

  // Looks up a live handle; rejects stale generations (counts the rejection).
  bool lookup(HandleId id, uint64_t& payloadIdOut) RW_EXCLUDES(mu_);

  // Erases one handle and hands its payload back for release outside the lock.
  bool erase(HandleId id, ReleasedHandle& released) RW_EXCLUDES(mu_);

  // Closes a scope and appends every handle it still owns to `released`, most
  // recently inserted first (LIFO is the correct teardown order). The caller
  // runs the releases after the lock is dropped.
  bool closeScope(ScopeId scope, std::vector<ReleasedHandle>& released) RW_EXCLUDES(mu_);

  [[nodiscard]] uint32_t liveHandleCount() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint32_t openScopeCount() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint32_t liveHandleCountIn(ScopeId scope) const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t releasedCount() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t rejectedStaleCount() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t rejectedOverflowCount() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint32_t maxHandles() const noexcept { return maxHandles_; }
  [[nodiscard]] uint32_t maxScopes() const noexcept { return maxScopes_; }

 private:
  struct HandleEntry {
    uint64_t payloadId{0};
    uint32_t nextInScope{kInvalidSlot};
    uint32_t prevInScope{kInvalidSlot};
    uint32_t scopeSlot{kInvalidSlot};
    uint32_t generation{0};
    HandleKind kind{HandleKind::Worklet};
    bool live{false};
  };

  struct ScopeEntry {
    uint32_t head{kInvalidSlot};
    uint32_t generation{0};
    uint32_t liveCount{0};
    OwnershipScopeKind kind{OwnershipScopeKind::Component};
    bool live{false};
  };

  [[nodiscard]] static uint32_t nextGeneration(uint32_t generation) noexcept;

  // Detaches one handle from the table and its owning scope chain in O(1).
  // Requires the lock and a live handle slot.
  void unlinkLocked(uint32_t handleSlot) RW_REQUIRES(mu_);

  mutable RankedMutex mu_{LockRank::HandleTable};
  uint32_t maxHandles_{kMaxHandles};
  uint32_t maxScopes_{kMaxOwnershipScopes};
  std::unique_ptr<HandleEntry[]> handles_;
  std::unique_ptr<ScopeEntry[]> scopes_;
  // Free-slot stacks, bounded by maxHandles_ / maxScopes_ (never grow past them).
  std::vector<uint32_t> freeHandles_;
  std::vector<uint32_t> freeScopes_;
  uint32_t liveHandles_{0};
  uint32_t openScopes_{0};
  uint64_t releasedCount_{0};
  uint64_t rejectedStaleCount_{0};
  uint64_t rejectedOverflowCount_{0};
};

} // namespace reanimated_core
