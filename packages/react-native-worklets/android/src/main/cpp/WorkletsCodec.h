#pragma once

// jsi::Value <-> immutable Frame codec for the Android bridge (P2, P3, P4, P5).
//
// Encoding goes through the core `JsiFrameBridge` first: a value that contains no
// native reference is encoded there, with the bridge's prop-name cache, cycle
// detection and bounds. Only when the bridge rejects a value (because it holds a
// reference, a function or a `Map`/`Set` of references) does this codec walk the
// graph itself and emit HandleRef nodes for references.
//
// Decoding is always this codec's own bounded walk, because a reference must be
// *materialized* into the target runtime (a worklet becomes a callable, a
// Shareable becomes an object with accessors, ...) which the core bridge cannot
// do: it has no access to the native payloads.
//
// Threading: every function here must be called while the caller owns the
// runtime (GuardedRuntime::Access) and asserts that no core lock is held (P5).

#include <jsi/jsi.h>

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>

#include "WorkletsCommon.h"
#include "WorkletsSerializable.h"
#include "reanimated_core/Assert.h"
#include "reanimated_core/Frame/Frame.h"
#include "reanimated_core/Frame/JsiFrameBridge.h"
#include "reanimated_core/StateMachines/RuntimeLifecycleMachine.h"

namespace rnw {

// The property a materialized reference exposes its native handle through, so a
// plain JS object (a Synchronizable, whose accessors the JS layer re-decorates)
// stays identifiable by the native side.
inline constexpr const char* kNativeHandleProperty = "__nativeHandle";

// The property every native reference answers `true` to.
inline constexpr const char* kSerializableRefProperty = "__serializableRef";

// Per-runtime state of the bridge. One instance per live runtime, owned by the
// engine, only touched by whoever currently owns the runtime (P5).
struct RuntimeContext {
  uint32_t runtimeId{0};
  reanimated_core::sm::RuntimeKind kind{reanimated_core::sm::RuntimeKind::UI};
  facebook::jsi::Runtime* runtime{nullptr};
  reanimated_core::JsiFrameBridge bridge{kPropNameCacheEntries};
  // Compiled worklet functions, keyed by worklet hash. Bound by
  // kMaxCachedWorkletsPerRuntime; cleared before the runtime dies (P4).
  std::unordered_map<uint64_t, facebook::jsi::Object> workletFunctions;
  std::unordered_map<uint64_t, std::shared_ptr<facebook::jsi::WeakObject>> unpackedCache;
  std::unordered_map<uint64_t, std::shared_ptr<facebook::jsi::Function>> asyncCallbacks;
  uint64_t nextAsyncCallbackId{1};
  uint64_t workletCompiles{0};
  uint64_t workletInvocations{0};
  uint64_t encodeFallbacks{0};
  std::atomic<uint64_t> rootTaskId{1};
  std::atomic<double> frameTimestampMs{0.0};

  [[nodiscard]] bool valid() const noexcept { return runtime != nullptr; }

  // Drops every cache that holds a jsi handle. Must be called while the runtime
  // is still alive, by the thread that owns it.
  void reset() {
    if (runtime == nullptr) {
      return;
    }
    workletFunctions.clear();
    unpackedCache.clear();
    asyncCallbacks.clear();
    // P4: the per-runtime PropNameID / shared-graph caches are dropped while the
    // runtime is still alive, so no cached handle outlives it.
    bridge.reset();
    runtime = nullptr;
  }
};

// What the codec needs from the engine. Keeps the codec free of scheduling
// policy and the engine free of wire details.
class CodecHost {
 public:
  virtual ~CodecHost() = default;

  // Resolves a HandleRef payload; nullptr for a stale handle.
  virtual std::shared_ptr<NativeSerializable> lookupSerializable(uint32_t slot,
                                                                 uint32_t generation) = 0;

  // Turns a payload into a value of the given runtime.
  virtual facebook::jsi::Value materializeSerializable(
      RuntimeContext& context, const std::shared_ptr<NativeSerializable>& serializable) = 0;

  // Registers (or finds) the payload that stands for this function.
  virtual std::shared_ptr<NativeSerializable> serializableForFunction(
      RuntimeContext& context, const facebook::jsi::Function& function,
      const std::string& name) = 0;
  virtual std::shared_ptr<NativeSerializable> serializableForRemotePlaceholder(
      uint32_t ownerRuntimeId, uint32_t remoteId) = 0;

  // Registers a BigInt payload.
  virtual std::shared_ptr<NativeSerializable> serializableForBigInt(
      RuntimeContext& context, const facebook::jsi::Value& value) = 0;

  // Attempts to match a registered custom serializable on UI/Worker runtimes.
  virtual std::shared_ptr<NativeSerializable> tryEncodeCustomSerializable(
      RuntimeContext& context, const facebook::jsi::Object& object) = 0;

  // Encodes a TypedArray subrange or DataView with full backing buffer metadata.
  virtual std::shared_ptr<NativeSerializable> serializableForArrayBufferView(
      RuntimeContext& context, const facebook::jsi::Object& object) = 0;

