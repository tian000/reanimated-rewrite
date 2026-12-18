#pragma once

// Thin guarded interop shim for third-party native consumers (Skia, VisionCamera)
// that were written against the `0.12.1` C++ surface (P3, P4, P5).
//
// What the shim guarantees:
//   * every entry point runs through reanimated_core::GuardedRuntime, so no two
//     threads can enter one Hermes runtime concurrently and no core lock is held
//     across a JSI call (assertNoCoreLockHeldForJsi);
//   * third parties never borrow a raw jsi::Runtime&: they pass a closure and
//     only see the runtime inside the guarded callback;
//   * shareables are handed out as generation-checked handles, so a stale handle
//     from an unmounted component is rejected instead of being dereferenced;
//   * payloads cross the boundary as immutable Frames, never as live jsi::Value.
//
// This header is JSI-aware on purpose and is therefore NOT part of the
// reanimated_core static library: only JSI-capable targets (host gates, iOS,
// Android) include it.

#include <jsi/jsi.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include "reanimated_core/Assert.h"
#include "reanimated_core/Frame/Frame.h"
#include "reanimated_core/Frame/FrameLimits.h"
#include "reanimated_core/Frame/ShareableCell.h"
#include "reanimated_core/Runtime/JsiGuardedRuntime.h"
#include "reanimated_core/ThreadSafety.h"

namespace reanimated_core::stable {

// The version of the C++ interop surface this shim mirrors.
inline constexpr const char* kStableApiVersion = "0.12.1";

enum class Status : uint8_t {
  Ok = 0,
  NotReady,
  Destroyed,
  InvalidHandle,
  Exhausted,
  Rejected,
};

[[nodiscard]] inline const char* statusName(Status status) noexcept {
  switch (status) {
    case Status::Ok:
      return "Ok";
    case Status::NotReady:
      return "NotReady";
    case Status::Destroyed:
      return "Destroyed";
    case Status::InvalidHandle:
      return "InvalidHandle";
    case Status::Exhausted:
      return "Exhausted";
    case Status::Rejected:
      return "Rejected";
  }
  RW_UNREACHABLE();
}

// Generation-checked handle for a shareable owned by the core.
struct ShareableHandle {
  uint32_t slot{0xFFFFFFFFu};
  uint32_t generation{0};

  [[nodiscard]] bool valid() const noexcept {
    return slot != 0xFFFFFFFFu && generation != 0;
  }
  friend bool operator==(const ShareableHandle& a, const ShareableHandle& b) noexcept {
    return a.slot == b.slot && a.generation == b.generation;
  }
};

class StableApi {
 public:
  explicit StableApi(GuardedRuntime& runtime,
                     uint32_t maxShareables = kStableApiMaxShareables)
      : runtime_(runtime), maxShareables_(maxShareables) {
    RW_ASSERT(maxShareables_ > 0);
    slots_ = std::make_unique<Slot[]>(maxShareables_);
    freeSlots_.reserve(maxShareables_);
    for (uint32_t index = maxShareables_; index > 0; --index) {
      freeSlots_.push_back(index - 1);
    }
  }

  StableApi(const StableApi&) = delete;
  StableApi& operator=(const StableApi&) = delete;
  ~StableApi() = default;

  [[nodiscard]] bool ready() const RW_EXCLUDES(mu_) { return !runtime_.destroyed(); }
  [[nodiscard]] GuardedRuntime& runtime() noexcept { return runtime_; }

  // Runs `fn` with exclusive access to the runtime. No core lock is held while
  // `fn` runs (P5), and the guarded runtime serializes threads for us (P3).
  Status runOnUIRuntime(const std::function<void(facebook::jsi::Runtime&)>& fn) RW_EXCLUDES(mu_) {
    assertNoCoreLockHeldForJsi();
    if (runtime_.destroyed()) {
      rejects_ += 1;
      return Status::Destroyed;
    }
    runtime_.withRuntime([&fn](facebook::jsi::Runtime& runtime) { fn(runtime); });
    calls_ += 1;
    return Status::Ok;
  }

  // Registers a shareable and returns its handle; a null cell is rejected.
  ShareableHandle registerShareable(std::shared_ptr<ShareableCell> cell) RW_EXCLUDES(mu_) {
    if (cell == nullptr) {
      rejects_ += 1;
      return ShareableHandle{};
    }
    ScopedLock guard(mu_);
    if (freeSlots_.empty()) {
      rejects_ += 1;
      return ShareableHandle{};
    }
    const uint32_t slot = freeSlots_.back();
    freeSlots_.pop_back();
    RW_ASSERT(slot < maxShareables_);
    RW_ASSERT(!slots_[slot].live);
    slots_[slot].cell = std::move(cell);
    slots_[slot].generation = nextGeneration(slots_[slot].generation);
    slots_[slot].live = true;
    registers_ += 1;
    return ShareableHandle{slot, slots_[slot].generation};
  }

