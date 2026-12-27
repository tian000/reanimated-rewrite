#pragma once

// Android platform glue shared by every Worklets translation unit (P2, P5).
//
// What lives here:
//   * the explicit upper bounds of the Android side (TigerStyle, P2);
//   * a JNI environment cache (`JavaBridge`) that attaches the calling thread
//     before it enters Java, and never does so while a core lock is held (P5);
//   * the two Android thread hops the module needs: the main/UI Looper and the
//     React Native JS queue. Both are posts, never a blocking JNI call from a
//     thread that holds a core lock (P5);
//   * a monotonic clock in milliseconds and the platform thread name.
//
// Nothing here touches a `jsi::Runtime`, so the JNI entry points can include it
// without pulling Hermes into the translation unit.

#include <jni.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace rnw {

// --- explicit upper bounds (P2: every queue and table has a named cap) -------

// Worker runtimes a process may create. Matches the JS-side host fallback bound.
inline constexpr uint32_t kMaxWorkerRuntimes = 1024;

// Runtime ids: the reserved kinds, then workers above kFirstWorkerRuntimeId.
// `RuntimeKind` in the pinned TS declarations numbers RN=1, UI=2, Worker=3; a
// *runtime id* is a different thing: UI keeps 2, workers start at 100.
inline constexpr uint32_t kRnRuntimeId = 1;
inline constexpr uint32_t kUiRuntimeId = 2;
inline constexpr uint32_t kWorkerRuntimeKind = 3;
inline constexpr uint32_t kFirstWorkerRuntimeId = 100;

// Native serializable references (one generational slot each).
inline constexpr uint32_t kMaxSerializableRefs = 524288;

// Remote (cross-runtime) function registrations.
inline constexpr uint32_t kMaxRemoteFunctions = 65536;

// Compiled worklet functions cached per runtime.
inline constexpr uint32_t kMaxCachedWorkletsPerRuntime = 1024;

// Per-runtime prop-name cache handed to the core JsiFrameBridge.
inline constexpr uint32_t kPropNameCacheEntries = 512;

// Jobs that may wait for the main Looper / the RN JS queue.
inline constexpr uint32_t kMaxMainQueueJobs = 4096;
inline constexpr uint32_t kMaxJsQueueJobs = 4096;

// Jobs that may wait for one Worklet Runtime thread.
inline constexpr uint32_t kMaxWorkerQueueJobs = 4096;

// One drain of the main/JS queue runs at most this many jobs (RunLoop bound).
inline constexpr uint32_t kMaxDrainSteps = 4096;

// Bounded wait for a synchronous cross-runtime call. A call that cannot be
// served in this budget throws instead of hanging the caller.
inline constexpr uint32_t kSyncWaitTimeoutMs = 5000;

// Bounded wait for Java to create the UI runtime on the main Looper.
inline constexpr uint32_t kUiRuntimeStartTimeoutMs = 5000;

// Longest thread name reported by getCurrentThreadId().
inline constexpr size_t kMaxThreadNameBytes = 64;

namespace android {

// --- logging ----------------------------------------------------------------

void logInfo(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void logWarn(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void logError(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// --- clock ------------------------------------------------------------------

// Monotonic milliseconds. The UI runtime's `performance.now` and every timeout in
// this module are measured with it, so no wall-clock jump can stall a wait.
double nowMs() noexcept;

// --- JNI --------------------------------------------------------------------

// Process-wide JavaVM plus the cached ids of `WorkletsModule`'s static bridge
// methods. Every call attaches the current thread first (an unattached thread
// has no JNIEnv) and never blocks the caller past the post itself.
class JavaBridge {
 public:
  static JavaBridge& shared();

  JavaBridge(const JavaBridge&) = delete;
  JavaBridge& operator=(const JavaBridge&) = delete;

  // Idempotent. `vm` comes from JNI_OnLoad; `moduleClass` is the
  // `com.reanimatedrewrite.worklets.WorkletsModule` class the caller resolved.
  void initialize(JavaVM* vm, jclass moduleClass);

  [[nodiscard]] bool initialized() const noexcept { return vm_ != nullptr; }

  // Asks Java to post one drain of the native main queue to the main Looper.
  // Returns false when Java could not be reached (no VM, or a queued/runtime
  // exception), so the caller can report instead of stranding work silently.
  bool postToMainQueue(uint64_t engineHandle);

  // Same, but onto the React Native JS queue (the JS thread).
  bool postToJsQueue(uint64_t engineHandle);

  // Reads `assets/index.android.bundle` for Bundle Mode Worklet Runtimes.
  bool readBundleAsset(std::vector<uint8_t>& out);

  struct HttpResponse {
    int32_t status{0};
    std::string statusText;
    std::string headersJson;
    std::vector<uint8_t> body;
    std::string decodedText;
    std::string finalUrl;
    std::string error;
  };

  // Performs one blocking HTTP request via `WorkletsHttp.httpRequest`.
  HttpResponse httpRequest(const std::string& method,
                           const std::string& url,
                           const std::string& headersJson,
                           const std::vector<uint8_t>& body);

  using WsEventHandler = std::function<void(int32_t kind,
                                            int32_t code,
                                            const std::string& text,
                                            const std::vector<uint8_t>& binary)>;
  void registerWsHandler(int32_t id, WsEventHandler handler);
  void unregisterWsHandler(int32_t id);
  void dispatchWsEvent(int32_t id,
                       int32_t kind,
                       int32_t code,
                       const std::string& text,
                       const std::vector<uint8_t>& binary);
  void wsConnect(int32_t id, const std::string& url, const std::string& protocols);
  bool wsSendText(int32_t id, const std::string& text);
  bool wsSendBinary(int32_t id, const std::vector<uint8_t>& data);
  void wsClose(int32_t id, int32_t code, const std::string& reason);

  // The JavaVM, for JNI entry points that need to attach explicitly.
  [[nodiscard]] JavaVM* vm() const noexcept { return vm_; }

  // The current thread's JNIEnv, attaching it when needed (daemon attach, so a
  // late-attached runtime thread never keeps the VM alive by itself).
  [[nodiscard]] JNIEnv* env();

 private:
  JavaBridge() = default;
  ~JavaBridge() = default;

  JavaVM* vm_{nullptr};
  jclass moduleClass_{nullptr};  // global reference
  jclass httpClass_{nullptr};
  jmethodID postToMain_{nullptr};
  jmethodID postToJs_{nullptr};
  jmethodID readBundleAsset_{nullptr};
  jmethodID httpRequest_{nullptr};
  jmethodID wsConnect_{nullptr};
  jmethodID wsSendText_{nullptr};
  jmethodID wsSendBinary_{nullptr};
  jmethodID wsClose_{nullptr};
  std::mutex wsHandlersMu_;
  std::unordered_map<int32_t, WsEventHandler> wsHandlers_;
};

// --- thread identity --------------------------------------------------------

// The Android thread name of the calling thread, or a synthetic
// "<unknown-thread>" when the platform will not report one. Bounded by
// kMaxThreadNameBytes.
std::string currentThreadName();

}  // namespace android
}  // namespace rnw
