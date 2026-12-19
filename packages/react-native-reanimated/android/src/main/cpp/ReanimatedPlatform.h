#pragma once

// Android platform glue of the Reanimated module (P5, P7).
//
// What lives here:
//   * logging and a monotonic clock;
//   * a JNI bridge to the two Java classes the Fabric adapter talks to
//     (`ReanimatedModule` for the thread hop, `ReanimatedUiOperations` for the
//     view operations);
//   * a bounded main-thread queue: a Fabric operation is always posted to the main
//     Looper, never performed from the JS thread.
//
// No `jsi::Runtime` appears here, so the JNI entry points can include this without
// pulling Hermes in.

#include <jni.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace rnr {

// Explicit upper bounds (P2).
inline constexpr uint32_t kMaxMainQueueJobs = 4096;
inline constexpr uint32_t kMaxDrainSteps = 4096;
inline constexpr uint32_t kSyncWaitTimeoutMs = 2000;
inline constexpr uint32_t kMaxEventHandlers = 4096;
inline constexpr uint32_t kMaxSensors = 128;
inline constexpr uint32_t kMaxKeyboardListeners = 32;
inline constexpr uint32_t kMaxCssKeyframes = 512;
inline constexpr size_t kMaxThreadNameBytes = 64;

namespace platform {

void logInfo(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void logWarn(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void logError(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

double nowMs() noexcept;

// The JNI bridge. Every call attaches the current thread first and never blocks
// past the post itself.
class JavaBridge {
 public:
  static JavaBridge& shared();

  JavaBridge(const JavaBridge&) = delete;
  JavaBridge& operator=(const JavaBridge&) = delete;

  void initialize(JavaVM* vm, jclass moduleClass, jclass uiOperationsClass);
  [[nodiscard]] bool initialized() const noexcept { return vm_ != nullptr; }

  // Wakes the main thread so it can drain the native queue.
  bool postToMainQueue(uint64_t handle);

  // Fabric view operations, executed by Java on the main thread.
  bool measureView(int32_t viewTag, double* outSixValues);
  bool scrollView(int32_t viewTag, double x, double y, bool animated);
  bool dispatchCommand(int32_t viewTag, const std::string& commandName, const std::string& argsJson);
  bool updateViewProps(int32_t viewTag, const std::string& propsJson);
  bool getViewProp(int32_t viewTag, const std::string& propName, std::string& outValue);
  bool removeView(int32_t viewTag);

  [[nodiscard]] JavaVM* vm() const noexcept { return vm_; }
  [[nodiscard]] JNIEnv* env();

 private:
  JavaBridge() = default;
  ~JavaBridge() = default;

  JavaVM* vm_{nullptr};
  jclass moduleClass_{nullptr};
  jclass uiOperationsClass_{nullptr};
  jmethodID postToMain_{nullptr};
  jmethodID measure_{nullptr};
  jmethodID scrollTo_{nullptr};
  jmethodID dispatchCommand_{nullptr};
  jmethodID updateView_{nullptr};
  jmethodID getViewProp_{nullptr};
  jmethodID removeView_{nullptr};
};

// Bounded FIFO of Fabric operations, drained on the Android main thread.
class MainQueue {
 public:
  MainQueue() = default;
  ~MainQueue() = default;

  MainQueue(const MainQueue&) = delete;
  MainQueue& operator=(const MainQueue&) = delete;

  bool push(std::function<void()> job);
  uint32_t drain(uint32_t maxSteps);
  [[nodiscard]] uint32_t size() const;
  void clear();

 private:
  mutable std::mutex mu_;
  std::vector<std::function<void()>> jobs_;
  bool clearRequested_{false};
};

}  // namespace platform
}  // namespace rnr
