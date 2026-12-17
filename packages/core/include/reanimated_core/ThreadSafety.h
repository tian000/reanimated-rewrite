#pragma once

#include <cstdint>
#include <mutex>

#include "reanimated_core/Assert.h"

#if defined(__clang__)
#define RW_CAPABILITY(x) __attribute__((capability(x)))
#define RW_SCOPED_CAPABILITY __attribute__((scoped_lockable))
#define RW_GUARDED_BY(x) __attribute__((guarded_by(x)))
#define RW_REQUIRES(...) __attribute__((requires_capability(__VA_ARGS__)))
#define RW_ACQUIRE(...) __attribute__((acquire_capability(__VA_ARGS__)))
#define RW_RELEASE(...) __attribute__((release_capability(__VA_ARGS__)))
#define RW_EXCLUDES(...) __attribute__((locks_excluded(__VA_ARGS__)))
#else
#define RW_CAPABILITY(x)
#define RW_SCOPED_CAPABILITY
#define RW_GUARDED_BY(x)
#define RW_REQUIRES(...)
#define RW_ACQUIRE(...)
#define RW_RELEASE(...)
#define RW_EXCLUDES(...)
#endif

namespace reanimated_core {

// Lock hierarchy ranks (P5): locks must only be acquired in strictly increasing rank order.
enum class LockRank : uint8_t {
  None = 0,
  RuntimeLifecycle = 1,
  HandleTable = 2,
  ViewOverlay = 3,
  MapperRegistry = 4,
  LayoutAnimation = 5,
  CssEngine = 6,
};

inline thread_local uint32_t tlsCoreLockDepth = 0;
inline thread_local uint8_t tlsCurrentLockRank = 0;

// Assert at every JSI boundary (P5): no core lock may be held while calling into Hermes/JSI.
inline void assertNoCoreLockHeldForJsi() noexcept {
  RW_ASSERT(tlsCoreLockDepth == 0);
}

class RW_CAPABILITY("mutex") RankedMutex {
 public:
  explicit RankedMutex(LockRank rank) noexcept : rank_(rank) {}
  RankedMutex(const RankedMutex&) = delete;
  RankedMutex& operator=(const RankedMutex&) = delete;

  void lock() RW_ACQUIRE() {
    const auto r = static_cast<uint8_t>(rank_);
    RW_ASSERT(r > tlsCurrentLockRank);
    mu_.lock();
    prevRank_ = tlsCurrentLockRank;
    tlsCurrentLockRank = r;
    tlsCoreLockDepth += 1;
  }

  void unlock() RW_RELEASE() {
    RW_ASSERT(tlsCoreLockDepth > 0);
    tlsCoreLockDepth -= 1;
    tlsCurrentLockRank = prevRank_;
    mu_.unlock();
  }

 private:
  std::mutex mu_;
  LockRank rank_;
  uint8_t prevRank_{0};
};

class RW_SCOPED_CAPABILITY ScopedLock {
 public:
  explicit ScopedLock(RankedMutex& mu) RW_ACQUIRE(mu) : mu_(mu) { mu_.lock(); }
  ~ScopedLock() RW_RELEASE() { mu_.unlock(); }
  ScopedLock(const ScopedLock&) = delete;
  ScopedLock& operator=(const ScopedLock&) = delete;

 private:
  RankedMutex& mu_;
};

} // namespace reanimated_core