  bool unregisterShareable(ShareableHandle handle) RW_EXCLUDES(mu_) {
    ScopedLock guard(mu_);
    Slot* slot = resolveLocked(handle);
    if (slot == nullptr) {
      rejects_ += 1;
      return false;
    }
    slot->cell.reset();
    slot->live = false;
    slot->generation = nextGeneration(slot->generation);
    freeSlots_.push_back(handle.slot);
    return true;
  }

  std::shared_ptr<ShareableCell> resolve(ShareableHandle handle) const RW_EXCLUDES(mu_) {
    ScopedLock guard(mu_);
    const Slot* slot = resolveLocked(handle);
    if (slot == nullptr) {
      rejects_ += 1;
      return nullptr;
    }
    return slot->cell;
  }

  // Immutable payload access: third parties copy the Frame out and never hold a
  // jsi::Value across threads (P4).
  std::shared_ptr<const Frame> readFrame(ShareableHandle handle) const RW_EXCLUDES(mu_) {
    ScopedLock guard(mu_);
    const Slot* slot = resolveLocked(handle);
    if (slot == nullptr) {
      rejects_ += 1;
      return nullptr;
    }
    return slot->cell->snapshot();
  }

  Status writeFrame(ShareableHandle handle, std::shared_ptr<const Frame> frame) RW_EXCLUDES(mu_) {
    std::shared_ptr<ShareableCell> cell;
    {
      ScopedLock guard(mu_);
      const Slot* slot = resolveLocked(handle);
      if (slot == nullptr) {
        rejects_ += 1;
        return Status::InvalidHandle;
      }
      cell = slot->cell;
    }
    // Publish outside the shim lock: the cell takes its own leaf lock.
    if (!cell->publish(std::move(frame))) {
      rejects_ += 1;
      return Status::Rejected;
    }
    writes_ += 1;
    return Status::Ok;
  }

  [[nodiscard]] uint32_t liveShareables() const RW_EXCLUDES(mu_) {
    ScopedLock guard(mu_);
    return maxShareables_ - static_cast<uint32_t>(freeSlots_.size());
  }
  [[nodiscard]] uint64_t registers() const RW_EXCLUDES(mu_) {
    ScopedLock guard(mu_);
    return registers_;
  }
  [[nodiscard]] uint64_t rejects() const RW_EXCLUDES(mu_) {
    ScopedLock guard(mu_);
    return rejects_;
  }
  [[nodiscard]] uint64_t calls() const RW_EXCLUDES(mu_) {
    ScopedLock guard(mu_);
    return calls_;
  }
  [[nodiscard]] uint64_t writes() const RW_EXCLUDES(mu_) {
    ScopedLock guard(mu_);
    return writes_;
  }

 private:
  struct Slot {
    std::shared_ptr<ShareableCell> cell;
    uint32_t generation{0};
    bool live{false};
  };

  [[nodiscard]] static uint32_t nextGeneration(uint32_t generation) noexcept {
    const uint32_t next = generation + 1;
    return next == 0 ? 1 : next; // 0 is the "never valid" generation
  }

  [[nodiscard]] Slot* resolveLocked(ShareableHandle handle) RW_REQUIRES(mu_) {
    if (!handle.valid() || handle.slot >= maxShareables_) {
      return nullptr;
    }
    Slot& slot = slots_[handle.slot];
    if (!slot.live || slot.generation != handle.generation || slot.cell == nullptr) {
      return nullptr;
    }
    return &slot;
  }

  [[nodiscard]] const Slot* resolveLocked(ShareableHandle handle) const RW_REQUIRES(mu_) {
    if (!handle.valid() || handle.slot >= maxShareables_) {
      return nullptr;
    }
    const Slot& slot = slots_[handle.slot];
    if (!slot.live || slot.generation != handle.generation || slot.cell == nullptr) {
      return nullptr;
    }
    return &slot;
  }

  GuardedRuntime& runtime_;
  mutable RankedMutex mu_{LockRank::HandleTable};
  std::unique_ptr<Slot[]> slots_;
  std::vector<uint32_t> freeSlots_;
  uint32_t maxShareables_{kStableApiMaxShareables};
  mutable uint64_t registers_{0};
  mutable uint64_t rejects_{0};
  uint64_t calls_{0};
  uint64_t writes_{0};
};

} // namespace reanimated_core::stable
