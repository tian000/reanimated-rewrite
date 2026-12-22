#pragma once

// jsi::Value <-> immutable native Frame bridge (P2, P3, P4, P5).
//
// Header-only and JSI-aware on purpose: the `reanimated_core` static library
// stays free of <jsi/jsi.h>, so the desktop DST runner and every non-JSI target
// keep compiling without Hermes headers. Only JSI-capable targets include this.
//
// Values stay as direct immutable C++ `FrameValue` trees (no binary wire
// encoding or arena byte-packing), while preserving:
//   * bounded depth, node count, container count, string/blob size, and cycle detection;
//   * native reference HostObjects reporting external memory pressure to Hermes (P2);
//   * a bounded per-runtime PropNameID LRU cache returning PropNameID by value;
//   * an encode-once shared-graph cache (`FrameStore`) handing back the same
//     `std::shared_ptr<const Frame>` on resend (0 B extra allocation).

#include <jsi/jsi.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "reanimated_core/Assert.h"
#include "reanimated_core/CoreLimits.h"
#include "reanimated_core/Frame/Frame.h"
#include "reanimated_core/Frame/FrameLimits.h"
#include "reanimated_core/Frame/FrameStore.h"
#include "reanimated_core/ThreadSafety.h"

namespace reanimated_core {

// What a bridge HostObject stands for. Never renumber: gates report these.
enum class BridgeRefKind : uint8_t {
  WorkletClosure = 0,
  RemoteFunction = 1,
  Handle = 2,
  ExternalMemory = 3,
};

inline constexpr uint8_t kBridgeRefKindCount = 4;

[[nodiscard]] inline const char* bridgeRefKindName(BridgeRefKind kind) noexcept {
  switch (kind) {
    case BridgeRefKind::WorkletClosure:
      return "WorkletClosure";
    case BridgeRefKind::RemoteFunction:
      return "RemoteFunction";
    case BridgeRefKind::Handle:
      return "Handle";
    case BridgeRefKind::ExternalMemory:
      return "ExternalMemory";
  }
  RW_UNREACHABLE();
}

// Base of every native reference HostObject.
class BridgeRefHostObject : public facebook::jsi::HostObject {
 public:
  ~BridgeRefHostObject() override = default;

  [[nodiscard]] virtual BridgeRefKind refKind() const noexcept = 0;
  [[nodiscard]] virtual size_t retainedBytes() const noexcept = 0;
};

class WorkletClosureRef final : public BridgeRefHostObject {
 public:
  WorkletClosureRef(uint64_t workletHash, uint64_t scopeId) noexcept
      : workletHash_(workletHash), scopeId_(scopeId) {
    RW_ASSERT(workletHash_ != 0);
  }

  [[nodiscard]] BridgeRefKind refKind() const noexcept override {
    return BridgeRefKind::WorkletClosure;
  }
  [[nodiscard]] size_t retainedBytes() const noexcept override { return 0; }
  [[nodiscard]] uint64_t workletHash() const noexcept { return workletHash_; }
  [[nodiscard]] uint64_t scopeId() const noexcept { return scopeId_; }

 private:
  uint64_t workletHash_{0};
  uint64_t scopeId_{0};
};

class RemoteFunctionRef final : public BridgeRefHostObject {
 public:
  RemoteFunctionRef(uint64_t remoteId, uint32_t flags) noexcept
      : remoteId_(remoteId), flags_(flags) {
    RW_ASSERT(remoteId_ != 0);
  }

  [[nodiscard]] BridgeRefKind refKind() const noexcept override {
    return BridgeRefKind::RemoteFunction;
  }
  [[nodiscard]] size_t retainedBytes() const noexcept override { return 0; }
  [[nodiscard]] uint64_t remoteId() const noexcept { return remoteId_; }
  [[nodiscard]] uint32_t flags() const noexcept { return flags_; }

 private:
  uint64_t remoteId_{0};
  uint32_t flags_{0};
};

class HandleRef final : public BridgeRefHostObject {
 public:
  HandleRef(uint32_t slot, uint32_t generation, uint8_t handleKind) noexcept
      : slot_(slot), generation_(generation), handleKind_(handleKind) {}

  [[nodiscard]] BridgeRefKind refKind() const noexcept override { return BridgeRefKind::Handle; }
  [[nodiscard]] size_t retainedBytes() const noexcept override { return 0; }
  [[nodiscard]] uint32_t slot() const noexcept { return slot_; }
  [[nodiscard]] uint32_t generation() const noexcept { return generation_; }
  [[nodiscard]] uint8_t handleKind() const noexcept { return handleKind_; }

