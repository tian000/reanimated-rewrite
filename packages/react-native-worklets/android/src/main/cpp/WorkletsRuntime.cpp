#include "WorkletsRuntime.h"

#include <android/choreographer.h>
#include <hermes/hermes.h>

#include <memory>
#include <utility>

namespace rnw {

namespace {

namespace jsi = facebook::jsi;

// Reports a failure that happened inside user code. A worklet that throws must
// never take the runtime's scheduler down with it (P6: contained failures).
void reportTaskFailure(const char* where, const char* message) {
  android::logError("%s: %s", where, message);
}

// Every queued task runs here, so the containment policy lives in one place.
void runContained(const char* where, const std::function<void(jsi::Runtime&)>& fn,
                  jsi::Runtime& runtime) {
  try {
    fn(runtime);
  } catch (const jsi::JSError& error) {
    reportTaskFailure(where, error.getMessage().c_str());
  } catch (const std::exception& error) {
    reportTaskFailure(where, error.what());
  }
}

}  // namespace

// --- SyncWaiter -------------------------------------------------------------

void SyncWaiter::complete(SyncOutcome outcome) {
  {
    std::lock_guard<std::mutex> guard(mu_);
    outcome_ = std::move(outcome);
    done_ = true;
  }
  cv_.notify_all();
}

bool SyncWaiter::wait(uint32_t timeoutMs) {
  std::unique_lock<std::mutex> lock(mu_);
  return cv_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this]() { return done_; });
}

SyncOutcome SyncWaiter::outcome() const {
  std::lock_guard<std::mutex> guard(mu_);
  return outcome_;
}

// --- BlockingJobQueue -------------------------------------------------------

BlockingJobQueue::BlockingJobQueue(uint32_t bound) : bound_(bound) {
  RW_ASSERT(bound_ > 0);
  RW_ASSERT(bound_ <= kMaxWorkerQueueJobs);
}

bool BlockingJobQueue::push(Job job) {
  RW_ASSERT(job != nullptr);
  {
    std::lock_guard<std::mutex> guard(mu_);
    if (halted_ || jobs_.size() >= bound_) {
      return false;
    }
    jobs_.push_back(std::move(job));
  }
  cv_.notify_one();
  return true;
}

bool BlockingJobQueue::pop(Job& jobOut, uint32_t timeoutMs) {
  std::unique_lock<std::mutex> lock(mu_);
  const bool available = cv_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this]() {
    return halted_ || !jobs_.empty();
  });
  if (!available || halted_) {
    return false;
  }
  jobOut = std::move(jobs_.front());
  jobs_.pop_front();
  return true;
}

void BlockingJobQueue::halt() {
  {
    std::lock_guard<std::mutex> guard(mu_);
    halted_ = true;
    jobs_.clear();
  }
  cv_.notify_all();
}

bool BlockingJobQueue::halted() const {
  std::lock_guard<std::mutex> guard(mu_);
  return halted_;
}

uint32_t BlockingJobQueue::size() const {
  std::lock_guard<std::mutex> guard(mu_);
  return static_cast<uint32_t>(jobs_.size());
}

// --- UiRuntimeHost ----------------------------------------------------------

void UiRuntimeHost::Task::run() {
  // Exactly one owner: the core run loop only keeps a raw pointer, so the task
  // deletes itself once it ran, even when the body throws.
  std::unique_ptr<Task> self(this);
  jsi::Runtime* runtime = host_.activeRuntime();
  if (runtime == nullptr) {
    return;
  }
  runContained("ui-task", fn_, *runtime);
}

UiRuntimeHost::UiRuntimeHost() = default;

UiRuntimeHost::~UiRuntimeHost() = default;

bool UiRuntimeHost::onMainThread() const noexcept {
  return std::this_thread::get_id() == mainThreadId_;
}

