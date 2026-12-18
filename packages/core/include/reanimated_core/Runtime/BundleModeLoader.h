#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "reanimated_core/Assert.h"
#include "reanimated_core/CoreLimits.h"
#include "reanimated_core/Runtime/BoundedQueue.h"
#include "reanimated_core/StateMachines/BundleModeMachine.h"
#include "reanimated_core/ThreadSafety.h"

namespace reanimated_core {

// A precompiled worklet bundle (Hermes bytecode) plus its source URL. The core
// never touches JSI: the bytes travel as plain memory (P7).
struct BundlePayload {
  std::vector<uint8_t> bytes;
  std::string sourceUrl;

  [[nodiscard]] bool empty() const noexcept { return bytes.empty(); }
};

// Supplies the bundle bytes. fetchBundle() runs with no core lock held.
class BundleSource {
 public:
  virtual ~BundleSource() = default;
  virtual std::shared_ptr<const BundlePayload> fetchBundle() = 0;
};

// Installs a bundle into a runtime. installBundle()/uninstallBundle() run with no
// core lock held (P5) and are expected to enter JSI through a GuardedRuntime.
class BundleEvaluator {
 public:
  virtual ~BundleEvaluator() = default;
  virtual bool installBundle(const BundlePayload& payload) = 0;
  virtual void uninstallBundle() = 0;
};

// A job queued before (or after) the bundle is Ready. run() executes with no
// core lock held.
class BundleJob {
 public:
  virtual ~BundleJob() = default;
  virtual void run() = 0;
};

enum class BundleLoadStatus : uint8_t {
  Loaded,
  Failed,
  Rejected,
};

// Bundle Mode coordinator (P1, P7): BundleModeMachine-backed load / reload /
// abort / destroy plus the queue of jobs that arrived before Ready.
class BundleModeLoader {
 public:
  explicit BundleModeLoader(uint32_t maxQueuedJobs = kMaxQueuedBundleJobs);
  ~BundleModeLoader();

  BundleModeLoader(const BundleModeLoader&) = delete;
  BundleModeLoader& operator=(const BundleModeLoader&) = delete;

  // Split load so jobs can be queued between Created -> LoadingBundle and the
  // bundle actually becoming Ready (TLA+ EnqueueJob in LoadingBundle).
  bool beginLoad() RW_EXCLUDES(mu_);
  // LoadingBundle -> Ready (or Destroyed on failure). Fetch + install run with
  // the lock released.
  BundleLoadStatus completeLoad(BundleSource& source, BundleEvaluator& evaluator)
      RW_EXCLUDES(mu_);

  // Ready -> Reloading (drops the queue: those jobs belonged to the old bundle).
  bool beginReload() RW_EXCLUDES(mu_);
  // Reloading -> LoadingBundle -> Ready/Destroyed.
  BundleLoadStatus completeReload(BundleSource& source, BundleEvaluator& evaluator)
      RW_EXCLUDES(mu_);

  // Convenience one-shot wrappers (beginLoad + completeLoad / begin + complete).
  BundleLoadStatus load(BundleSource& source, BundleEvaluator& evaluator) RW_EXCLUDES(mu_);
  BundleLoadStatus reload(BundleSource& source, BundleEvaluator& evaluator) RW_EXCLUDES(mu_);

  // Queue a job. Before Ready it waits for the bundle; after Destroy it is refused.
  bool enqueueJob(BundleJob& job) RW_EXCLUDES(mu_);

  // Runs queued jobs while Ready. Each job runs with the lock released.
  uint32_t runQueuedJobs(uint32_t maxSteps = kMaxBundleJobDrainSteps) RW_EXCLUDES(mu_);

  // Abort the runtime (runningJobs must be 0): destroys the loader state.
  bool abortAndDestroy(BundleEvaluator* evaluator) RW_EXCLUDES(mu_);

  [[nodiscard]] sm::BundleModeState state() const RW_EXCLUDES(mu_);
  [[nodiscard]] bool ready() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint32_t queuedJobs() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint32_t runningJobs() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t executedJobs() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t droppedJobs() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t loadCount() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t reloadCount() const RW_EXCLUDES(mu_);

  // Negative-space assertion: the machine's counters match the storage. Requires lock.
  void assertConsistentLocked() const RW_REQUIRES(mu_);

 private:
  // Fetches and installs the bundle with no lock held, then settles the machine.
  BundleLoadStatus installAndSettle(BundleSource& source, BundleEvaluator& evaluator)
      RW_EXCLUDES(mu_);
  bool beginJobLocked(BundleJob*& jobOut) RW_REQUIRES(mu_);
  void dropQueueLocked() RW_REQUIRES(mu_);

  mutable RankedMutex mu_{LockRank::RuntimeLifecycle};
  sm::BundleModeMachine machine_;
  FixedQueue<BundleJob*, kMaxQueuedBundleJobs> jobs_;
  uint64_t executedJobs_{0};
  uint64_t droppedJobs_{0};
  uint64_t loadCount_{0};
  uint64_t reloadCount_{0};
};

} // namespace reanimated_core
