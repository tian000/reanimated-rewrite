#include "reanimated_core/Runtime/BundleModeLoader.h"

namespace reanimated_core {

BundleModeLoader::BundleModeLoader(uint32_t maxQueuedJobs) : machine_(maxQueuedJobs) {
  RW_ASSERT(maxQueuedJobs > 0);
  RW_ASSERT(maxQueuedJobs <= kMaxQueuedBundleJobs);
}

BundleModeLoader::~BundleModeLoader() = default;

bool BundleModeLoader::beginLoad() RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  if (!machine_.apply(sm::BundleModeEvent::StartBundleLoad)) {
    assertConsistentLocked();
    return false;
  }
  loadCount_ += 1;
  assertConsistentLocked();
  return true;
}

BundleLoadStatus BundleModeLoader::completeLoad(BundleSource& source, BundleEvaluator& evaluator)
    RW_EXCLUDES(mu_) {
  return installAndSettle(source, evaluator);
}

bool BundleModeLoader::beginReload() RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  if (!machine_.apply(sm::BundleModeEvent::BeginReload)) {
    assertConsistentLocked();
    return false;
  }
  // Reloading invalidates the queue: those jobs belonged to the old bundle.
  dropQueueLocked();
  assertConsistentLocked();
  return true;
}

BundleLoadStatus BundleModeLoader::completeReload(BundleSource& source,
                                                  BundleEvaluator& evaluator)
    RW_EXCLUDES(mu_) {
  {
    ScopedLock guard(mu_);
    if (!machine_.apply(sm::BundleModeEvent::CompleteReload)) {
      assertConsistentLocked();
      return BundleLoadStatus::Rejected;
    }
    reloadCount_ += 1;
    assertConsistentLocked();
  }
  return installAndSettle(source, evaluator);
}

BundleLoadStatus BundleModeLoader::load(BundleSource& source, BundleEvaluator& evaluator)
    RW_EXCLUDES(mu_) {
  if (!beginLoad()) {
    return BundleLoadStatus::Rejected;
  }
  return completeLoad(source, evaluator);
}

BundleLoadStatus BundleModeLoader::reload(BundleSource& source, BundleEvaluator& evaluator)
    RW_EXCLUDES(mu_) {
  if (!beginReload()) {
    return BundleLoadStatus::Rejected;
  }
  return completeReload(source, evaluator);
}

BundleLoadStatus BundleModeLoader::installAndSettle(BundleSource& source,
                                                    BundleEvaluator& evaluator)
    RW_EXCLUDES(mu_) {
  {
    // Only a LoadingBundle loader may install (the owner thread drives it).
    ScopedLock guard(mu_);
    if (machine_.state() != sm::BundleModeState::LoadingBundle) {
      return BundleLoadStatus::Rejected;
    }
  }
  // Fetch + install with no lock held: both may allocate or enter JSI (P5).
  std::shared_ptr<const BundlePayload> payload;
  assertNoCoreLockHeldForJsi();
  payload = source.fetchBundle();
  bool installed = false;
  if (payload != nullptr && !payload->empty() && payload->bytes.size() <= kMaxBundleBytes) {
    installed = evaluator.installBundle(*payload);
  }
  assertNoCoreLockHeldForJsi();

  ScopedLock guard(mu_);
  RW_ASSERT(machine_.state() == sm::BundleModeState::LoadingBundle);
  if (!installed) {
    // Bundle load failure is terminal for this loader (TLA+ BundleLoadFail):
    // queued jobs can never run, so they are dropped, not stranded.
    dropQueueLocked();
    RW_ASSERT(machine_.apply(sm::BundleModeEvent::BundleLoadFail));
    assertConsistentLocked();
    return BundleLoadStatus::Failed;
  }
  RW_ASSERT(machine_.apply(sm::BundleModeEvent::BundleLoadSucceed));
  assertConsistentLocked();
  return BundleLoadStatus::Loaded;
}

