#pragma once

// Direct jsi::Value <-> immutable native FrameValue codec for the Android bridge
// (P2, P3, P4, P5).
//
// Encoding performs a single bounded walk from jsi::Value directly into an
// immutable `reanimated_core::Frame` (`FrameValue` tree), with no binary wire
// serialization and no double-pass fallback. Decoding performs a single bounded
// walk from `const FrameValue&` directly into `jsi::Value`, materializing
// `HandleRef` nodes through `CodecHost`.
//
// Threading: every function here must be called while the caller owns the
// runtime (GuardedRuntime::Access) and asserts that no core lock is held (P5).

#include <jsi/jsi.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "WorkletsCommon.h"
#include "WorkletsSerializable.h"
#include "reanimated_core/Assert.h"
#include "reanimated_core/Frame/Frame.h"
#include "reanimated_core/Frame/JsiFrameBridge.h"
#include "reanimated_core/StateMachines/RuntimeLifecycleMachine.h"

namespace rnw {

inline constexpr const char* kNativeHandleProperty = "__nativeHandle";
inline constexpr const char* kSerializableRefProperty = "__serializableRef";

struct RuntimeContext {
  uint32_t runtimeId{0};
  reanimated_core::sm::RuntimeKind kind{reanimated_core::sm::RuntimeKind::UI};
  facebook::jsi::Runtime* runtime{nullptr};
  reanimated_core::JsiFrameBridge bridge{kPropNameCacheEntries};
  std::unordered_map<uint64_t, facebook::jsi::Object> workletFunctions;
  std::unordered_map<uint64_t, std::shared_ptr<facebook::jsi::WeakObject>> unpackedCache;
  std::unordered_map<uint64_t, std::shared_ptr<facebook::jsi::Function>> asyncCallbacks;
  std::vector<uint64_t> materializingWorklets;
  uint64_t nextAsyncCallbackId{1};
  uint64_t workletCompiles{0};
  uint64_t workletInvocations{0};
  uint64_t encodeFallbacks{0};
  std::atomic<uint64_t> rootTaskId{1};
  std::atomic<double> frameTimestampMs{0.0};

  [[nodiscard]] bool valid() const noexcept { return runtime != nullptr; }

  void reset() {
    if (runtime == nullptr) {
      return;
    }
    workletFunctions.clear();
    unpackedCache.clear();
    asyncCallbacks.clear();
    materializingWorklets.clear();
    bridge.reset();
    runtime = nullptr;
  }
};

class CodecHost {
 public:
  virtual ~CodecHost() = default;

  virtual std::shared_ptr<NativeSerializable> lookupSerializable(uint32_t slot,
                                                                 uint32_t generation) = 0;

  virtual facebook::jsi::Value materializeSerializable(
      RuntimeContext& context, const std::shared_ptr<NativeSerializable>& serializable) = 0;

  virtual std::shared_ptr<NativeSerializable> serializableForFunction(
      RuntimeContext& context, const facebook::jsi::Function& function,
      const std::string& name) = 0;
  virtual std::shared_ptr<NativeSerializable> serializableForRemotePlaceholder(
      uint32_t ownerRuntimeId, uint32_t remoteId) = 0;

  virtual std::shared_ptr<NativeSerializable> serializableForBigInt(
      RuntimeContext& context, const facebook::jsi::Value& value) = 0;

  virtual std::shared_ptr<NativeSerializable> tryEncodeCustomSerializable(
      RuntimeContext& context, const facebook::jsi::Object& object) = 0;

  virtual std::shared_ptr<NativeSerializable> serializableForArrayBufferView(
      RuntimeContext& context, const facebook::jsi::Object& object) = 0;

  virtual std::shared_ptr<NativeSerializable> serializableForHostObject(
      RuntimeContext& context, std::shared_ptr<facebook::jsi::HostObject> hostObject) = 0;
};

class WorkletsCodec {
 public:
  explicit WorkletsCodec(CodecHost& host) noexcept : host_(host) {}

  WorkletsCodec(const WorkletsCodec&) = delete;
  WorkletsCodec& operator=(const WorkletsCodec&) = delete;

  std::shared_ptr<const reanimated_core::Frame> encode(
      RuntimeContext& context, const facebook::jsi::Value& value,
      std::vector<std::pair<uint32_t, uint32_t>>* outRefs = nullptr);

  facebook::jsi::Value decode(RuntimeContext& context, const reanimated_core::Frame& frame,
                              bool& ok);

  static std::shared_ptr<const reanimated_core::Frame> encodeString(const std::string& text);
  static std::shared_ptr<const reanimated_core::Frame> encodeNumber(double value);
  static std::shared_ptr<const reanimated_core::Frame> encodeBoolean(bool value);
  static std::shared_ptr<const reanimated_core::Frame> encodeUndefined();
  static std::shared_ptr<const reanimated_core::Frame> encodeNull();

  static bool readString(const reanimated_core::Frame& frame, std::string& out);

 private:
  struct EncodeBudget {
    uint32_t nodes{0};
    std::vector<uint64_t> activeIdentities;

    bool enterNode(uint32_t depth) noexcept {
      if (depth > reanimated_core::kFrameMaxDepth || nodes >= reanimated_core::kFrameMaxNodes) {
        return false;
      }
      nodes += 1;
      return true;
    }

    bool enterContainer(uint64_t identity) {
      if (identity != 0) {
        for (uint64_t active : activeIdentities) {
          if (active == identity) {
            return false;
          }
        }
        activeIdentities.push_back(identity);
      }
      return true;
    }

    void leaveContainer(uint64_t identity) noexcept {
      if (identity != 0 && !activeIdentities.empty()) {
        activeIdentities.pop_back();
      }
    }
  };

  std::optional<reanimated_core::FrameValue> encodeValue(RuntimeContext& context,
                                                         const facebook::jsi::Value& value,
                                                         EncodeBudget& budget, uint32_t depth);
  std::optional<reanimated_core::FrameValue> encodeObject(RuntimeContext& context,
                                                          const facebook::jsi::Object& object,
                                                          EncodeBudget& budget, uint32_t depth);
  std::optional<reanimated_core::FrameValue> encodeReference(RuntimeContext& context,
                                                             const facebook::jsi::Object& object);
  std::optional<reanimated_core::FrameValue> encodeArray(RuntimeContext& context,
                                                         const facebook::jsi::Object& object,
                                                         EncodeBudget& budget, uint32_t depth);
  std::optional<reanimated_core::FrameValue> encodeTypedArray(RuntimeContext& context,
                                                              const facebook::jsi::Object& object);
  std::optional<reanimated_core::FrameValue> encodeMap(RuntimeContext& context,
                                                       const facebook::jsi::Object& object,
                                                       EncodeBudget& budget, uint32_t depth);
  std::optional<reanimated_core::FrameValue> encodeSet(RuntimeContext& context,
                                                       const facebook::jsi::Object& object,
                                                       EncodeBudget& budget, uint32_t depth);
  std::optional<reanimated_core::FrameValue> encodePlainObject(RuntimeContext& context,
                                                               const facebook::jsi::Object& object,
                                                               EncodeBudget& budget,
                                                               uint32_t depth);

  facebook::jsi::Value decodeValue(RuntimeContext& context,
                                   const reanimated_core::FrameValue& value, uint32_t depth,
                                   bool& ok);

  CodecHost& host_;
};

}  // namespace rnw
