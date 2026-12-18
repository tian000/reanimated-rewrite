#pragma once

// Bounded compiled-code cache for worklets, keyed by the worklet hash (P2, P4).
//
// Two things live here:
//   * immutable per-worklet metadata (hash, scope, sizes, compile kind), and
//   * the compiled bytecode payload itself, with *strong LRU pinning*.
//
// Why pinning matters (gate `desktop/code-cache-after-gc`): a compiled worklet
// that is only weakly reachable from JS is collected by the next Hermes GC, so a
// remount has to compile it again. A pinned entry is retained by native code —
// it survives GC and remounts — and is only evicted by LRU pressure when no pin
// holds it. Native bytecode is not on the JS heap, so the JS-side cost of a
// cached worklet is zero after the first compile.
//
// Locking: one leaf mutex; no JSI call may happen while it is held (P5). The
// Frame subsystem cannot edit ThreadSafety.h, so leaf locks reuse the highest
// global rank; never acquire another core lock while holding this one.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "reanimated_core/Assert.h"
#include "reanimated_core/Frame/FrameKeyIndex.h"
#include "reanimated_core/Frame/FrameLimits.h"
#include "reanimated_core/ThreadSafety.h"

namespace reanimated_core {

// How a worklet's code came to exist. Never renumber: it is reported in gates.
enum class WorkletCompileKind : uint8_t {
  Prepared = 0,      // prepareJavaScript + evaluatePreparedJavaScript (fallback)
  BundleMode = 1,    // ahead-of-time Hermes bytecode bundle
  EagerCompiled = 2, // compiled on registration, not lazily on first call
};

inline constexpr uint8_t kWorkletCompileKindCount = 3;

[[nodiscard]] const char* workletCompileKindName(WorkletCompileKind kind) noexcept;

// Immutable per-worklet metadata row.
struct WorkletMetadata {
  uint64_t workletHash{0};
  uint64_t scopeId{0};
  uint32_t sourceBytes{0};
  uint32_t bytecodeBytes{0};
  WorkletCompileKind kind{WorkletCompileKind::Prepared};
  uint16_t abiVersion{1};
  uint16_t flags{0};
};

// Immutable compiled code payload. Shared between the cache and callers, so it is
// handed out as std::shared_ptr<const CompiledCode>.
class CompiledCode {
 public:
  CompiledCode(uint64_t workletHash, WorkletCompileKind kind, std::vector<uint8_t> bytecode);
  ~CompiledCode() = default;

  CompiledCode(const CompiledCode&) = delete;
  CompiledCode& operator=(const CompiledCode&) = delete;

  [[nodiscard]] uint64_t workletHash() const noexcept { return workletHash_; }
  [[nodiscard]] WorkletCompileKind kind() const noexcept { return kind_; }
  [[nodiscard]] const uint8_t* bytecode() const noexcept { return bytecode_.data(); }
  [[nodiscard]] size_t bytecodeBytes() const noexcept { return bytecode_.size(); }

 private:
  uint64_t workletHash_{0};
  WorkletCompileKind kind_{WorkletCompileKind::Prepared};
  std::vector<uint8_t> bytecode_;
};

class WorkletRegistry {
 public:
  explicit WorkletRegistry(uint32_t maxEntries = kCodeCacheMaxEntries,
                           size_t maxBytes = kCodeCacheMaxBytes,
                           uint32_t maxPins = kCodeCacheMaxPins,
                           uint32_t maxMetadata = kCodeCacheMaxMetadata);
  ~WorkletRegistry();

  WorkletRegistry(const WorkletRegistry&) = delete;
  WorkletRegistry& operator=(const WorkletRegistry&) = delete;

  // --- metadata -------------------------------------------------------------

  // Registers (or replaces) the metadata row for meta.workletHash.
  bool registerMetadata(const WorkletMetadata& meta) RW_EXCLUDES(mu_);
  bool metadata(uint64_t workletHash, WorkletMetadata& out) const RW_EXCLUDES(mu_);
  [[nodiscard]] uint32_t metadataCount() const RW_EXCLUDES(mu_);

  // --- compiled code --------------------------------------------------------

  // Inserts or replaces the compiled code for code->workletHash(). `pin` retains
  // it strongly (survives GC); otherwise it is LRU-evictable.
  bool store(std::shared_ptr<const CompiledCode> code, bool pin) RW_EXCLUDES(mu_);

  // Cache hit (LRU bump + optional pin) or nullptr on a miss.
  std::shared_ptr<const CompiledCode> acquire(uint64_t workletHash, bool pin) RW_EXCLUDES(mu_);

  // Pin bookkeeping for an entry that is already cached.
  bool pin(uint64_t workletHash) RW_EXCLUDES(mu_);
  bool unpin(uint64_t workletHash) RW_EXCLUDES(mu_);

  bool erase(uint64_t workletHash) RW_EXCLUDES(mu_);
  void clear() RW_EXCLUDES(mu_);

  // --- stats ----------------------------------------------------------------

  [[nodiscard]] uint32_t entries() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint32_t pinnedEntries() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint32_t pins() const RW_EXCLUDES(mu_);
  [[nodiscard]] size_t bytes() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t hits() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t misses() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t stores() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t evictions() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t rejectedPinned() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t rejectedOverflow() const RW_EXCLUDES(mu_);

  [[nodiscard]] uint32_t maxEntries() const noexcept { return maxEntries_; }
  [[nodiscard]] size_t maxBytes() const noexcept { return maxBytes_; }
  [[nodiscard]] uint32_t maxPins() const noexcept { return maxPins_; }
  [[nodiscard]] uint32_t maxMetadata() const noexcept { return maxMetadata_; }

 private:
  struct CodeEntry {
    std::shared_ptr<const CompiledCode> code;
    uint64_t workletHash{0};
    uint32_t prev{kKeySlotNone};
    uint32_t next{kKeySlotNone};
    uint32_t pinCount{0};
    bool used{false};
  };

  [[nodiscard]] uint32_t findLocked(uint64_t workletHash) const RW_REQUIRES(mu_);
  [[nodiscard]] uint32_t freeSlotLocked() const RW_REQUIRES(mu_);
  void linkFront(uint32_t slot) RW_REQUIRES(mu_);
  void unlink(uint32_t slot) RW_REQUIRES(mu_);
  [[nodiscard]] bool evictOne() RW_REQUIRES(mu_);
  [[nodiscard]] bool pinEntryLocked(uint32_t slot) RW_REQUIRES(mu_);

  mutable RankedMutex mu_{LockRank::CssEngine};
  std::unique_ptr<CodeEntry[]> entries_;
  std::unique_ptr<KeySlotIndex> index_;
  std::unique_ptr<WorkletMetadata[]> metadataTable_;
  std::unique_ptr<KeySlotIndex> metadataIndex_;

  uint32_t maxEntries_{kCodeCacheMaxEntries};
  size_t maxBytes_{kCodeCacheMaxBytes};
  uint32_t maxPins_{kCodeCacheMaxPins};
  uint32_t maxMetadata_{kCodeCacheMaxMetadata};

  uint32_t liveEntries_{0};
  uint32_t liveMetadata_{0};
  uint32_t pinnedEntries_{0};
  uint32_t pins_{0};
  uint32_t head_{kKeySlotNone};
  uint32_t tail_{kKeySlotNone};
  size_t bytes_{0};

  uint64_t hits_{0};
  uint64_t misses_{0};
  uint64_t stores_{0};
  uint64_t evictions_{0};
  uint64_t rejectedPinned_{0};
  uint64_t rejectedOverflow_{0};
};

} // namespace reanimated_core
