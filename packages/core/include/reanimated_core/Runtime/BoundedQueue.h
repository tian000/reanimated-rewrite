#pragma once

#include <cstdint>
#include <memory>

#include "reanimated_core/Assert.h"

namespace reanimated_core {

// TigerStyle bounded FIFO (P2): fixed capacity, no per-push allocation, no
// unbounded growth. Capacity is a compile-time constant from CoreLimits.h.
template <typename T, uint32_t Capacity>
class FixedQueue {
 public:
  static_assert(Capacity > 0, "FixedQueue capacity must be positive");

  FixedQueue() noexcept : items_(std::make_unique<T[]>(Capacity)) {}

  FixedQueue(const FixedQueue&) = delete;
  FixedQueue& operator=(const FixedQueue&) = delete;

  [[nodiscard]] static constexpr uint32_t capacity() noexcept { return Capacity; }
  [[nodiscard]] uint32_t size() const noexcept { return size_; }
  [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
  [[nodiscard]] bool full() const noexcept { return size_ == Capacity; }

  bool push(T value) noexcept {
    if (size_ >= Capacity) {
      return false;
    }
    items_[tail_] = value;
    tail_ = (tail_ + 1) % Capacity;
    size_ += 1;
    return true;
  }

  bool pop(T& out) noexcept {
    if (size_ == 0) {
      return false;
    }
    out = items_[head_];
    head_ = (head_ + 1) % Capacity;
    size_ -= 1;
    return true;
  }

  void clear() noexcept {
    head_ = 0;
    tail_ = 0;
    size_ = 0;
  }

 private:
  std::unique_ptr<T[]> items_;
  uint32_t head_{0};
  uint32_t tail_{0};
  uint32_t size_{0};
};

} // namespace reanimated_core