bool BundleModeLoader::enqueueJob(BundleJob& job) RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  if (jobs_.full()) {
    droppedJobs_ += 1;
    assertConsistentLocked();
    return false;
  }
  if (!machine_.apply(sm::BundleModeEvent::EnqueueJob)) {
    droppedJobs_ += 1;
    assertConsistentLocked();
    return false;
  }
  RW_ASSERT(jobs_.push(&job));
  assertConsistentLocked();
  return true;
}

bool BundleModeLoader::beginJobLocked(BundleJob*& jobOut) RW_REQUIRES(mu_) {
  if (!machine_.apply(sm::BundleModeEvent::BeginJob)) {
    return false;
  }
  jobOut = nullptr;
  RW_ASSERT(jobs_.pop(jobOut));
  RW_ASSERT(jobOut != nullptr);
  return true;
}

uint32_t BundleModeLoader::runQueuedJobs(uint32_t maxSteps) RW_EXCLUDES(mu_) {
  uint32_t executed = 0;
  for (uint32_t step = 0; step < maxSteps; ++step) {
    BundleJob* job = nullptr;
    {
      ScopedLock guard(mu_);
      if (!beginJobLocked(job)) {
        assertConsistentLocked();
        return executed;
      }
      assertConsistentLocked();
    }
    // No core lock is held: the job may enter JSI through a GuardedRuntime.
    assertNoCoreLockHeldForJsi();
    job->run();
    assertNoCoreLockHeldForJsi();
    {
      ScopedLock guard(mu_);
      executedJobs_ += 1;
      RW_ASSERT(machine_.apply(sm::BundleModeEvent::FinishJob));
      assertConsistentLocked();
    }
    executed += 1;
  }
  return executed;
}

bool BundleModeLoader::abortAndDestroy(BundleEvaluator* evaluator) RW_EXCLUDES(mu_) {
  {
    ScopedLock guard(mu_);
    if (machine_.state() == sm::BundleModeState::Destroyed) {
      return false;
    }
    if (!machine_.apply(sm::BundleModeEvent::Destroy)) {
      // A job is still in flight; teardown must be retried once it finishes.
      assertConsistentLocked();
      return false;
    }
    // Destroy clears the machine's queue counter; drop the storage to match.
    dropQueueLocked();
    assertConsistentLocked();
  }
  if (evaluator != nullptr) {
    // Tear down the runtime-side bundle with no core lock held.
    assertNoCoreLockHeldForJsi();
    evaluator->uninstallBundle();
    assertNoCoreLockHeldForJsi();
  }
  return true;
}

sm::BundleModeState BundleModeLoader::state() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return machine_.state();
}

bool BundleModeLoader::ready() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return machine_.state() == sm::BundleModeState::Ready;
}

uint32_t BundleModeLoader::queuedJobs() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return machine_.queuedJobs();
}

uint32_t BundleModeLoader::runningJobs() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return machine_.runningJobs();
}

uint64_t BundleModeLoader::executedJobs() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return executedJobs_;
}

uint64_t BundleModeLoader::droppedJobs() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return droppedJobs_;
}

uint64_t BundleModeLoader::loadCount() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return loadCount_;
}

uint64_t BundleModeLoader::reloadCount() const RW_EXCLUDES(mu_) {
  ScopedLock guard(mu_);
  return reloadCount_;
}

void BundleModeLoader::dropQueueLocked() RW_REQUIRES(mu_) {
  while (!jobs_.empty()) {
    BundleJob* job = nullptr;
    RW_ASSERT(jobs_.pop(job));
    droppedJobs_ += 1;
  }
}

void BundleModeLoader::assertConsistentLocked() const RW_REQUIRES(mu_) {
  RW_ASSERT(machine_.queuedJobs() == jobs_.size());
  RW_ASSERT(machine_.runningJobs() <= 1);
  if (machine_.state() == sm::BundleModeState::Destroyed) {
    RW_ASSERT(jobs_.empty());
    RW_ASSERT(machine_.queuedJobs() == 0);
    RW_ASSERT(machine_.runningJobs() == 0);
  }
}

} // namespace reanimated_core
