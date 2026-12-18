#pragma once

// `globalThis.__reanimatedModuleProxy`: the native half of the Reanimated module
// (P3, P6, P7).
//
// Everything here is one thin layer over `reanimated_core::reanimated::ReanimatedEngine`:
//
//   * the engine owns the view overlay, the mapper registry, the layout-animation
//     manager and the CSS engine, all verified by the TLA+ specs;
//   * the Fabric adapter is the only place that touches a real view, and it only
//     ever *posts* to the Android main thread (`ReanimatedUiOperations` in Java);
//   * the proxy exposes the published `ReanimatedModuleProxy` surface as host
//     functions, in one dispatch table, so a missing or misspelled method fails in
//     one place.
//
// The proxy stores no `jsi::Value` and no runtime pointer (P4): every value it keeps
// is a native id in a bounded registry.

#include <jsi/jsi.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "ReanimatedPlatform.h"
#include "reanimated_core/RNAdapter.h"
#include "reanimated_core/CoreLimits.h"
#include "reanimated_core/Frame/FrameLimits.h"
#include "reanimated_core/Reanimated/ReanimatedEngine.h"

namespace rnr {

// The narrow Fabric boundary of the Android module. Every operation is posted to
// the main thread; `measure` is the only one that waits, and it is bounded.
class FabricAdapter final : public reanimated_core::RNAdapter {
 public:
  explicit FabricAdapter(platform::MainQueue& queue) : queue_(queue) {}
  ~FabricAdapter() override = default;

  FabricAdapter(const FabricAdapter&) = delete;
  FabricAdapter& operator=(const FabricAdapter&) = delete;

  void applyPropsOverlay(const std::vector<std::pair<reanimated_core::ViewHandle,
                                                    reanimated_core::PropMap>>& batch) override;
  void scheduleFrame() override;
  reanimated_core::MeasuredRect measure(int32_t viewTag) override;
  void scrollTo(int32_t viewTag, double x, double y, bool animated) override;
  void dispatchCommand(int32_t viewTag, const std::string& commandName,
                       const reanimated_core::PropList& args) override;
  void removeDetachedView(int32_t viewTag) override;

  [[nodiscard]] uint64_t propsBatches() const noexcept { return propsBatches_.load(); }
  [[nodiscard]] uint64_t commands() const noexcept { return commands_.load(); }
  [[nodiscard]] uint64_t measurements() const noexcept { return measurements_.load(); }
  [[nodiscard]] uint64_t removedViews() const noexcept { return removedViews_.load(); }
  [[nodiscard]] uint64_t frameRequests() const noexcept { return frameRequests_.load(); }

 private:
  platform::MainQueue& queue_;
  std::atomic<uint64_t> propsBatches_{0};
  std::atomic<uint64_t> commands_{0};
  std::atomic<uint64_t> measurements_{0};
  std::atomic<uint64_t> removedViews_{0};
  std::atomic<uint64_t> frameRequests_{0};
};

class ReanimatedProxy final : public facebook::jsi::HostObject {
 public:
  ReanimatedProxy();
  ~ReanimatedProxy() override = default;

  facebook::jsi::Value get(facebook::jsi::Runtime& runtime,
                           const facebook::jsi::PropNameID& name) override;
  void set(facebook::jsi::Runtime& runtime,
           const facebook::jsi::PropNameID& name,
           const facebook::jsi::Value& value) override;
  std::vector<facebook::jsi::PropNameID> getPropertyNames(facebook::jsi::Runtime& runtime) override;

  // Drives the engine: mappers, CSS transitions, layout timers and the overlay
  // flush. Called from JS once per frame through `onFrameTick`.
  double onFrameTick(double nowMs) RW_EXCLUDES(engineMu_);

  // Runs the Fabric operations the adapter posted. Android main thread only.
  uint32_t drainMainQueue();

  [[nodiscard]] static const std::vector<const char*>& methodNames();

 private:
  facebook::jsi::Value dispatch(facebook::jsi::Runtime& runtime,
                               const std::string& name,
                               const facebook::jsi::Value* args,
                               size_t count);

  platform::MainQueue mainQueue_;
  FabricAdapter adapter_{mainQueue_};
  reanimated_core::reanimated::ReanimatedEngine engine_{adapter_};
  // Serialises the engine tick against a JS-thread call (P5: never held across a
  // JSI call - every engine entry point copies what it needs and returns). Its rank
  // is the lowest one, so acquiring it first can never invert the core lock order.
  mutable reanimated_core::RankedMutex engineMu_{reanimated_core::LockRank::RuntimeLifecycle};

  // Bounded registries. The ids are what JS hands back, so they are stable and
  // generation-free: an unregistered id is simply unknown.
  uint32_t nextEventHandlerId_{1};
  uint32_t nextSensorId_{1};
  uint32_t nextKeyboardListenerId_{1};
  std::unordered_map<uint32_t, std::string> eventHandlers_;
  std::unordered_map<uint32_t, int32_t> sensors_;
  std::unordered_map<uint32_t, int32_t> keyboardListeners_;

  // Feature flags and CSS keyframe registrations, both bounded.
  std::unordered_map<std::string, bool> dynamicFlags_;
  std::unordered_map<std::string, bool> cssKeyframes_;

  // `setShouldAnimateExitingForTag` memory, bounded by kMaxEventHandlers.
  std::unordered_map<int32_t, bool> animateExitingByTag_;
};

}  // namespace rnr
