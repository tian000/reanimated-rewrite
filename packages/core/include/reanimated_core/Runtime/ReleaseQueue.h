#pragma once

#include <cstdint>

#include "reanimated_core/Assert.h"
#include "reanimated_core/CoreLimits.h"
#include "reanimated_core/Runtime/BoundedQueue.h"
#include "reanimated_core/Runtime/HandleTable.h"
#include "reanimated_core/StateMachines/ReleaseQueueMachine.h"
#include "reanimated_core/ThreadSafety.h"

namespace reanimated_core {

// One cross-runtime release: the native payload `payloadId` owned by runtime
// `runtimeId` must be torn down on that runtime's owner thread.
struct ReleaseItem {
  uint64_t payloadId{0};
  uint64_t runtimeId{0};
  HandleKind kind{HandleKind::Worklet};
};

// Result of a cross-thread push (never ambiguous like a bare bool).
enum class ReleasePushResult : uint8_t {
  EnqueuedNoWake,   // queued; a wake is already in flight
  EnqueuedWake,     // queued; caller must post exactly one wake
  DroppedClosed,    // the runtime is gone: the payload dies with it
  DroppedOverflow,  // bounded queue full: dropped loudly, never unbounded
};

// Executed by the owner thread with no core lock held (P5).
class ReleaseSink {
 public:
  virtual ~ReleaseSink() = default;
  virtual void onRelease(const ReleaseItem& item) = 0;
};

// Cross-runtime release queue with wake coalescing (P1, P3):
//   push()   - any thread, short lock, returns true when a wake must be posted;
//   drain()  - owner thread: copies items out under the lock, drops the lock,
//              executes the releases, then completes the drain under the lock.
class ReleaseQueue {
 public:
  explicit ReleaseQueue(uint32_t maxItems = kMaxReleaseQueueItems);
  ~ReleaseQueue();

  ReleaseQueue(const ReleaseQueue&) = delete;
  ReleaseQueue& operator=(const ReleaseQueue&) = delete;

  // Enqueues one release. EnqueuedWake means "post exactly one wake to the
  // owner thread": the machine coalesces wakes so only one is ever in flight.
  ReleasePushResult push(const ReleaseItem& item) RW_EXCLUDES(mu_);

  // Drains up to kMaxReleaseDrainRounds batches. Returns the number of items
  // released. All sink callbacks run with the lock released.
  uint32_t drain(ReleaseSink& sink) RW_EXCLUDES(mu_);

  // Runtime death: discard everything pending and take no further pushes.
  void close() RW_EXCLUDES(mu_);

  [[nodiscard]] sm::ReleaseQueueState state() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint32_t pendingCount() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint32_t capacity() const noexcept { return items_.capacity(); }
  [[nodiscard]] uint64_t drainedCount() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t droppedCount() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t wakeCount() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t overflowCount() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t rejectedClosedCount() const RW_EXCLUDES(mu_);

  // Negative-space assertion: the machine's counters always match the storage
  // and no wake is in flight outside WakeScheduled. Requires the lock.
  void assertConsistentLocked() const RW_REQUIRES(mu_);

 private:
  // Copies the current batch out of the storage into the drainer-only batch
  // buffer. Requires the lock; the caller must then drop it before releasing.
  uint32_t beginDrainLocked() RW_REQUIRES(mu_);

  mutable RankedMutex mu_{LockRank::RuntimeLifecycle};
  sm::ReleaseQueueMachine machine_;
  FixedQueue<ReleaseItem, kMaxReleaseQueueItems> items_;
  // Drainer-only scratch buffer: only the owner thread drains, so it needs no
  // lock (and must never be touched while the lock is held by another thread).
  FixedQueue<ReleaseItem, kMaxReleaseQueueItems> batch_;
  uint64_t drainedCount_{0};
  uint64_t droppedCount_{0};
  uint64_t wakeCount_{0};
  uint64_t overflowCount_{0};
  uint64_t rejectedClosedCount_{0};
  // Drainer-only reentrancy guard: batch_ is not reentrant.
  bool draining_{false};
};

} // namespace reanimated_core
