#pragma once

#include <cstdint>

#include "reanimated_core/Assert.h"
#include "reanimated_core/CoreLimits.h"

namespace reanimated_core::sm {

// 1:1 mirror of specs/shareable-host/ShareableHost.tla (P1, P4).
//
// A Shareable is created on the RN runtime and hosted lazily on first use on a
// host runtime. Guests on other runtimes hold a native reference to the cell.
// Because the host JS object's brand holds only a WEAK reference to the cell,
// releasing every guest leaves no native ownership cycle (P4).
enum class ShareableState : uint8_t {
  Unbound,
  Hosted,
  HostDead,
  Collected,
};

enum class ShareableEvent : uint8_t {
  HostOnFirstUse,      // materialize the host JS object
  CreateGuest,         // send to another runtime: +1 guest reference
  GuestAccess,         // get/set from a guest (sync or async)
  ReleaseGuest,        // guest released / collected
  CollectHostObject,   // host JS object collected once no guest remains
  CollectUnbound,      // unbound cell with no guests is collected
  DestroyHostRuntime,  // host runtime destroyed
};

class ShareableHostMachine {
 public:
  explicit ShareableHostMachine(uint32_t maxGuests = kMaxGuestsPerShareable,
                                uint32_t initialGuests = 1) noexcept
      : maxGuests_(maxGuests), guests_(initialGuests) {
    RW_ASSERT(maxGuests_ > 0);
    RW_ASSERT(guests_ <= maxGuests_);
  }

  [[nodiscard]] ShareableState state() const noexcept { return state_; }
  [[nodiscard]] bool hostAlive() const noexcept { return hostAlive_; }
  [[nodiscard]] bool hostObjLive() const noexcept { return hostObjLive_; }
  [[nodiscard]] uint32_t guests() const noexcept { return guests_; }
  [[nodiscard]] bool valuePreserved() const noexcept { return valuePreserved_; }
  [[nodiscard]] bool badHostAccess() const noexcept { return badHostAccess_; }
  [[nodiscard]] uint64_t servedAccesses() const noexcept { return servedAccesses_; }
  [[nodiscard]] uint64_t rejectedAccesses() const noexcept { return rejectedAccesses_; }

  bool apply(ShareableEvent event) noexcept {
    bool accepted = false;
    switch (event) {
      case ShareableEvent::HostOnFirstUse:
        if (state_ == ShareableState::Unbound && hostAlive_ && guests_ > 0) {
          state_ = ShareableState::Hosted;
          hostObjLive_ = true;
          accepted = true;
        }
        break;
      case ShareableEvent::CreateGuest:
        if ((state_ == ShareableState::Unbound || state_ == ShareableState::Hosted) &&
            guests_ > 0 && guests_ < maxGuests_) {
          guests_ += 1;
          accepted = true;
        }
        break;
      case ShareableEvent::GuestAccess:
        accepted = guestAccess();
        break;
      case ShareableEvent::ReleaseGuest:
        if (guests_ > 0) {
          guests_ -= 1;
          accepted = true;
        }
        break;
      case ShareableEvent::CollectHostObject:
        if (state_ == ShareableState::Hosted && guests_ == 0 && hostObjLive_) {
          hostObjLive_ = false;
          state_ = ShareableState::Collected;
          valuePreserved_ = false;
          accepted = true;
        }
        break;
      case ShareableEvent::CollectUnbound:
        if (state_ == ShareableState::Unbound && guests_ == 0) {
          state_ = ShareableState::Collected;
          valuePreserved_ = false;
          accepted = true;
        }
        break;
      case ShareableEvent::DestroyHostRuntime:
        if (hostAlive_) {
          hostAlive_ = false;
          hostObjLive_ = false;
          state_ = (state_ == ShareableState::Collected) ? ShareableState::Collected
                                                        : ShareableState::HostDead;
          accepted = true;
        }
        break;
    }
    checkInvariants();
    return accepted;
  }

  void checkInvariants() const noexcept {
    // TLA+ NoAccessToDeadHost.
    RW_ASSERT(!badHostAccess_);
    // TLA+ ValueNotLostWhileGuestExists.
    if (guests_ > 0 && hostAlive_) {
      RW_ASSERT(valuePreserved_);
    }
    // TLA+ NoHostObjAfterHostDeath.
    if (!hostAlive_) {
      RW_ASSERT(!hostObjLive_);
    }
    // TLA+ TypeOK.
    RW_ASSERT(guests_ <= maxGuests_);
  }

 private:
  // A guest access checks hostAlive/state atomically: it is served only while
  // the host is Hosted and alive, and is rejected cleanly otherwise (never
  // touching a dead host runtime).
  bool guestAccess() noexcept {
    if (guests_ == 0) {
      return false;
    }
    if (state_ == ShareableState::Hosted && hostAlive_) {
      servedAccesses_ += 1;
      return true;
    }
    if (state_ == ShareableState::HostDead) {
      // Rejected cleanly: a dead host is never dereferenced.
      rejectedAccesses_ += 1;
    }
    return false;
  }

  ShareableState state_{ShareableState::Unbound};
  uint32_t maxGuests_{kMaxGuestsPerShareable};
  uint32_t guests_{1};
  bool hostAlive_{true};
  bool hostObjLive_{false};
  bool valuePreserved_{true};
  bool badHostAccess_{false};
  uint64_t servedAccesses_{0};
  uint64_t rejectedAccesses_{0};
};

} // namespace reanimated_core::sm