bool UiRuntimeHost::start(std::function<void(jsi::Runtime&)> onReady) {
  if (running_.load(std::memory_order_acquire)) {
    return true;
  }
  mainThreadId_ = std::this_thread::get_id();
  // The Choreographer instance belongs to the calling thread's Looper; on a
  // thread without one it is null and frames fall back to a Looper wake.
  choreographer_ = static_cast<void*>(AChoreographer_getInstance());

  auto config = ::hermes::vm::RuntimeConfig::Builder()
                    .withCompilationMode(::hermes::vm::ForceEagerCompilation)
                    .withMicrotaskQueue(true)
                    .build();
  runtime_ = facebook::hermes::makeHermesRuntime(config);
  if (runtime_ == nullptr) {
    android::logError("makeHermesRuntime returned null for the UI runtime");
    return false;
  }
  guarded_ = std::make_unique<reanimated_core::GuardedRuntime>(
      *runtime_, reanimated_core::sm::RuntimeKind::UI);
  {
    // One exclusive entry to install the UI globals and the module proxy; the
    // runtime is not published as "running" before that work is done.
    reanimated_core::GuardedRuntime::Access access = guarded_->acquire();
    jsi::Runtime& runtime = access.runtime();
    context_.runtimeId = kUiRuntimeId;
    context_.kind = reanimated_core::sm::RuntimeKind::UI;
    context_.runtime = &runtime;
    activeRuntime_ = &runtime;
    onReady(runtime);
    activeRuntime_ = nullptr;
  }
  runLoop_.bindFrameRequester(this);
  running_.store(true, std::memory_order_release);
  android::logInfo("UI runtime started (runtime id %u)", context_.runtimeId);
  return true;
}

void UiRuntimeHost::stop() {
  if (!running_.exchange(false, std::memory_order_acq_rel)) {
    return;
  }
  (void)runLoop_.halt();
  if (guarded_ != nullptr && runtime_ != nullptr) {
    reanimated_core::GuardedRuntime::Access access = guarded_->acquire();
    // P4: every per-runtime cache is dropped while the runtime is still alive.
    context_.reset();
    (void)access;
  }
  guarded_.reset();
  runtime_.reset();
  choreographer_ = nullptr;
  activeRuntime_ = nullptr;
  android::logInfo("UI runtime stopped");
}

void UiRuntimeHost::requestPlatformFrame() {
  // Called with no core lock held (P5).
  reanimated_core::assertNoCoreLockHeldForJsi();
  if (!armChoreographerFrame()) {
    wakeMainLooper();
  }
}

bool UiRuntimeHost::armChoreographerFrame() {
  if (choreographer_ == nullptr) {
    return false;
  }
  if (!onMainThread()) {
    // AChoreographer_postFrameCallback must run on a Looper thread; waking the
    // main Looper re-arms from there.
    return false;
  }
  if (frameArmed_.exchange(true, std::memory_order_acq_rel)) {
    return true;
  }
  AChoreographer_postFrameCallback(static_cast<AChoreographer*>(choreographer_),
                                  &UiRuntimeHost::choreographerCallback, this);
  return true;
}

void UiRuntimeHost::choreographerCallback(long frameTimeNanos, void* data) {
  (void)frameTimeNanos;
  auto* host = static_cast<UiRuntimeHost*>(data);
  if (host == nullptr) {
    return;
  }
  host->frameArmed_.store(false, std::memory_order_release);
  host->drain(true);
}

void UiRuntimeHost::wakeMainLooper() {
  if (!android::JavaBridge::shared().postToMainQueue(0)) {
    android::logWarn("could not post a main-queue wake; UI work may be late");
  }
}

bool UiRuntimeHost::enqueueTask(std::function<void(jsi::Runtime&)> fn, TaskSlot slot) {
  if (!running_.load(std::memory_order_acquire)) {
    return false;
  }
  auto* task = new Task(*this, std::move(fn));
  bool accepted = false;
  switch (slot) {
    case TaskSlot::Job:
      accepted = runLoop_.scheduleJob(*task);
      break;
    case TaskSlot::Microtask:
      accepted = runLoop_.queueMicrotask(*task);
      break;
    case TaskSlot::Frame:
      accepted = runLoop_.requestAnimationFrame(*task);
      break;
    case TaskSlot::FrameFinalizer:
      accepted = runLoop_.requestAnimationFrameFinalizer(*task);
      break;
  }
  if (!accepted) {
    delete task;
    android::logWarn("UI run loop refused a task (overflow or halted)");
    return false;
  }
  return true;
}