 private:
  uint32_t slot_{0};
  uint32_t generation_{0};
  uint8_t handleKind_{0};
};

class ExternalMemoryRef final : public BridgeRefHostObject {
 public:
  explicit ExternalMemoryRef(size_t retainedBytes) noexcept : bytes_(retainedBytes) {
    liveInstances_.fetch_add(1, std::memory_order_acq_rel);
  }
  ~ExternalMemoryRef() override {
    liveInstances_.fetch_sub(1, std::memory_order_acq_rel);
  }

  [[nodiscard]] static uint64_t liveInstances() noexcept {
    return liveInstances_.load(std::memory_order_acquire);
  }

  [[nodiscard]] BridgeRefKind refKind() const noexcept override {
    return BridgeRefKind::ExternalMemory;
  }
  [[nodiscard]] size_t retainedBytes() const noexcept override {
    return bytes_.load(std::memory_order_acquire);
  }
  void setRetainedBytes(size_t bytes) noexcept {
    bytes_.store(bytes, std::memory_order_release);
  }

 private:
  std::atomic<size_t> bytes_{0};
  static inline std::atomic<uint64_t> liveInstances_{0};
};

class FrameByteBuffer final : public facebook::jsi::MutableBuffer {
 public:
  explicit FrameByteBuffer(const std::vector<uint8_t>& bytes) : bytes_(bytes) {}
  explicit FrameByteBuffer(std::string_view bytes)
      : bytes_(reinterpret_cast<const uint8_t*>(bytes.data()),
               reinterpret_cast<const uint8_t*>(bytes.data()) + bytes.size()) {}
  ~FrameByteBuffer() override = default;

  FrameByteBuffer(const FrameByteBuffer&) = delete;
  FrameByteBuffer& operator=(const FrameByteBuffer&) = delete;

  [[nodiscard]] size_t size() const override { return bytes_.size(); }
  [[nodiscard]] uint8_t* data() override { return bytes_.data(); }

 private:
  std::vector<uint8_t> bytes_;
};

[[nodiscard]] inline const char* typedArrayKindName(FrameTypedArrayKind kind) noexcept {
  switch (kind) {
    case FrameTypedArrayKind::Int8:
      return "Int8Array";
    case FrameTypedArrayKind::Uint8:
      return "Uint8Array";
    case FrameTypedArrayKind::Uint8Clamped:
      return "Uint8ClampedArray";
    case FrameTypedArrayKind::Int16:
      return "Int16Array";
    case FrameTypedArrayKind::Uint16:
      return "Uint16Array";
    case FrameTypedArrayKind::Int32:
      return "Int32Array";
    case FrameTypedArrayKind::Uint32:
      return "Uint32Array";
    case FrameTypedArrayKind::Float32:
      return "Float32Array";
    case FrameTypedArrayKind::Float64:
      return "Float64Array";
    case FrameTypedArrayKind::DataView:
      return "DataView";
  }
  RW_UNREACHABLE();
}

[[nodiscard]] inline bool typedArrayKindFromName(std::string_view name,
                                                 FrameTypedArrayKind& out) noexcept {
  if (name == "Int8Array") {
    out = FrameTypedArrayKind::Int8;
  } else if (name == "Uint8Array") {
    out = FrameTypedArrayKind::Uint8;
  } else if (name == "Uint8ClampedArray") {
    out = FrameTypedArrayKind::Uint8Clamped;
  } else if (name == "Int16Array") {
    out = FrameTypedArrayKind::Int16;
  } else if (name == "Uint16Array") {
    out = FrameTypedArrayKind::Uint16;
  } else if (name == "Int32Array") {
    out = FrameTypedArrayKind::Int32;
  } else if (name == "Uint32Array") {
    out = FrameTypedArrayKind::Uint32;
  } else if (name == "Float32Array") {
    out = FrameTypedArrayKind::Float32;
  } else if (name == "Float64Array") {
    out = FrameTypedArrayKind::Float64;
  } else if (name == "DataView") {
    out = FrameTypedArrayKind::DataView;
  } else {
    return false;
  }
  return true;
}

// Per-runtime JSI <-> immutable native Frame bridge. Call `reset()` before the
// runtime is destroyed (P4).
class JsiFrameBridge {
 public:
  explicit JsiFrameBridge(uint32_t propNameCacheEntries = kPropNameCacheMaxEntries,
                          uint32_t sharedGraphEntries = kSharedGraphCacheMaxEntries)
      : maxPropEntries_(propNameCacheEntries == 0 ? kPropNameCacheMaxEntries
                                                  : propNameCacheEntries),
        sharedStore_(sharedGraphEntries == 0 ? kSharedGraphCacheMaxEntries : sharedGraphEntries,
                     kSharedGraphCacheMaxBytes) {
    RW_ASSERT(maxPropEntries_ > 0);
    RW_ASSERT(maxPropEntries_ <= kPropNameCacheMaxEntries);
    propEntries_.resize(maxPropEntries_);
    propFreeSlots_.reserve(maxPropEntries_);
    for (uint32_t slot = maxPropEntries_; slot > 0; --slot) {
      propFreeSlots_.push_back(slot - 1);
    }
  }