  // Preserves a cross-runtime jsi::HostObject (e.g. Nitro BoxedHybridObject).
  virtual std::shared_ptr<NativeSerializable> serializableForHostObject(
      RuntimeContext& context, std::shared_ptr<facebook::jsi::HostObject> hostObject) = 0;
};

class WorkletsCodec {
 public:
  explicit WorkletsCodec(CodecHost& host) noexcept : host_(host) {}

  WorkletsCodec(const WorkletsCodec&) = delete;
  WorkletsCodec& operator=(const WorkletsCodec&) = delete;

  // Encodes one value. Returns nullptr when the value cannot cross a runtime
  // boundary (a symbol, a Proxy that throws, a value beyond the frame bounds).
  // When `outRefs` is non-null, appends every `(slot, generation)` HandleRef
  // written into the Frame so the caller can retain child lifetimes (P4).
  std::shared_ptr<const reanimated_core::Frame> encode(
      RuntimeContext& context,
      const facebook::jsi::Value& value,
      std::vector<std::pair<uint32_t, uint32_t>>* outRefs = nullptr);

  // Decodes one Frame into a value of `context`. Returns `undefined` and clears
  // `ok` when the frame is malformed or a payload is gone.
  facebook::jsi::Value decode(RuntimeContext& context,
                              const reanimated_core::Frame& frame,
                              bool& ok);

  // Scalar payload constructors, used by the createSerializable* factories that
  // already know their value's shape.
  static std::shared_ptr<const reanimated_core::Frame> encodeString(const std::string& text);
  static std::shared_ptr<const reanimated_core::Frame> encodeNumber(double value);
  static std::shared_ptr<const reanimated_core::Frame> encodeBoolean(bool value);
  static std::shared_ptr<const reanimated_core::Frame> encodeUndefined();
  static std::shared_ptr<const reanimated_core::Frame> encodeNull();

  // Reads a string payload back (bigint digits, custom serializable frames).
  static bool readString(const reanimated_core::Frame& frame, std::string& out);

 private:
  bool writeValue(RuntimeContext& context,
                  const facebook::jsi::Value& value,
                  reanimated_core::FrameWriter& writer,
                  uint32_t depth);
  bool writeObject(RuntimeContext& context,
                   const facebook::jsi::Object& object,
                   reanimated_core::FrameWriter& writer,
                   uint32_t depth);
  bool writeReference(RuntimeContext& context,
                      const facebook::jsi::Object& object,
                      reanimated_core::FrameWriter& writer);
  bool writeArray(RuntimeContext& context,
                  const facebook::jsi::Object& object,
                  reanimated_core::FrameWriter& writer,
                  uint32_t depth);
  bool writeTypedArray(RuntimeContext& context,
                       const facebook::jsi::Object& object,
                       reanimated_core::FrameWriter& writer);
  bool writeMap(RuntimeContext& context,
                const facebook::jsi::Object& object,
                reanimated_core::FrameWriter& writer,
                uint32_t depth);
  bool writeSet(RuntimeContext& context,
                const facebook::jsi::Object& object,
                reanimated_core::FrameWriter& writer,
                uint32_t depth);
  bool writePlainObject(RuntimeContext& context,
                        const facebook::jsi::Object& object,
                        reanimated_core::FrameWriter& writer,
                        uint32_t depth);

  facebook::jsi::Value readValue(RuntimeContext& context,
                                 reanimated_core::FrameReader& reader,
                                 uint32_t depth,
                                 bool& ok);
  facebook::jsi::Value readArray(RuntimeContext& context,
                                 reanimated_core::FrameReader& reader,
                                 uint32_t depth,
                                 bool& ok);
  facebook::jsi::Value readObject(RuntimeContext& context,
                                  reanimated_core::FrameReader& reader,
                                  uint32_t depth,
                                  bool& ok);
  facebook::jsi::Value readMap(RuntimeContext& context,
                               reanimated_core::FrameReader& reader,
                               uint32_t depth,
                               bool& ok);
  facebook::jsi::Value readSet(RuntimeContext& context,
                               reanimated_core::FrameReader& reader,
                               uint32_t depth,
                               bool& ok);
  facebook::jsi::Value readArrayBuffer(RuntimeContext& context,
                                       reanimated_core::FrameReader& reader,
                                       bool& ok);
  facebook::jsi::Value readTypedArray(RuntimeContext& context,
                                      reanimated_core::FrameReader& reader,
                                      bool& ok);
  facebook::jsi::Value readRegExp(RuntimeContext& context,
                                  reanimated_core::FrameReader& reader,
                                  bool& ok);
  facebook::jsi::Value readError(RuntimeContext& context,
                                 reanimated_core::FrameReader& reader,
                                 bool& ok);
  facebook::jsi::Value readReference(RuntimeContext& context,
                                     reanimated_core::FrameReader& reader,
                                     bool& ok);

  CodecHost& host_;
};

}  // namespace rnw