bool UiRuntimeHost::postJob(std::function<void(jsi::Runtime&)> job) {
  if (!enqueueTask(std::move(job), TaskSlot::Job)) {
    return false;
  }
  wakeMainLooper();
  return true;
}

bool UiRuntimeHost::postMicrotask(std::function<void(jsi::Runtime&)> job) {
  return enqueueTask(std::move(job), TaskSlot::Microtask);
}

bool UiRuntimeHost::postFrame(std::function<void(jsi::Runtime&)> callback) {
  if (!enqueueTask(std::move(callback), TaskSlot::Frame)) {
    return false;
  }
  if (!armChoreographerFrame()) {
    wakeMainLooper();
  }
  return true;
}

bool UiRuntimeHost::postFrameFinalizer(std::function<void(jsi::Runtime&)> callback) {
  if (!enqueueTask(std::move(callback), TaskSlot::FrameFinalizer)) {
    return false;
  }
  if (!armChoreographerFrame()) {
    wakeMainLooper();
  }
  return true;
}

void UiRuntimeHost::setPaused(bool paused) {
  const bool wasPaused = paused_.exchange(paused, std::memory_order_acq_rel);
  if (wasPaused && !paused && running_.load(std::memory_order_acquire)) {
    if (runLoop_.queuedFrameCallbacks() > 0 || runLoop_.queuedFrameFinalizers() > 0) {
      if (!armChoreographerFrame()) {
        wakeMainLooper();
      }
    } else {
      wakeMainLooper();
    }
  }
}

void UiRuntimeHost::drain(bool frameDue) {
  if (!running_.load(std::memory_order_acquire) || guarded_ == nullptr) {
    return;
  }
  const bool paused = paused_.load(std::memory_order_acquire);
  reanimated_core::GuardedRuntime::Access access = guarded_->acquire();
  jsi::Runtime& runtime = access.runtime();
  activeRuntime_ = &runtime;
  if (frameDue && !paused) {
    context_.rootTaskId.fetch_add(1, std::memory_order_acq_rel);
    const double frameTs = android::nowMs();
    context_.frameTimestampMs.store(frameTs, std::memory_order_release);
    runtime.global().setProperty(runtime, "__frameTimestamp", jsi::Value(frameTs));
    (void)runLoop_.runFrame();
    (void)runtime.drainMicrotasks();
    runtime.global().setProperty(runtime, "__frameTimestamp", jsi::Value::undefined());
    context_.frameTimestampMs.store(0.0, std::memory_order_release);
    executedJobs_.fetch_add(1, std::memory_order_acq_rel);
    if (runLoop_.queuedFrameCallbacks() > 0 || runLoop_.queuedFrameFinalizers() > 0) {
      if (!armChoreographerFrame()) {
        wakeMainLooper();
      }
    }
  }
  uint32_t steps = 0;
  while (steps < kMaxDrainSteps) {
    context_.rootTaskId.fetch_add(1, std::memory_order_acq_rel);
    if (!runLoop_.runOneJob()) {
      break;
    }
    (void)runtime.drainMicrotasks();
    steps += 1;
    executedJobs_.fetch_add(1, std::memory_order_acq_rel);
  }
  if (steps == 0 && runLoop_.queuedJobs() > 0) {
    android::logWarn("UiRuntimeHost::drain: queuedJobs=%u but runOneJob returned false (paused=%d)",
                     runLoop_.queuedJobs(), paused ? 1 : 0);
  }
  if (steps >= kMaxDrainSteps) {
    // The bounded drain ran out: re-post so the remaining jobs are not stranded.
    wakeMainLooper();
  }
  if (!paused && runLoop_.frameRequested() && !armChoreographerFrame()) {
    wakeMainLooper();
  }
  activeRuntime_ = nullptr;
}

