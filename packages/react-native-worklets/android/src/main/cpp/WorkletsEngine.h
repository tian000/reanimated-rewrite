#pragma once

// The Worklets engine: every runtime, table and scheduling decision of the
// Android bridge in one place (P1, P3, P4, P5).
//
// Ownership:
//   * the JS thread owns `rn_` (React Native's own Hermes runtime, entered only
//     from that thread through the JS-queue drain);
//   * the Android main thread owns `ui_`;
//   * each worker thread owns its own runtime.
// Nothing else ever enters a runtime: the engine posts work to the thread that
// owns it, and a synchronous call is a posted job plus a bounded waiter.
//
// The engine is the `CodecHost` of the wire codec, so the codec stays free of
// scheduling policy while the engine stays free of wire details.

#include <jsi/jsi.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "WorkletsCodec.h"
#include "WorkletsCommon.h"
#include "WorkletsRuntime.h"
#include "WorkletsSerializable.h"
#include "reanimated_core/Frame/Frame.h"
#include "reanimated_core/Frame/WorkletRegistry.h"
#include "reanimated_core/ThreadSafety.h"

namespace rnw {

// The static (build-time) feature flags, mirrored from the JS build config. The
// names are the ones the published types declare; an unknown name is a caller
// bug and answers `false` while being reported.
enum class StaticFlag : uint8_t {
  RuntimeTestFlag = 0,
  IosDynamicFramerate = 1,
  EnableCrossRuntimeStackTraces = 2,
};

inline constexpr uint8_t kStaticFlagCount = 3;

[[nodiscard]] bool parseStaticFlag(const std::string& name, StaticFlag& out) noexcept;
[[nodiscard]] const char* staticFlagName(StaticFlag flag) noexcept;

// One Worklet Runtime that is not the UI runtime.
struct WorkerEntry {
  uint32_t runtimeId{0};
  std::string name;
  std::shared_ptr<WorkerRuntimeHost> host;
  // The initializer worklet, kept alive for as long as the runtime is (P4).
  std::shared_ptr<NativeSerializable> initializer;
};

// What a job for the React Native JS thread does.
enum class RnJobKind : uint8_t {
  CallCallee = 0,     // call a serializable (a worklet or an owned function)
  CallRemote = 1,     // call a function owned by the JS runtime, by remote id
  ReleaseRemote = 2,  // drop a remote function entry on the JS thread (P4)
  PauseForSync = 3,   // park the JS thread outside Hermes while UI/Worker runs runOnRNSync
};

struct RnSyncBarrier {
  std::mutex mu;
  std::condition_variable cv;
  bool parked{false};
  bool done{false};
};

// A pending job for the React Native JS thread: values are already encoded in the
// runtime that produced them, so the JS thread only has to decode and call.
struct RnJob {
  RnJobKind kind{RnJobKind::CallCallee};
  std::shared_ptr<NativeSerializable> callee;
  std::shared_ptr<const reanimated_core::Frame> arguments;
  uint32_t remoteId{0};
  std::shared_ptr<SyncWaiter> waiter;  // set for runOnRNSync
  std::shared_ptr<NativeSerializable> argumentsOwner;  // keeps arguments childRefs alive (P4)
  std::shared_ptr<RnSyncBarrier> barrier{nullptr};     // set for PauseForSync
};

class WorkletsEngine final : public CodecHost,
                             public std::enable_shared_from_this<WorkletsEngine> {
 public:
  WorkletsEngine();
  ~WorkletsEngine() override;

  WorkletsEngine(const WorkletsEngine&) = delete;
  WorkletsEngine& operator=(const WorkletsEngine&) = delete;

  // --- install / teardown ---------------------------------------------------

  // Binds the engine to React Native's Hermes runtime. MUST run on the JS thread.
  bool attachRnRuntime(facebook::jsi::Runtime& runtime, bool bundleModeEnabled);

  // Creates the UI runtime. MUST run on the Android main thread.
  bool startUiRuntime();

  // Installs `globalThis.__workletsModuleProxy` in the React Native runtime.
  // MUST run on the JS thread, after startUiRuntime().
  bool installProxyInRnRuntime();

  // Drops the React Native half of the bridge. MUST run on the JS thread: the
  // per-runtime PropNameID and compiled-function caches belong to that runtime, and
  // destroying a jsi handle from another thread is not allowed (P4, P5).
  void detachRnRuntime();

  // Releases every runtime and table. The UI half runs on the main thread; the
  // worker threads are stopped and joined. When the React Native half was not
  // detached first, its handles are abandoned instead of released from the wrong
  // thread.
  void teardown();

  // --- contexts -------------------------------------------------------------

  [[nodiscard]] RuntimeContext& rnContext() noexcept { return rn_; }
  // The context of `runtimeId`, or nullptr when the runtime does not exist.
  RuntimeContext* contextOf(uint32_t runtimeId) noexcept;
  [[nodiscard]] bool bundleModeEnabled() const noexcept { return bundleModeEnabled_; }

  // --- CodecHost ------------------------------------------------------------

  std::shared_ptr<NativeSerializable> lookupSerializable(uint32_t slot,
                                                         uint32_t generation) override;
  facebook::jsi::Value materializeSerializable(
      RuntimeContext& context, const std::shared_ptr<NativeSerializable>& serializable) override;
  std::shared_ptr<NativeSerializable> serializableForFunction(
      RuntimeContext& context, const facebook::jsi::Function& function,
      const std::string& name) override;
  std::shared_ptr<NativeSerializable> serializableForRemotePlaceholder(
      uint32_t ownerRuntimeId, uint32_t remoteId) override;
  std::shared_ptr<NativeSerializable> serializableForBigInt(
      RuntimeContext& context, const facebook::jsi::Value& value) override;
  std::shared_ptr<NativeSerializable> tryEncodeCustomSerializable(
      RuntimeContext& context, const facebook::jsi::Object& object) override;
  std::shared_ptr<NativeSerializable> serializableForArrayBufferView(
      RuntimeContext& context, const facebook::jsi::Object& object) override;
  std::shared_ptr<NativeSerializable> serializableForHostObject(
      RuntimeContext& context, std::shared_ptr<facebook::jsi::HostObject> hostObject) override;

  // --- minting --------------------------------------------------------------

  // Mints the JS reference object for a payload (a HostObject that answers
  // `__serializableRef` and reports its retained bytes to Hermes).
  facebook::jsi::Value makeReference(RuntimeContext& context,
                                     const std::shared_ptr<NativeSerializable>& payload);
  // Encodes `value` into a new payload of kind Value. nullptr on failure.
  std::shared_ptr<NativeSerializable> encodeValue(RuntimeContext& context,
                                                 const facebook::jsi::Value& value);
  std::shared_ptr<NativeSerializable> encodeEphemeralValue(RuntimeContext& context,
                                                           const facebook::jsi::Value& value);
  std::shared_ptr<NativeSerializable> encodePlainNative(RuntimeContext& context,
                                                        const facebook::jsi::Value& value,
                                                        bool shouldPersistRemote);
  std::shared_ptr<NativeSerializable> mintEmpty(SerializableKind kind);
  std::shared_ptr<NativeSerializable> mintValueFrame(RuntimeContext& context,
                                                     std::shared_ptr<const reanimated_core::Frame> frame);
  std::shared_ptr<NativeSerializable> mintWorklet(RuntimeContext& context,
                                                  const facebook::jsi::Object& props,
                                                  bool persistRemote);
  std::shared_ptr<NativeSerializable> mintShareable(RuntimeContext& context,
                                                    uint32_t hostRuntimeId,
                                                    const facebook::jsi::Value& initial,
                                                    bool initSynchronously,
                                                    const facebook::jsi::Value& decorateHost,
                                                    const facebook::jsi::Value& decorateGuest);
  std::shared_ptr<NativeSerializable> mintSynchronizable(RuntimeContext& context,
                                                         const facebook::jsi::Value& initial,
                                                         bool isFixed);
  std::shared_ptr<NativeSerializable> mintCustom(RuntimeContext& context,
                                                 const facebook::jsi::Value& data,
                                                 uint32_t typeId);
  void registerCustomSerializable(uint32_t typeId,
                                  std::shared_ptr<NativeSerializable> determineWorklet,
                                  std::shared_ptr<NativeSerializable> packWorklet,
                                  std::shared_ptr<NativeSerializable> unpackWorklet);
  std::shared_ptr<NativeSerializable> mintOpaque(RuntimeContext& context,
                                                 const facebook::jsi::Object& object);
  std::shared_ptr<NativeSerializable> mintHostObject(RuntimeContext& context,
                                                     std::shared_ptr<facebook::jsi::HostObject> hostObject);
  std::shared_ptr<NativeSerializable> mintHostFunction(RuntimeContext& context,
                                                       facebook::jsi::HostFunctionType hostFunction,
                                                       std::string name);
  std::shared_ptr<NativeSerializable> mintArrayBufferView(RuntimeContext& context,
                                                          std::string typeName,
                                                          std::vector<uint8_t> bufferBytes,
                                                          size_t byteOffset,
                                                          size_t length);
  std::shared_ptr<NativeSerializable> mintTurboModuleLike(RuntimeContext& context,
                                                          const facebook::jsi::Value& props,
                                                          const facebook::jsi::Value& proto);
  bool scheduleOnRNDirect(RuntimeContext& caller,
                          const facebook::jsi::Value& callee,
                          const facebook::jsi::Value* args,
                          size_t count);
  std::shared_ptr<NativeSerializable> mintRemoteFunction(RuntimeContext& context,
                                                          const facebook::jsi::Function& function,
                                                          const std::string& name);

  // Resolves the payload a JS value refers to, following `__nativeHandle` for a
  // plain-object reference (Synchronizables are re-decorated by the JS layer).
  std::shared_ptr<NativeSerializable> resolveReference(RuntimeContext& context,
                                                      const facebook::jsi::Value& value);
  // The numeric value of `value`, following a serializable reference when the
  // value is one (a cloned property is always a reference).
  double numericOf(RuntimeContext& context, const facebook::jsi::Value& value);
  // Decodes one immutable frame inside `context` (used where the caller has a
  // payload but not a JS value).
  facebook::jsi::Value decodePayloadFor(RuntimeContext& context,
                                        const reanimated_core::Frame& frame,
                                        bool& ok);

  // --- scheduling -----------------------------------------------------------

  bool scheduleOnUI(RuntimeContext& caller,
                    const facebook::jsi::Value& workletsArray,
                    const facebook::jsi::Value& argumentsArray);
  facebook::jsi::Value runOnUISync(RuntimeContext& caller,
                                    const facebook::jsi::Value& worklet);
  bool scheduleOnRn(RuntimeContext& caller,
                    const facebook::jsi::Value& callee,
                    const facebook::jsi::Value& arguments);
  facebook::jsi::Value runOnRnSync(RuntimeContext& caller,
                                   const facebook::jsi::Value& callee,
                                   const facebook::jsi::Value& arguments);
  bool scheduleOnRuntime(RuntimeContext& caller,
                         uint32_t runtimeId,
                         const facebook::jsi::Value& worklet,
                         const facebook::jsi::Value& args = facebook::jsi::Value::undefined());
  facebook::jsi::Value runOnRuntimeSync(
      RuntimeContext& caller,
      uint32_t runtimeId,
      const facebook::jsi::Value& worklet,
      const facebook::jsi::Value& args = facebook::jsi::Value::undefined());

  // --- runtimes -------------------------------------------------------------

  uint32_t createWorkerRuntime(RuntimeContext& caller,
                               const std::string& name,
                               const facebook::jsi::Value& initializer,
                               bool enableEventLoop,
                               bool enableLocking,
                               bool abortable,
                               bool enableNetworking = true);
  bool abortWorkerRuntime(uint32_t runtimeId);
  void releaseWorkerRuntime(uint32_t runtimeId);
  [[nodiscard]] bool isRuntimeAlive(uint32_t runtimeId) const;
  facebook::jsi::Value uiRuntimeHolder(RuntimeContext& context);
  facebook::jsi::Value uiSchedulerHolder(RuntimeContext& context);

  // --- flags, diagnostics, unpackers ---------------------------------------

  [[nodiscard]] bool staticFlag(const std::string& name) const;
  [[nodiscard]] bool dynamicFlag(const std::string& name) const;
  void setDynamicFlag(const std::string& name, bool value);
  [[nodiscard]] bool toggleSlowAnimations();
  [[nodiscard]] std::string currentThreadId() const;
  void reportFatalError(RuntimeContext& context,
                        const std::string& message,
                        const std::string& stack,
                        const std::string& name);
  void storeUnpackerCode(const std::vector<std::pair<std::string, std::string>>& sources);
  void storeUnpackerBytecode(size_t valueBytes,
                             size_t synchronizableBytes,
                             size_t customBytes,
                             size_t shareableHostBytes,
                             size_t shareableGuestBytes,
                             size_t remoteFunctionBytes);

  // --- JS-thread drain (called from JNI on the JS thread) -------------------

  void drainJsQueue();
  [[nodiscard]] bool drainMainQueue();
  void withUiRuntime(void (*fn)(facebook::jsi::Runtime&, void*), void* ctx);
  void setUiPaused(bool paused);
  [[nodiscard]] bool isUiPaused() const noexcept;

  // Invoked by a worker thread once its runtime exists and is owned.
  void prepareWorkerRuntimeFromRuntime(facebook::jsi::Runtime& runtime,
                                       const std::shared_ptr<NativeSerializable>& initializer);
  // The context that belongs to a live runtime pointer, or nullptr.
  RuntimeContext* contextOfRuntime(facebook::jsi::Runtime& runtime) noexcept;

  // Calls a payload (a worklet, or a function owned by another runtime) inside
  // `context` with the arguments decoded from `argumentsFrame`.
  facebook::jsi::Value callSerializable(RuntimeContext& context,
                                        const std::shared_ptr<NativeSerializable>& callee,
                                        const std::shared_ptr<const reanimated_core::Frame>& argumentsFrame);
  // Encodes a JS argument list into one immutable Frame.
  std::shared_ptr<const reanimated_core::Frame> encodeArgs(RuntimeContext& context,
                                                           const facebook::jsi::Value* args,
                                                           size_t count);
  // Calls a remote function on the runtime that owns it (fire and forget).
  void dispatchRemoteCall(uint32_t ownerRuntimeId,
                          uint32_t remoteId,
                          std::shared_ptr<const reanimated_core::Frame> argumentsFrame,
                          std::shared_ptr<NativeSerializable> keepAlive = nullptr);

  // Queues a runtime-global callback (frame, microtask, job) on the runtime that
  // owns it. Used by the globals this engine installs.
  bool postScheduled(uint32_t runtimeId,
                     TaskSlot slot,
                     std::function<void(facebook::jsi::Runtime&)> callback);

 private:
  // Installs the globals every Worklet Runtime needs (`_WORKLET`,
  // `__RUNTIME_KIND`, `__WORKLETS_BUNDLE_MODE__`, `requestAnimationFrame`,
  // `queueMicrotask`, `performance`, `console`, the module proxy).
  void installRuntimeGlobals(RuntimeContext& context,
                             bool isUiRuntime,
                             bool enableEventLoop = true,
                             bool enableNetworking = true);
  void installFrameGlobals(RuntimeContext& context);
  void installConsoleGlobals(RuntimeContext& context);
  void installNetworkingGlobals(RuntimeContext& context);
  void installProxyObject(RuntimeContext& context);
  // Evaluates the worklet's code once per runtime and caches the function
  // (prepareJavaScript + evaluatePreparedJavaScript, never evaluateJavaScript).
  facebook::jsi::Function compiledWorklet(RuntimeContext& context, const NativeSerializable& worklet);
  // Invokes a worklet payload inside `context` with a decoded closure.
  facebook::jsi::Value invokeWorklet(RuntimeContext& context,
                                     const NativeSerializable& worklet,
                                     const facebook::jsi::Value* args,
                                     size_t count);
  // Decodes the argument array payload, or an empty array when absent.
  facebook::jsi::Value decodeArguments(RuntimeContext& context,
                                       const std::shared_ptr<const reanimated_core::Frame>& frame,
                                       bool& ok);
  // Encodes a call's result for the caller runtime, or nullptr for a throw.
  std::shared_ptr<const reanimated_core::Frame> encodeResult(RuntimeContext& context,
                                                             const facebook::jsi::Value& value,
                                                             bool& ok);
  // Schedules `job` on the runtime with `runtimeId`; false when it does not exist.
  bool postToRuntime(uint32_t runtimeId, std::function<void(facebook::jsi::Runtime&)> job);
  // The narrow entry point of the JS queue: encode here, decode and call there.
  bool scheduleRnJob(RnJob job);
  void runRnJob(RnJob& job);
  // Materializes a Shareable/Synchronizable object, with its accessors.
  facebook::jsi::Value materializeShareable(RuntimeContext& context,
                                            const std::shared_ptr<NativeSerializable>& serializable);
  facebook::jsi::Value materializeSynchronizable(RuntimeContext& context,
                                                 const std::shared_ptr<NativeSerializable>& serializable);
  facebook::jsi::Value materializeWorkletFunction(RuntimeContext& context,
                                                  const std::shared_ptr<NativeSerializable>& serializable);
  facebook::jsi::Value materializeRemoteFunction(RuntimeContext& context,
                                                 const std::shared_ptr<NativeSerializable>& serializable);
  facebook::jsi::Value materializeOpaque(RuntimeContext& context,
                                         const std::shared_ptr<NativeSerializable>& serializable);
  facebook::jsi::Value materializeHostObject(RuntimeContext& context,
                                             const std::shared_ptr<NativeSerializable>& serializable);
  facebook::jsi::Value materializeHostFunction(RuntimeContext& context,
                                               const std::shared_ptr<NativeSerializable>& serializable);
  facebook::jsi::Value materializeArrayBufferView(RuntimeContext& context,
                                                  const std::shared_ptr<NativeSerializable>& serializable);
  facebook::jsi::Value materializeTurboModuleLike(RuntimeContext& context,
                                                  const std::shared_ptr<NativeSerializable>& serializable);
  facebook::jsi::Value materializeCustom(RuntimeContext& context,
                                         const std::shared_ptr<NativeSerializable>& serializable);
  facebook::jsi::Value materializeBigInt(RuntimeContext& context,
                                         const std::shared_ptr<NativeSerializable>& serializable);

  // --- state ---------------------------------------------------------------

  std::mutex lifecycleMu_;
  bool bundleModeEnabled_{false};
  std::shared_ptr<const facebook::jsi::Buffer> bundleBuffer_;
  bool devMode_{true};
  bool installed_{false};

  RuntimeContext rn_;  // JS thread only
  std::shared_ptr<UiRuntimeHost> ui_;
  std::vector<std::shared_ptr<WorkerEntry>> workers_;  // guarded by workersMu_
  mutable std::mutex workersMu_;
  uint32_t nextWorkerRuntimeId_{kFirstWorkerRuntimeId};

  SerializableTable serializables_;
  RemoteFunctionTable remoteFunctions_;
  reanimated_core::WorkletRegistry workletRegistry_;

  // The JS queue: jobs produced by another runtime, drained on the JS thread.
  std::mutex rnQueueMu_;
  std::vector<RnJob> rnQueue_;
  std::atomic<bool> rnDrainScheduled_{false};
  std::mutex rnDirectSyncMu_;
  std::atomic<uint32_t> rnBlockedInWorkerId_{0};

  // Cross-runtime wait graph (the platform counterpart of the core's wait-for
  // graph): a wait that would close a cycle is refused instead of hanging.
  mutable std::mutex waitGraphMu_;
  std::thread::id rnThreadId_{};
  std::thread::id uiThreadId_{};
  std::thread::id rnWaitsUi_{};
  std::thread::id uiWaitsRn_{};
  bool beginWaitForUi();
  void endWaitForUi();
  bool beginWaitForRn();
  void endWaitForRn();

  // Feature flags.
  bool staticFlags_[kStaticFlagCount]{false, true, true};
  bool dynamicExampleFlag_{false};
  bool slowAnimations_{false};

  // Custom serializables registered via registerCustomSerializable.
  struct CustomSerializableEntry {
    std::shared_ptr<NativeSerializable> determine;
    std::shared_ptr<NativeSerializable> pack;
    std::shared_ptr<NativeSerializable> unpack;
  };
  std::mutex customUnpackersMu_;
  std::unordered_map<uint32_t, CustomSerializableEntry> customUnpackers_;

  // Unpacker sources handed over by the JS layer (Bundle Mode / non-bundle).
  std::mutex unpackersMu_;
  std::vector<std::pair<std::string, std::string>> unpackerSources_;
  size_t unpackerBytecodeBytes_{0};

  // Counters for the diagnostic surface.
  std::atomic<uint64_t> scheduledJobs_{0};
  std::atomic<uint64_t> failedJobs_{0};
  std::atomic<uint64_t> refusals_{0};

  WorkletsCodec codec_{*this};
  friend class WorkletsProxy;

  // SENTINEL
};

}  // namespace rnw
