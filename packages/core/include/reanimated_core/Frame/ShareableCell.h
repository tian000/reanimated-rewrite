#pragma once

// Cross-runtime shareable data cells (P1, P4, P5).
//
// ShareableCell mirrors specs/shareable-host/ShareableHost.tla through the
// verified sm::ShareableHostMachine and adds the immutable payload a shareable
// carries (a Frame). Ownership is one-way (P4):
//
//   JS host object  --weak-->  native ShareableCell  <--strong--  guest native ref
//
// The host JS object holds only a ShareableBrand (a std::weak_ptr), so it never
// keeps the native cell alive; guests hold a strong std::shared_ptr. Releasing
// every guest leaves no native ownership cycle behind.
//
// SynchronizableCell is the thread-safe blocking/non-blocking value cell used by
// `useSharedValue`-style state: a RankedMutex plus a condition variable, bounded
// waiters, and a bounded wait. No lock is ever held across a JSI call; callers
// copy the value out under the short lock and then touch JSI (P5).

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>

#include "reanimated_core/Assert.h"
#include "reanimated_core/Frame/Frame.h"
#include "reanimated_core/Frame/FrameLimits.h"
#include "reanimated_core/StateMachines/ShareableHostMachine.h"
#include "reanimated_core/ThreadSafety.h"

namespace reanimated_core {

class ShareableCell;

// The one-way host brand (P4): what a native HostObject keeps for its shareable.
// Expired means the native cell is gone and the brand must not be dereferenced.
class ShareableBrand {
 public:
  ShareableBrand() = default;
  explicit ShareableBrand(std::weak_ptr<ShareableCell> cell) : cell_(std::move(cell)) {}

  [[nodiscard]] bool expired() const noexcept { return cell_.expired(); }
  [[nodiscard]] std::shared_ptr<ShareableCell> lock() const noexcept { return cell_.lock(); }

 private:
  std::weak_ptr<ShareableCell> cell_;
};

class ShareableCell : public std::enable_shared_from_this<ShareableCell> {
 public:
  // A guest's strong native reference. Move-only, exactly one ReleaseGuest.
  class Guest {
   public:
    Guest() = default;
    Guest(const Guest&) = delete;
    Guest& operator=(const Guest&) = delete;
    Guest(Guest&& other) noexcept : cell_(std::move(other.cell_)) {}
    Guest& operator=(Guest&& other) noexcept;
    ~Guest();

    [[nodiscard]] bool valid() const noexcept { return cell_ != nullptr; }
    [[nodiscard]] std::shared_ptr<ShareableCell> cell() const noexcept { return cell_; }

    bool read(std::shared_ptr<const Frame>& out);
    bool write(std::shared_ptr<const Frame> frame);

   private:
    friend class ShareableCell;
    explicit Guest(std::shared_ptr<ShareableCell> cell) : cell_(std::move(cell)) {}

    std::shared_ptr<ShareableCell> cell_;
  };

  static std::shared_ptr<ShareableCell> create(std::shared_ptr<const Frame> initial = nullptr);
  ~ShareableCell();

  ShareableCell(const ShareableCell&) = delete;
  ShareableCell& operator=(const ShareableCell&) = delete;

  // Host side: materialize the host object brand (Unbound -> Hosted).
  [[nodiscard]] bool hostOnFirstUse() RW_EXCLUDES(mu_);
  [[nodiscard]] ShareableBrand brand() noexcept { return ShareableBrand(weak_from_this()); }
  bool publish(std::shared_ptr<const Frame> frame) RW_EXCLUDES(mu_);
  [[nodiscard]] std::shared_ptr<const Frame> snapshot() const RW_EXCLUDES(mu_);

  // Guest side: +1 guest reference (strong native), or an empty Guest when the
  // host is dead or the bound is reached.
  [[nodiscard]] Guest createGuest() RW_EXCLUDES(mu_);
  bool releaseGuest() RW_EXCLUDES(mu_);

  // Host runtime teardown: every later guest access is rejected cleanly, never
  // dereferencing a dead host.
  void onHostRuntimeDestroyed() RW_EXCLUDES(mu_);

  // Drops the host object and its payload when no guest remains (TLA+
  // CollectHostObject). The host calls this from the brand's finalizer.
  bool collectIfUnused() RW_EXCLUDES(mu_);

  [[nodiscard]] sm::ShareableState state() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint32_t guests() const RW_EXCLUDES(mu_);
  [[nodiscard]] bool hostAlive() const RW_EXCLUDES(mu_);
  [[nodiscard]] size_t retainedBytes() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t servedAccesses() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t rejectedAccesses() const RW_EXCLUDES(mu_);

 private:
  explicit ShareableCell(std::shared_ptr<const Frame> initial);

  bool guestAccessLocked() RW_REQUIRES(mu_);

  mutable RankedMutex mu_{LockRank::CssEngine};
  sm::ShareableHostMachine machine_;
  std::shared_ptr<const Frame> frame_;
};

// Thread-safe value cell with blocking and non-blocking reads (P1, P5).
class SynchronizableCell {
 public:
  SynchronizableCell() = default;
  explicit SynchronizableCell(double initialValue);
  ~SynchronizableCell();

  SynchronizableCell(const SynchronizableCell&) = delete;
  SynchronizableCell& operator=(const SynchronizableCell&) = delete;

  void set(double value) RW_EXCLUDES(mu_);

  // Non-blocking read of the current value.
  [[nodiscard]] bool tryGet(double& out) const RW_EXCLUDES(mu_);

  // Blocks until a value exists, bounded by timeoutMs and by kSynchronizableMaxWaiters.
  bool getBlocking(double& out, uint32_t timeoutMs = kSynchronizableDefaultTimeoutMs)
      RW_EXCLUDES(mu_);

  // Blocks until the version differs from knownVersion (a newer value arrived).
  bool getBlockingAfter(uint64_t knownVersion, double& out,
                        uint32_t timeoutMs = kSynchronizableDefaultTimeoutMs) RW_EXCLUDES(mu_);

  [[nodiscard]] bool hasValue() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t version() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint32_t waiters() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t sets() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t serves() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t timeouts() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t rejectedWaiters() const RW_EXCLUDES(mu_);

 private:
  [[nodiscard]] static uint32_t boundedTimeoutMs(uint32_t timeoutMs) noexcept;

  mutable RankedMutex mu_{LockRank::CssEngine};
  std::condition_variable_any cv_;
  double value_{0.0};
  uint64_t version_{0};
  bool hasValue_{false};
  uint32_t waiters_{0};
  uint32_t maxWaiters_{kSynchronizableMaxWaiters};
  uint64_t sets_{0};
  mutable uint64_t serves_{0};
  uint64_t timeouts_{0};
  uint64_t rejectedWaiters_{0};
};

} // namespace reanimated_core