void UiRuntimeHost::withGuardedRuntime(void (*fn)(jsi::Runtime&, void*), void* ctx) {
  if (fn == nullptr || !running_.load(std::memory_order_acquire) || guarded_ == nullptr) {
    return;
  }
  reanimated_core::GuardedRuntime::Access access = guarded_->acquire();
  fn(access.runtime(), ctx);
}

SyncOutcome UiRuntimeHost::runSync(SyncBody body) {
  SyncOutcome outcome;
  if (!running_.load(std::memory_order_acquire) || guarded_ == nullptr) {
    outcome.error = "the UI runtime is not running";
    return outcome;
  }
  try {
    // Acquire exclusive ownership of the UI Hermes runtime on the calling thread
    // (TLA+ OwnershipMachine), so `runOnUISync` runs on the caller's thread with
    // zero Looper hop latency and full deadlock detection.
    reanimated_core::GuardedRuntime::Access access = guarded_->acquire();
    jsi::Runtime& runtime = access.runtime();
    body(runtime, outcome);
    executedJobs_.fetch_add(1, std::memory_order_acq_rel);
  } catch (const jsi::JSError& error) {
    outcome = SyncOutcome();
    outcome.ok = false;
    outcome.error = error.getMessage();
  } catch (const std::exception& error) {
    outcome = SyncOutcome();
    outcome.ok = false;
    outcome.error = error.what();
  }
  return outcome;
}

// --- WorkerRuntimeHost ------------------------------------------------------

WorkerRuntimeHost::WorkerRuntimeHost(uint32_t runtimeId,
                                     std::string name,
                                     bool enableEventLoop,
                                     bool abortable,
                                     bool enableNetworking)
    : runtimeId_(runtimeId),
      name_(std::move(name)),
      enableEventLoop_(enableEventLoop),
      enableNetworking_(enableNetworking),
      abortable_(abortable) {
  RW_ASSERT(runtimeId_ >= kFirstWorkerRuntimeId);
  context_.runtimeId = runtimeId_;
  context_.kind = reanimated_core::sm::RuntimeKind::Worker;
}

WorkerRuntimeHost::~WorkerRuntimeHost() {
  if (thread_.joinable()) {
    abortRequested_.store(true, std::memory_order_release);
    queue_.halt();
    if (std::this_thread::get_id() == thread_.get_id()) {
      thread_.detach();
    } else {
      thread_.join();
    }
    alive_.store(false, std::memory_order_release);
  }
}

void WorkerRuntimeHost::threadMain(std::shared_ptr<SyncWaiter> ready,
                                   std::function<void(jsi::Runtime&)> onReady) {
  auto config = ::hermes::vm::RuntimeConfig::Builder()
                    .withCompilationMode(::hermes::vm::ForceEagerCompilation)
                    .withMicrotaskQueue(enableEventLoop_)
                    .build();
  runtime_ = facebook::hermes::makeHermesRuntime(config);
  if (runtime_ == nullptr) {
    SyncOutcome failure;
    failure.error = "makeHermesRuntime returned null";
    ready->complete(std::move(failure));
    return;
  }
  guarded_ = std::make_unique<reanimated_core::GuardedRuntime>(
      *runtime_, reanimated_core::sm::RuntimeKind::Worker);
  SyncOutcome readyOutcome;
  readyOutcome.ok = true;
  {
    reanimated_core::GuardedRuntime::Access access = guarded_->acquire();
    jsi::Runtime& runtime = access.runtime();
    context_.runtime = &runtime;
    try {
      onReady(runtime);
    } catch (const jsi::JSError& err) {
      readyOutcome.ok = false;
      readyOutcome.error = err.getMessage();
    } catch (const std::exception& err) {
      readyOutcome.ok = false;
      readyOutcome.error = err.what();
    }
  }
  ready->complete(readyOutcome);
  if (!readyOutcome.ok) {
    alive_.store(false, std::memory_order_release);
    queue_.halt();
    if (guarded_ != nullptr && runtime_ != nullptr) {
      reanimated_core::GuardedRuntime::Access access = guarded_->acquire();
      context_.reset();
      (void)access;
      guarded_->markDestroyed();
    }
    guarded_.reset();
    runtime_.reset();
    return;
  }
  workerThreadId_ = std::this_thread::get_id();
  alive_.store(true, std::memory_order_release);

  while (!abortRequested_.load(std::memory_order_acquire)) {
    BlockingJobQueue::Job job;
    if (!queue_.pop(job, kSyncWaitTimeoutMs)) {
      continue;
    }
    if (abortRequested_.load(std::memory_order_acquire)) {
      break;
    }
    try {
      reanimated_core::GuardedRuntime::Access access = guarded_->acquire();
      jsi::Runtime& runtime = access.runtime();
      context_.rootTaskId.fetch_add(1, std::memory_order_acq_rel);
      job(runtime);
      (void)runtime.drainMicrotasks();
      executedJobs_.fetch_add(1, std::memory_order_acq_rel);
    } catch (const jsi::JSError& error) {
      reportTaskFailure("worker-task", error.getMessage().c_str());
    } catch (const std::exception& error) {
      reportTaskFailure("worker-task", error.what());
    }
  }
  alive_.store(false, std::memory_order_release);
  queue_.halt();
  if (guarded_ != nullptr && runtime_ != nullptr) {
    try {
      reanimated_core::GuardedRuntime::Access access = guarded_->acquire();
      context_.reset();
      (void)access;
    } catch (const std::exception& error) {
      reportTaskFailure("worker-teardown", error.what());
    }
    guarded_->markDestroyed();
  }
  guarded_.reset();
  runtime_.reset();
}

