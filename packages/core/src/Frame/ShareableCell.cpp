#include "reanimated_core/Frame/ShareableCell.h"

#include <algorithm>
#include <chrono>

namespace reanimated_core {

// --- ShareableCell ----------------------------------------------------------

ShareableCell::ShareableCell(std::shared_ptr<const Frame> initial) : frame_(std::move(initial)) {}

ShareableCell::~ShareableCell() = default;

std::shared_ptr<ShareableCell> ShareableCell::create(std::shared_ptr<const Frame> initial) {
  auto cell = std::shared_ptr<ShareableCell>(new ShareableCell(std::move(initial)));
  // The creator owns the first guest reference (TLA+ initialGuests = 1).
  RW_ASSERT(cell->machine_.guests() == 1);
  return cell;
}

bool ShareableCell::hostOnFirstUse() {
  ScopedLock guard(mu_);
  return machine_.apply(sm::ShareableEvent::HostOnFirstUse);
}

bool ShareableCell::publish(std::shared_ptr<const Frame> frame) {
  ScopedLock guard(mu_);
  switch (machine_.state()) {
    case sm::ShareableState::Unbound:
    case sm::ShareableState::Hosted:
      frame_ = std::move(frame);
      return true;
    case sm::ShareableState::HostDead:
    case sm::ShareableState::Collected:
      return false;
  }
  RW_UNREACHABLE();
}

std::shared_ptr<const Frame> ShareableCell::snapshot() const {
  ScopedLock guard(mu_);
  return frame_;
}

bool ShareableCell::guestAccessLocked() {
  // GuestAccess is the single transition that decides served vs. rejected: a
  // dead host is rejected here and never dereferenced.
  if (!machine_.apply(sm::ShareableEvent::GuestAccess)) {
    return false;
  }
  RW_ASSERT(frame_ != nullptr || machine_.state() == sm::ShareableState::Unbound);
  return true;
}

ShareableCell::Guest ShareableCell::createGuest() {
  std::shared_ptr<ShareableCell> self = shared_from_this();
  {
    ScopedLock guard(mu_);
    if (!machine_.apply(sm::ShareableEvent::CreateGuest)) {
      return Guest();
    }
  }
  return Guest(std::move(self));
}

bool ShareableCell::releaseGuest() {
  ScopedLock guard(mu_);
  // Releasing the last guest never destroys the host object implicitly: the host
  // side owns that transition (collectIfUnused), so a still-mounted host keeps
  // its payload.
  return machine_.apply(sm::ShareableEvent::ReleaseGuest);
}

void ShareableCell::onHostRuntimeDestroyed() {
  ScopedLock guard(mu_);
  (void)machine_.apply(sm::ShareableEvent::DestroyHostRuntime);
}

bool ShareableCell::collectIfUnused() {
  ScopedLock guard(mu_);
  if (machine_.guests() != 0) {
    return false;
  }
  if (!machine_.apply(sm::ShareableEvent::CollectHostObject)) {
    return false;
  }
  // TLA+ CollectHostObject clears the preserved value: release the payload so the
  // native bytes are actually freed (P4).
  frame_.reset();
  return true;
}

sm::ShareableState ShareableCell::state() const {
  ScopedLock guard(mu_);
  return machine_.state();
}

uint32_t ShareableCell::guests() const {
  ScopedLock guard(mu_);
  return machine_.guests();
}

bool ShareableCell::hostAlive() const {
  ScopedLock guard(mu_);
  return machine_.hostAlive();
}

size_t ShareableCell::retainedBytes() const {
  ScopedLock guard(mu_);
  return frame_ == nullptr ? 0 : frame_->size();
}

uint64_t ShareableCell::servedAccesses() const {
  ScopedLock guard(mu_);
  return machine_.servedAccesses();
}

uint64_t ShareableCell::rejectedAccesses() const {
  ScopedLock guard(mu_);
  return machine_.rejectedAccesses();
}

// --- ShareableCell::Guest ---------------------------------------------------

ShareableCell::Guest::~Guest() {
  if (cell_ != nullptr) {
    (void)cell_->releaseGuest();
    cell_.reset();
  }
}

ShareableCell::Guest& ShareableCell::Guest::operator=(Guest&& other) noexcept {
  if (this != &other) {
    if (cell_ != nullptr) {
      (void)cell_->releaseGuest();
    }
    cell_ = std::move(other.cell_);
  }
  return *this;
}

bool ShareableCell::Guest::read(std::shared_ptr<const Frame>& out) {
  if (cell_ == nullptr) {
    return false;
  }
  std::shared_ptr<const Frame> value;
  {
    ScopedLock guard(cell_->mu_);
    if (!cell_->guestAccessLocked()) {
      return false;
    }
    value = cell_->frame_;
  }
  out = std::move(value);
  return true;
}

bool ShareableCell::Guest::write(std::shared_ptr<const Frame> frame) {
  if (cell_ == nullptr) {
    return false;
  }
  ScopedLock guard(cell_->mu_);
  if (!cell_->guestAccessLocked()) {
    return false;
  }
  cell_->frame_ = std::move(frame);
  return true;
}

// --- SynchronizableCell -----------------------------------------------------

SynchronizableCell::SynchronizableCell(double initialValue)
    : value_(initialValue), version_(1), hasValue_(true) {}

SynchronizableCell::~SynchronizableCell() = default;

uint32_t SynchronizableCell::boundedTimeoutMs(uint32_t timeoutMs) noexcept {
  return std::min<uint32_t>(timeoutMs, kSynchronizableMaxTimeoutMs);
}

void SynchronizableCell::set(double value) {
  ScopedLock guard(mu_);
  value_ = value;
  version_ += 1;
  hasValue_ = true;
  sets_ += 1;
  // notify_all outside the lock would be preferable for wake-up latency, but
  // condition_variable_any already releases the mutex while waking waiters.
  cv_.notify_all();
}

bool SynchronizableCell::tryGet(double& out) const {
  ScopedLock guard(mu_);
  if (!hasValue_) {
    return false;
  }
  out = value_;
  serves_ += 1;
  return true;
}

bool SynchronizableCell::getBlocking(double& out, uint32_t timeoutMs) {
  const uint32_t boundedMs = boundedTimeoutMs(timeoutMs);
  std::unique_lock<RankedMutex> lock(mu_);
  if (hasValue_) {
    out = value_;
    serves_ += 1;
    return true;
  }
  if (waiters_ >= maxWaiters_) {
    rejectedWaiters_ += 1;
    return false;
  }
  waiters_ += 1;
  const bool ready = cv_.wait_for(lock, std::chrono::milliseconds(boundedMs),
                                 [this]() { return hasValue_; });
  RW_ASSERT(waiters_ > 0);
  waiters_ -= 1;
  if (!ready) {
    timeouts_ += 1;
    return false;
  }
  out = value_;
  serves_ += 1;
  return true;
}

bool SynchronizableCell::getBlockingAfter(uint64_t knownVersion, double& out,
                                          uint32_t timeoutMs) {
  const uint32_t boundedMs = boundedTimeoutMs(timeoutMs);
  std::unique_lock<RankedMutex> lock(mu_);
  if (hasValue_ && version_ != knownVersion) {
    out = value_;
    serves_ += 1;
    return true;
  }
  if (waiters_ >= maxWaiters_) {
    rejectedWaiters_ += 1;
    return false;
  }
  waiters_ += 1;
  const bool ready = cv_.wait_for(lock, std::chrono::milliseconds(boundedMs), [this, knownVersion]() {
    return hasValue_ && version_ != knownVersion;
  });
  RW_ASSERT(waiters_ > 0);
  waiters_ -= 1;
  if (!ready) {
    timeouts_ += 1;
    return false;
  }
  out = value_;
  serves_ += 1;
  return true;
}

bool SynchronizableCell::hasValue() const {
  ScopedLock guard(mu_);
  return hasValue_;
}

uint64_t SynchronizableCell::version() const {
  ScopedLock guard(mu_);
  return version_;
}

uint32_t SynchronizableCell::waiters() const {
  ScopedLock guard(mu_);
  return waiters_;
}

uint64_t SynchronizableCell::sets() const {
  ScopedLock guard(mu_);
  return sets_;
}

uint64_t SynchronizableCell::serves() const {
  ScopedLock guard(mu_);
  return serves_;
}

uint64_t SynchronizableCell::timeouts() const {
  ScopedLock guard(mu_);
  return timeouts_;
}

uint64_t SynchronizableCell::rejectedWaiters() const {
  ScopedLock guard(mu_);
  return rejectedWaiters_;
}

} // namespace reanimated_core