  JsiFrameBridge(const JsiFrameBridge&) = delete;
  JsiFrameBridge& operator=(const JsiFrameBridge&) = delete;
  ~JsiFrameBridge() = default;

  std::optional<Frame> encode(facebook::jsi::Runtime& runtime,
                              const facebook::jsi::Value& value) {
    assertNoCoreLockHeldForJsi();
    EncodeBudget budget;
    std::optional<FrameValue> root = encodeValue(runtime, value, budget, 0);
    if (!root.has_value()) {
      encodesRejected_ += 1;
      return std::nullopt;
    }
    std::optional<Frame> frame = Frame::create(std::move(*root));
    if (!frame.has_value()) {
      encodesRejected_ += 1;
      return std::nullopt;
    }
    RW_ASSERT(FrameValidator::validate(*frame) == FrameStatus::Ok);
    encodes_ += 1;
    return frame;
  }

  std::optional<facebook::jsi::Value> decode(facebook::jsi::Runtime& runtime, const Frame& frame) {
    assertNoCoreLockHeldForJsi();
    if (frame.empty()) {
      decodesRejected_ += 1;
      return std::nullopt;
    }
    std::optional<facebook::jsi::Value> value = decodeValue(runtime, frame.root(), 0);
    if (!value.has_value()) {
      decodesRejected_ += 1;
      return std::nullopt;
    }
    decodes_ += 1;
    return value;
  }

  std::shared_ptr<const Frame> encodeShared(facebook::jsi::Runtime& runtime, uint64_t graphKey,
                                            const facebook::jsi::Value& value) {
    assertNoCoreLockHeldForJsi();
    if (graphKey == 0) {
      sharedRejected_ += 1;
      return nullptr;
    }
    return sharedStore_.getOrEncode(graphKey, [this, &runtime, &value]() {
      std::optional<Frame> encoded = encode(runtime, value);
      if (!encoded.has_value()) {
        return std::shared_ptr<const Frame>();
      }
      return std::make_shared<const Frame>(std::move(*encoded));
    });
  }

  facebook::jsi::PropNameID propNameId(facebook::jsi::Runtime& runtime, std::string_view name) {
    assertNoCoreLockHeldForJsi();
    const auto found = propIndex_.find(name);
    if (found != propIndex_.end()) {
      propHits_ += 1;
      const uint32_t slot = found->second;
      RW_ASSERT(slot < propEntries_.size());
      PropEntry& entry = propEntries_[slot];
      RW_ASSERT(entry.id.has_value());
      unlinkProp(slot);
      linkPropFront(slot);
      return facebook::jsi::PropNameID(runtime, *entry.id);
    }
    propMisses_ += 1;
    while (propLive_ >= maxPropEntries_ && propTail_ != kKeySlotNone) {
      evictPropLru();
    }
    uint32_t slot = kKeySlotNone;
    if (!propFreeSlots_.empty()) {
      slot = propFreeSlots_.back();
      propFreeSlots_.pop_back();
    }
    if (slot == kKeySlotNone) {
      propRejected_ += 1;
      return facebook::jsi::PropNameID::forUtf8(runtime, std::string(name));
    }
    RW_ASSERT(slot < maxPropEntries_);
    PropEntry& entry = propEntries_[slot];
    entry.name.assign(name);
    entry.id.emplace(facebook::jsi::PropNameID::forUtf8(runtime, std::string(name)));
    entry.prev = kKeySlotNone;
    entry.next = kKeySlotNone;
    linkPropFront(slot);
    propIndex_.emplace(entry.name, slot);
    propLive_ += 1;
    return facebook::jsi::PropNameID(runtime, *entry.id);
  }

  void reset() noexcept {
    assertNoCoreLockHeldForJsi();
    for (PropEntry& entry : propEntries_) {
      entry.id.reset();
      entry.name.clear();
      entry.prev = kKeySlotNone;
      entry.next = kKeySlotNone;
    }
    propIndex_.clear();
    propFreeSlots_.clear();
    for (uint32_t slot = maxPropEntries_; slot > 0; --slot) {
      propFreeSlots_.push_back(slot - 1);
    }
    propHead_ = kKeySlotNone;
    propTail_ = kKeySlotNone;
    propLive_ = 0;
    sharedStore_.clear();
  }