bool WorkerRuntimeHost::start(std::function<void(jsi::Runtime&)> onReady, std::string* errorOut) {
  if (thread_.joinable()) {
    return alive_.load(std::memory_order_acquire);
  }
  auto ready = std::make_shared<SyncWaiter>();
  std::string name = name_;
  thread_ = std::thread([this, ready, onReady, name]() {
    // The Hermes runtime gets the platform thread name, so `getCurrentThreadId()`
    // reports something an operator can find in a native stack trace.
    (void)pthread_setname_np(pthread_self(), name.c_str());
    threadMain(ready, onReady);
  });
  if (!ready->wait(kUiRuntimeStartTimeoutMs)) {
    android::logError("worker runtime %u did not become ready", runtimeId_);
    if (errorOut != nullptr) {
      *errorOut = "the Worklet Runtime did not become ready";
    }
    return false;
  }
  const SyncOutcome outcome = ready->outcome();
  if (!outcome.ok && errorOut != nullptr) {
    *errorOut = outcome.error;
  }
  return outcome.ok;
}

bool WorkerRuntimeHost::abort() {
  if (!abortable_) {
    return false;
  }
  abortRequested_.store(true, std::memory_order_release);
  queue_.halt();
  alive_.store(false, std::memory_order_release);
  return true;
}

bool WorkerRuntimeHost::postJob(std::function<void(jsi::Runtime&)> job) {
  if (!alive_.load(std::memory_order_acquire)) {
    return std::this_thread::get_id() == workerThreadId_;
  }
  return queue_.push(std::move(job));
}

SyncOutcome WorkerRuntimeHost::runSync(SyncBody body) {
  SyncOutcome outcome;
  if (!alive_.load(std::memory_order_acquire) || guarded_ == nullptr) {
    outcome.error = "the Worklet Runtime was aborted or is not running";
    return outcome;
  }
  try {
    // Acquire exclusive ownership of the worker's Hermes runtime on the calling
    // thread (TLA+ OwnershipMachine), so `runOnRuntimeSync` runs on the caller's
    // thread with zero thread-hop latency and full deadlock detection.
    reanimated_core::GuardedRuntime::Access access = guarded_->acquire();
    jsi::Runtime& runtime = access.runtime();
    body(runtime, outcome);
    executedJobs_.fetch_add(1, std::memory_order_acq_rel);
  } catch (const jsi::JSError& error) {
    outcome = SyncOutcome();
    outcome.ok = false;
    outcome.error = error.getMessage();
  } catch (const std::exception& error) {
    outcome = SyncOutcome();
    outcome.ok = false;
    outcome.error = error.what();
  }
  return outcome;
}

}  // namespace rnw