  [[nodiscard]] uint64_t encodes() const noexcept { return encodes_; }
  [[nodiscard]] uint64_t decodes() const noexcept { return decodes_; }
  [[nodiscard]] uint64_t encodesRejected() const noexcept { return encodesRejected_; }
  [[nodiscard]] uint64_t decodesRejected() const noexcept { return decodesRejected_; }
  [[nodiscard]] uint64_t propNameHits() const noexcept { return propHits_; }
  [[nodiscard]] uint64_t propNameMisses() const noexcept { return propMisses_; }
  [[nodiscard]] uint64_t propNameEvictions() const noexcept { return propEvictions_; }
  [[nodiscard]] uint32_t propNameEntries() const noexcept { return propLive_; }
  [[nodiscard]] uint64_t skippedSymbolKeys() const noexcept { return skippedSymbolKeys_; }
  [[nodiscard]] uint64_t sharedGraphHits() const noexcept { return sharedStore_.hits(); }
  [[nodiscard]] uint64_t sharedGraphMisses() const noexcept { return sharedStore_.misses(); }
  [[nodiscard]] uint64_t sharedGraphEncodes() const noexcept { return sharedStore_.encodes(); }
  [[nodiscard]] uint64_t sharedGraphRejected() const noexcept { return sharedRejected_; }
  [[nodiscard]] const FrameStore& sharedStore() const noexcept { return sharedStore_; }

 private:
  struct PropEntry {
    std::optional<facebook::jsi::PropNameID> id;
    std::string name;
    uint32_t prev{kKeySlotNone};
    uint32_t next{kKeySlotNone};
  };

  struct EncodeBudget {
    uint32_t nodes{0};
    uint32_t containers{0};
    std::vector<uint64_t> activeIdentities;

    bool enterNode(uint32_t depth) noexcept {
      if (depth > kFrameMaxDepth || nodes >= kFrameMaxNodes) {
        return false;
      }
      nodes += 1;
      return true;
    }

    bool enterContainer(uint64_t identity) {
      if (containers >= kFrameMaxNodes) {
        return false;
      }
      if (identity != 0) {
        for (uint64_t active : activeIdentities) {
          if (active == identity) {
            return false;
          }
        }
        activeIdentities.push_back(identity);
      }
      containers += 1;
      return true;
    }

    void leaveContainer(uint64_t identity) noexcept {
      if (identity != 0 && !activeIdentities.empty()) {
        activeIdentities.pop_back();
      }
    }
  };

  void linkPropFront(uint32_t slot) {
    PropEntry& entry = propEntries_[slot];
    entry.prev = kKeySlotNone;
    entry.next = propHead_;
    if (propHead_ != kKeySlotNone) {
      propEntries_[propHead_].prev = slot;
    }
    propHead_ = slot;
    if (propTail_ == kKeySlotNone) {
      propTail_ = slot;
    }
  }

  void unlinkProp(uint32_t slot) {
    PropEntry& entry = propEntries_[slot];
    if (entry.prev != kKeySlotNone) {
      propEntries_[entry.prev].next = entry.next;
    } else {
      propHead_ = entry.next;
    }
    if (entry.next != kKeySlotNone) {
      propEntries_[entry.next].prev = entry.prev;
    } else {
      propTail_ = entry.prev;
    }
    entry.prev = kKeySlotNone;
    entry.next = kKeySlotNone;
  }

  void evictPropLru() {
    if (propTail_ == kKeySlotNone) {
      propRejected_ += 1;
      return;
    }
    const uint32_t slot = propTail_;
    PropEntry& entry = propEntries_[slot];
    (void)propIndex_.erase(entry.name);
    unlinkProp(slot);
    entry.id.reset();
    entry.name.clear();
    propFreeSlots_.push_back(slot);
    RW_ASSERT(propLive_ > 0);
    propLive_ -= 1;
    propEvictions_ += 1;
  }

  [[nodiscard]] static uint64_t objectIdentity(facebook::jsi::Runtime& runtime,
                                               const facebook::jsi::Object& object) {
    if (object.isHostObject(runtime)) {
      const std::shared_ptr<facebook::jsi::HostObject> host = object.getHostObject(runtime);
      return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(host.get()));
    }
    if (object.isArrayBuffer(runtime)) {
      const facebook::jsi::ArrayBuffer buffer = object.getArrayBuffer(runtime);
      return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(buffer.data(runtime)));
    }
    if (object.isTypedArray(runtime)) {
      facebook::jsi::TypedArray typed = object.asTypedArray(runtime);
      const facebook::jsi::ArrayBuffer buffer = typed.buffer(runtime);
      return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(buffer.data(runtime))) +
             static_cast<uint64_t>(typed.byteOffset(runtime));
    }
    return 0;
  }

  [[nodiscard]] static bool isInstanceOf(facebook::jsi::Runtime& runtime,
                                         const facebook::jsi::Object& object,
                                         const char* constructorName) {
    const facebook::jsi::Value constructorValue =
        runtime.global().getProperty(runtime, constructorName);
    if (!constructorValue.isObject()) {
      return false;
    }
    facebook::jsi::Function constructor = constructorValue.asObject(runtime).asFunction(runtime);
    return object.instanceOf(runtime, constructor);
  }

  [[nodiscard]] static std::string propertyAsString(facebook::jsi::Runtime& runtime,
                                                    const facebook::jsi::Object& object,
                                                    const char* name) {
    const facebook::jsi::Value value = object.getProperty(runtime, name);
    if (!value.isString()) {
      return std::string();
    }
    return value.asString(runtime).utf8(runtime);
  }

  [[nodiscard]] static facebook::jsi::Array arrayFrom(facebook::jsi::Runtime& runtime,
                                                      const facebook::jsi::Value& value) {
    const facebook::jsi::Function arrayConstructor =
        runtime.global().getPropertyAsFunction(runtime, "Array");
    const facebook::jsi::Function from = arrayConstructor.getPropertyAsFunction(runtime, "from");
    const facebook::jsi::Value result = from.call(runtime, value);
    RW_ASSERT(result.isObject());
    return result.asObject(runtime).asArray(runtime);
  }

  [[nodiscard]] static facebook::jsi::Object createBridgeObject(
      facebook::jsi::Runtime& runtime, std::shared_ptr<BridgeRefHostObject> host) {
    RW_ASSERT(host != nullptr);
    const size_t retainedBytes = host->retainedBytes();
    facebook::jsi::Object object = runtime.createObject(std::move(host));
    object.setExternalMemoryPressure(runtime, retainedBytes);
    return object;
  }

  [[nodiscard]] static bool isPlainObjectPrototype(facebook::jsi::Runtime& runtime,
                                                   const facebook::jsi::Object& object) {
    const facebook::jsi::Value objectVal = runtime.global().getProperty(runtime, "Object");
    if (!objectVal.isObject()) {
      return true;
    }
    const facebook::jsi::Object objectCtor = objectVal.asObject(runtime);
    const facebook::jsi::Value getProtoVal = objectCtor.getProperty(runtime, "getPrototypeOf");
    if (!getProtoVal.isObject() || !getProtoVal.asObject(runtime).isFunction(runtime)) {
      return true;
    }
    const facebook::jsi::Value proto =
        getProtoVal.asObject(runtime).asFunction(runtime).call(
            runtime, facebook::jsi::Value(runtime, object));
    if (proto.isNull()) {
      return true;
    }
    const facebook::jsi::Value objProto = objectCtor.getProperty(runtime, "prototype");
    return facebook::jsi::Value::strictEquals(runtime, proto, objProto);
  }

  std::optional<FrameValue> encodeValue(facebook::jsi::Runtime& runtime,
                                        const facebook::jsi::Value& value, EncodeBudget& budget,
                                        uint32_t depth) {
    if (!budget.enterNode(depth)) {
      return std::nullopt;
    }
    if (value.isUndefined()) {
      return FrameValue::makeUndefined();
    }
    if (value.isNull()) {
      return FrameValue::makeNull();
    }
    if (value.isBool()) {
      return FrameValue::makeBool(value.getBool());
    }
    if (value.isNumber()) {
      return FrameValue::makeNumber(value.getNumber());
    }
    if (value.isString()) {
      std::string utf8 = value.getString(runtime).utf8(runtime);
      if (utf8.size() > kFrameMaxStringBytes) {
        return std::nullopt;
      }
      return FrameValue::makeString(std::move(utf8));
    }
    if (value.isObject()) {
      return encodeObject(runtime, value.getObject(runtime), budget, depth);
    }
    return std::nullopt;
  }

  std::optional<FrameValue> encodeObject(facebook::jsi::Runtime& runtime,
                                         const facebook::jsi::Object& object, EncodeBudget& budget,
                                         uint32_t depth) {
    if (object.isFunction(runtime)) {
      return std::nullopt;
    }
    if (object.isHostObject(runtime)) {
      const std::shared_ptr<facebook::jsi::HostObject> host = object.getHostObject(runtime);
      const auto* bridgeRef = dynamic_cast<const BridgeRefHostObject*>(host.get());
      if (bridgeRef == nullptr) {
        return std::nullopt;
      }
      switch (bridgeRef->refKind()) {
        case BridgeRefKind::WorkletClosure: {
          const auto* ref = static_cast<const WorkletClosureRef*>(bridgeRef);
          return FrameValue::makeWorkletClosureRef(ref->workletHash(), ref->scopeId());
        }
        case BridgeRefKind::RemoteFunction: {
          const auto* ref = static_cast<const RemoteFunctionRef*>(bridgeRef);
          return FrameValue::makeRemoteFunctionRef(ref->remoteId(), ref->flags());
        }
        case BridgeRefKind::Handle: {
          const auto* ref = static_cast<const HandleRef*>(bridgeRef);
          return FrameValue::makeHandleRef(ref->slot(), ref->generation(), ref->handleKind());
        }
        case BridgeRefKind::ExternalMemory:
          return std::nullopt;
      }
      RW_UNREACHABLE();
    }
    if (object.isArrayBuffer(runtime)) {
      const facebook::jsi::ArrayBuffer buffer = object.getArrayBuffer(runtime);
      const size_t size = buffer.size(runtime);
      if (size > kFrameMaxBlobBytes) {
        return std::nullopt;
      }
      const uint8_t* ptr = buffer.data(runtime);
      return FrameValue::makeArrayBuffer(std::vector<uint8_t>(ptr, ptr + size));
    }
    if (object.isTypedArray(runtime)) {
      const facebook::jsi::Value ctorVal = object.getProperty(runtime, "constructor");
      if (!ctorVal.isObject()) {
        return std::nullopt;
      }
      const std::string name = propertyAsString(runtime, ctorVal.asObject(runtime), "name");
      FrameTypedArrayKind kind = FrameTypedArrayKind::Uint8;
      if (!typedArrayKindFromName(name, kind)) {
        return std::nullopt;
      }
      facebook::jsi::TypedArray typed = object.asTypedArray(runtime);
      const facebook::jsi::ArrayBuffer buffer = typed.buffer(runtime);
      const size_t offset = typed.byteOffset(runtime);
      const size_t len = typed.byteLength(runtime);
      if (len > kFrameMaxBlobBytes || offset + len > buffer.size(runtime)) {
        return std::nullopt;
      }
      const uint8_t* ptr = buffer.data(runtime) + offset;
      return FrameValue::makeTypedArray(kind, std::vector<uint8_t>(ptr, ptr + len));
    }
    const uint64_t identity = objectIdentity(runtime, object);
    if (object.isArray(runtime)) {
      if (!budget.enterContainer(identity)) {
        return std::nullopt;
      }
      const facebook::jsi::Array array = object.getArray(runtime);
      const size_t count = array.size(runtime);
      std::vector<FrameValue> items;
      items.reserve(count);
      for (size_t i = 0; i < count; ++i) {
        std::optional<FrameValue> item =
            encodeValue(runtime, array.getValueAtIndex(runtime, i), budget, depth + 1);
        if (!item.has_value()) {
          budget.leaveContainer(identity);
          return std::nullopt;
        }
        items.push_back(std::move(*item));
      }
      budget.leaveContainer(identity);
      return FrameValue::makeArray(std::move(items));
    }
    if (isInstanceOf(runtime, object, "RegExp")) {
      return FrameValue::makeRegExp(propertyAsString(runtime, object, "source"),
                                    propertyAsString(runtime, object, "flags"));
    }
    if (isInstanceOf(runtime, object, "Error")) {
      return FrameValue::makeError(propertyAsString(runtime, object, "name"),
                                   propertyAsString(runtime, object, "message"),
                                   propertyAsString(runtime, object, "stack"));
    }
    if (isInstanceOf(runtime, object, "Map")) {
      if (!budget.enterContainer(identity)) {
        return std::nullopt;
      }
      const facebook::jsi::Array entries = arrayFrom(runtime, facebook::jsi::Value(runtime, object));
      const size_t count = entries.size(runtime);
      std::vector<FrameValue::MapEntry> out;
      out.reserve(count);
      for (size_t i = 0; i < count; ++i) {
        const facebook::jsi::Array pair =
            entries.getValueAtIndex(runtime, i).asObject(runtime).asArray(runtime);
        std::optional<FrameValue> k =
            encodeValue(runtime, pair.getValueAtIndex(runtime, 0), budget, depth + 1);
        std::optional<FrameValue> v =
            encodeValue(runtime, pair.getValueAtIndex(runtime, 1), budget, depth + 1);
        if (!k.has_value() || !v.has_value()) {
          budget.leaveContainer(identity);
          return std::nullopt;
        }
        out.push_back(FrameValue::MapEntry{std::move(*k), std::move(*v)});
      }
      budget.leaveContainer(identity);
      return FrameValue::makeMap(std::move(out));
    }
    if (isInstanceOf(runtime, object, "Set")) {
      if (!budget.enterContainer(identity)) {
        return std::nullopt;
      }
      const facebook::jsi::Array items = arrayFrom(runtime, facebook::jsi::Value(runtime, object));
      const size_t count = items.size(runtime);
      std::vector<FrameValue> out;
      out.reserve(count);
      for (size_t i = 0; i < count; ++i) {
        std::optional<FrameValue> item =
            encodeValue(runtime, items.getValueAtIndex(runtime, i), budget, depth + 1);
        if (!item.has_value()) {
          budget.leaveContainer(identity);
          return std::nullopt;
        }
        out.push_back(std::move(*item));
      }
      budget.leaveContainer(identity);
      return FrameValue::makeSet(std::move(out));
    }
    if (!isPlainObjectPrototype(runtime, object)) {
      return std::nullopt;
    }
    if (!budget.enterContainer(identity)) {
      return std::nullopt;
    }
    const facebook::jsi::Array names = object.getPropertyNames(runtime);
    const size_t count = names.size(runtime);
    std::vector<FrameValue::Property> props;
    props.reserve(count);
    for (size_t i = 0; i < count; ++i) {
      const facebook::jsi::Value nameVal = names.getValueAtIndex(runtime, i);
      if (!nameVal.isString()) {
        skippedSymbolKeys_ += 1;
        continue;
      }
      std::string key = nameVal.getString(runtime).utf8(runtime);
      if (key.size() > kFrameMaxStringBytes || key == "__remoteFunction" ||
          key == "__serializableRef" || key == "_isReanimatedSharedValue" ||
          key == "__workletHash") {
        budget.leaveContainer(identity);
        return std::nullopt;
      }
      const facebook::jsi::PropNameID propId = propNameId(runtime, key);
      std::optional<FrameValue> val =
          encodeValue(runtime, object.getProperty(runtime, propId), budget, depth + 1);
      if (!val.has_value()) {
        budget.leaveContainer(identity);
        return std::nullopt;
      }
      props.push_back(FrameValue::Property{std::move(key), std::move(*val)});
    }
    budget.leaveContainer(identity);
    return FrameValue::makeObject(std::move(props));
  }

  std::optional<facebook::jsi::Value> decodeValue(facebook::jsi::Runtime& runtime,
                                                  const FrameValue& value, uint32_t depth) {
    if (depth > kFrameMaxDepth) {
      return std::nullopt;
    }
    switch (value.tag) {
      case FrameTag::Undefined:
        return facebook::jsi::Value::undefined();
      case FrameTag::Null:
        return facebook::jsi::Value::null();
      case FrameTag::True:
        return facebook::jsi::Value(true);
      case FrameTag::False:
        return facebook::jsi::Value(false);
      case FrameTag::Number:
        return facebook::jsi::Value(std::get<double>(value.payload));
      case FrameTag::String:
        return facebook::jsi::Value(
            facebook::jsi::String::createFromUtf8(runtime, std::get<std::string>(value.payload)));
      case FrameTag::Array: {
        const auto& items = std::get<std::shared_ptr<const FrameArrayData>>(value.payload)->items;
        facebook::jsi::Array array(runtime, items.size());
        for (size_t i = 0; i < items.size(); ++i) {
          std::optional<facebook::jsi::Value> item = decodeValue(runtime, items[i], depth + 1);
          if (!item.has_value()) {
            return std::nullopt;
          }
          array.setValueAtIndex(runtime, i, *item);
        }
        return facebook::jsi::Value(std::move(array));
      }
      case FrameTag::Object: {
        const auto& props = std::get<std::shared_ptr<const FrameObjectData>>(value.payload)->props;
        facebook::jsi::Object object(runtime);
        for (const FrameValue::Property& prop : props) {
          std::optional<facebook::jsi::Value> val = decodeValue(runtime, prop.value, depth + 1);
          if (!val.has_value()) {
            return std::nullopt;
          }
          object.setProperty(runtime, propNameId(runtime, prop.key), *val);
        }
        return facebook::jsi::Value(std::move(object));
      }
      case FrameTag::ArrayBuffer: {
        const auto& bytes = std::get<std::vector<uint8_t>>(value.payload);
        auto buffer = std::make_shared<FrameByteBuffer>(bytes);
        return facebook::jsi::Value(facebook::jsi::ArrayBuffer(runtime, std::move(buffer)));
      }
      case FrameTag::TypedArray: {
        const auto& typed = std::get<FrameValue::TypedArray>(value.payload);
        auto buffer = std::make_shared<FrameByteBuffer>(typed.bytes);
        facebook::jsi::ArrayBuffer ab(runtime, std::move(buffer));
        const facebook::jsi::Function ctor =
            runtime.global().getPropertyAsFunction(runtime, typedArrayKindName(typed.kind));
        return ctor.callAsConstructor(runtime, std::move(ab));
      }
      case FrameTag::Map: {
        const auto& entries = std::get<std::shared_ptr<const FrameMapData>>(value.payload)->entries;
        const facebook::jsi::Function mapCtor =
            runtime.global().getPropertyAsFunction(runtime, "Map");
        facebook::jsi::Object mapObj = mapCtor.callAsConstructor(runtime).asObject(runtime);
        const facebook::jsi::Function setFn = mapObj.getPropertyAsFunction(runtime, "set");
        for (const FrameValue::MapEntry& entry : entries) {
          std::optional<facebook::jsi::Value> k = decodeValue(runtime, entry.key, depth + 1);
          std::optional<facebook::jsi::Value> v = decodeValue(runtime, entry.value, depth + 1);
          if (!k.has_value() || !v.has_value()) {
            return std::nullopt;
          }
          (void)setFn.callWithThis(runtime, mapObj, *k, *v);
        }
        return facebook::jsi::Value(std::move(mapObj));
      }
      case FrameTag::Set: {
        const auto& items = std::get<std::shared_ptr<const FrameArrayData>>(value.payload)->items;
        const facebook::jsi::Function setCtor =
            runtime.global().getPropertyAsFunction(runtime, "Set");
        facebook::jsi::Object setObj = setCtor.callAsConstructor(runtime).asObject(runtime);
        const facebook::jsi::Function addFn = setObj.getPropertyAsFunction(runtime, "add");
        for (const FrameValue& item : items) {
          std::optional<facebook::jsi::Value> v = decodeValue(runtime, item, depth + 1);
          if (!v.has_value()) {
            return std::nullopt;
          }
          (void)addFn.callWithThis(runtime, setObj, *v);
        }
        return facebook::jsi::Value(std::move(setObj));
      }
      case FrameTag::RegExp: {
        const auto& rx = std::get<FrameValue::RegExp>(value.payload);
        const facebook::jsi::Function rxCtor =
            runtime.global().getPropertyAsFunction(runtime, "RegExp");
        return rxCtor.callAsConstructor(
            runtime, facebook::jsi::String::createFromUtf8(runtime, rx.pattern),
            facebook::jsi::String::createFromUtf8(runtime, rx.flags));
      }
      case FrameTag::Error: {
        const auto& err = std::get<FrameValue::Error>(value.payload);
        const facebook::jsi::Function errCtor =
            runtime.global().getPropertyAsFunction(runtime, "Error");
        facebook::jsi::Object errObj =
            errCtor
                .callAsConstructor(runtime,
                                   facebook::jsi::String::createFromUtf8(runtime, err.message))
                .asObject(runtime);
        if (!err.name.empty()) {
          errObj.setProperty(runtime, "name",
                             facebook::jsi::String::createFromUtf8(runtime, err.name));
        }
        if (!err.stack.empty()) {
          errObj.setProperty(runtime, "stack",
                             facebook::jsi::String::createFromUtf8(runtime, err.stack));
        }
        return facebook::jsi::Value(std::move(errObj));
      }
      case FrameTag::WorkletClosureRef: {
        const auto& ref = std::get<FrameValue::WorkletClosureRef>(value.payload);
        return facebook::jsi::Value(createBridgeObject(
            runtime, std::make_shared<WorkletClosureRef>(ref.workletHash, ref.scopeId)));
      }
      case FrameTag::RemoteFunctionRef: {
        const auto& ref = std::get<FrameValue::RemoteFunctionRef>(value.payload);
        return facebook::jsi::Value(createBridgeObject(
            runtime, std::make_shared<RemoteFunctionRef>(ref.remoteId, ref.flags)));
      }
      case FrameTag::HandleRef: {
        const auto& ref = std::get<FrameValue::HandleRef>(value.payload);
        return facebook::jsi::Value(createBridgeObject(
            runtime, std::make_shared<HandleRef>(ref.slot, ref.generation, ref.handleKind)));
      }
    }
    RW_UNREACHABLE();
  }

  uint32_t maxPropEntries_{kPropNameCacheMaxEntries};
  std::vector<PropEntry> propEntries_;
  std::map<std::string, uint32_t, std::less<>> propIndex_;
  std::vector<uint32_t> propFreeSlots_;
  uint32_t propHead_{kKeySlotNone};
  uint32_t propTail_{kKeySlotNone};
  uint32_t propLive_{0};
  FrameStore sharedStore_;

  uint64_t encodes_{0};
  uint64_t decodes_{0};
  uint64_t encodesRejected_{0};
  uint64_t decodesRejected_{0};
  uint64_t propHits_{0};
  uint64_t propMisses_{0};
  uint64_t propEvictions_{0};
  uint64_t propRejected_{0};
  uint64_t skippedSymbolKeys_{0};
  uint64_t sharedRejected_{0};
};

}  // namespace reanimated_core
