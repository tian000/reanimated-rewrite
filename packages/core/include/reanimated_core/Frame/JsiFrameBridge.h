#pragma once

// jsi::Value <-> immutable Frame bridge (P2, P3, P4, P5).
//
// Header-only and JSI-aware on purpose: the `reanimated_core` static library
// stays free of <jsi/jsi.h>, so the desktop DST runner and every non-JSI target
// keep compiling without Hermes headers. Only JSI-capable targets include this.
//
// What lives here:
//   * encode/decode between jsi::Value and the immutable Frame codec;
//   * native reference HostObjects (worklet closure refs, remote function refs,
//     handle refs, external-memory payloads) that report their retained bytes to
//     Hermes through setExternalMemoryPressure (P2), so native payloads are
//     reclaimed under memory pressure without a manual gc();
//   * a bounded, per-runtime PropNameID cache that returns PropNameID *by value*
//     (never a reference into a map that can rehash);
//   * an encode-once shared-graph cache (FrameStore) so resending a captured
//     worklet graph hands back the same immutable Frame instead of rebuilding it
//     (gate desktop/resend-shared-graph).
//
// Threading: every cache here belongs to the runtime owner. The bridge must only
// be entered while the caller already owns the guarded runtime
// (JsiGuardedRuntime::Access or StableApi::runOnUIRuntime), and it asserts that no
// core lock is held on entry. The only internally locked structure is FrameStore,
// and it never holds its lock across an encoder that may touch JSI (P5).

#include <jsi/jsi.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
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

// A worklet closure reference: the compiled code lives in the WorkletRegistry; a
// Frame only carries the identity.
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

// A remote function reference (a function owned by another runtime).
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

// A generation-checked core handle (mapper, shared value, host object ...).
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

// A native payload whose bytes are not on the JS heap (a decoded blob, a shader,
// a captured buffer). Reporting its bytes through setExternalMemoryPressure is
// what makes Hermes reclaim it under pressure without the app calling gc()
// (gate desktop/external-memory-pressure, P2).
class ExternalMemoryRef final : public BridgeRefHostObject {
 public:
  explicit ExternalMemoryRef(size_t retainedBytes) noexcept : bytes_(retainedBytes) {
    liveInstances_.fetch_add(1, std::memory_order_acq_rel);
  }
  ~ExternalMemoryRef() override {
    liveInstances_.fetch_sub(1, std::memory_order_acq_rel);
  }

  // Process-wide count of live native payloads. Gates use it to prove the native
  // memory was actually released, not merely unreported (P2, P4).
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

// MutableBuffer that owns a copy of a Frame's blob payload, so a decoded
// ArrayBuffer/TypedArray never aliases the immutable frame storage.
class FrameByteBuffer final : public facebook::jsi::MutableBuffer {
 public:
  explicit FrameByteBuffer(std::string_view bytes) : bytes_(bytes) {}
  ~FrameByteBuffer() override = default;

  FrameByteBuffer(const FrameByteBuffer&) = delete;
  FrameByteBuffer& operator=(const FrameByteBuffer&) = delete;

  [[nodiscard]] size_t size() const override { return bytes_.size(); }
  [[nodiscard]] uint8_t* data() override { return reinterpret_cast<uint8_t*>(bytes_.data()); }

 private:
  std::string bytes_;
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

// The bridge itself: one instance per runtime owner. Call `reset()` before the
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

  // Encodes one value into an immutable Frame. Returns nullopt (and counts the
  // rejection) for values a Frame cannot represent: symbols, bigints, and plain
  // JS functions. Nothing is silently dropped.
  std::optional<Frame> encode(facebook::jsi::Runtime& runtime,
                              const facebook::jsi::Value& value) {
    assertNoCoreLockHeldForJsi();
    // One reusable staging buffer per bridge: encoding appends into one
    // contiguous arena instead of allocating per node (or per frame).
    writer_.reset();
    if (!encodeValue(runtime, value, writer_, 0)) {
      encodesRejected_ += 1;
      return std::nullopt;
    }
    std::optional<Frame> frame = writer_.finish();
    if (!frame.has_value()) {
      encodesRejected_ += 1;
      return std::nullopt;
    }
    // Paired assertion: what we emit must pass decode-side validation.
    RW_ASSERT(FrameValidator::validate(*frame) == FrameStatus::Ok);
    encodes_ += 1;
    return frame;
  }

  // Decodes a Frame into a fresh value in `runtime`.
  std::optional<facebook::jsi::Value> decode(facebook::jsi::Runtime& runtime, const Frame& frame) {
    assertNoCoreLockHeldForJsi();
    FrameReader reader(frame);
    std::optional<facebook::jsi::Value> value = decodeValue(runtime, reader, 0);
    if (!value.has_value() || !reader.atEnd() || reader.depth() != 0) {
      decodesRejected_ += 1;
      return std::nullopt;
    }
    decodes_ += 1;
    return value;
  }

  // Encode once, resend forever: the same immutable Frame comes back for the
  // same native graph key (gate desktop/resend-shared-graph).
  std::shared_ptr<const Frame> encodeShared(facebook::jsi::Runtime& runtime, uint64_t graphKey,
                                            const facebook::jsi::Value& value) {
    assertNoCoreLockHeldForJsi();
    if (graphKey == 0) {
      sharedRejected_ += 1;
      return nullptr;
    }
    return sharedStore_.getOrEncode(graphKey, [this, &runtime, &value]() {
      // No FrameStore lock is held here: encoding may touch JSI (P5).
      std::optional<Frame> encoded = encode(runtime, value);
      if (!encoded.has_value()) {
        return std::shared_ptr<const Frame>();
      }
      return std::make_shared<const Frame>(std::move(*encoded));
    });
  }

  // Bounded PropNameID cache; returns by value (a clone), never a reference.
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
      // Unbounded caching is never allowed: create an uncached PropNameID.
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

  // Per-runtime caches MUST be cleared while the runtime is still alive (P4):
  // destroys every cached PropNameID and drops every cached shared graph.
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

  // HostObjects and byte buffers have a stable native identity, which is what
  // cycle detection and the shared graph cache key on.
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
      const size_t offset = typed.byteOffset(runtime);
      return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(buffer.data(runtime))) +
             static_cast<uint64_t>(offset);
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

  [[nodiscard]] static facebook::jsi::Function globalFunction(facebook::jsi::Runtime& runtime,
                                                              const char* name) {
    return runtime.global().getPropertyAsFunction(runtime, name);
  }

  // P2/P4: every native reference handle tells Hermes how many native bytes it
  // retains, so the payload is reclaimed under memory pressure without gc().
  [[nodiscard]] static facebook::jsi::Object createBridgeObject(
      facebook::jsi::Runtime& runtime, std::shared_ptr<BridgeRefHostObject> host) {
    RW_ASSERT(host != nullptr);
    const size_t retainedBytes = host->retainedBytes();
    facebook::jsi::Object object = runtime.createObject(std::move(host));
    object.setExternalMemoryPressure(runtime, retainedBytes);
    return object;
  }

  bool encodeValue(facebook::jsi::Runtime& runtime, const facebook::jsi::Value& value,
                   FrameWriter& writer, uint32_t depth);
  bool encodeObject(facebook::jsi::Runtime& runtime, const facebook::jsi::Object& object,
                    FrameWriter& writer, uint32_t depth);
  bool encodeArray(facebook::jsi::Runtime& runtime, const facebook::jsi::Object& object,
                   uint64_t identity, FrameWriter& writer, uint32_t depth);
  bool encodeTypedArray(facebook::jsi::Runtime& runtime, const facebook::jsi::Object& object,
                        uint64_t identity, FrameWriter& writer);
  bool encodeMap(facebook::jsi::Runtime& runtime, const facebook::jsi::Object& object,
                 uint64_t identity, FrameWriter& writer, uint32_t depth);
  bool encodeSet(facebook::jsi::Runtime& runtime, const facebook::jsi::Object& object,
                 uint64_t identity, FrameWriter& writer, uint32_t depth);
  bool encodePlainObject(facebook::jsi::Runtime& runtime, const facebook::jsi::Object& object,
                         uint64_t identity, FrameWriter& writer, uint32_t depth);
  bool encodeBridgeRef(const facebook::jsi::HostObject& host, FrameWriter& writer);

  std::optional<facebook::jsi::Value> decodeValue(facebook::jsi::Runtime& runtime,
                                                  FrameReader& reader, uint32_t depth);
  std::optional<facebook::jsi::Value> decodeArray(facebook::jsi::Runtime& runtime,
                                                  FrameReader& reader, uint32_t depth);
  std::optional<facebook::jsi::Value> decodeObject(facebook::jsi::Runtime& runtime,
                                                   FrameReader& reader, uint32_t depth);
  std::optional<facebook::jsi::Value> decodeArrayBuffer(facebook::jsi::Runtime& runtime,
                                                        FrameReader& reader);
  std::optional<facebook::jsi::Value> decodeTypedArray(facebook::jsi::Runtime& runtime,
                                                       FrameReader& reader);
  std::optional<facebook::jsi::Value> decodeMap(facebook::jsi::Runtime& runtime,
                                                FrameReader& reader, uint32_t depth);
  std::optional<facebook::jsi::Value> decodeSet(facebook::jsi::Runtime& runtime,
                                                FrameReader& reader, uint32_t depth);
  std::optional<facebook::jsi::Value> decodeRegExp(facebook::jsi::Runtime& runtime,
                                                   FrameReader& reader);
  std::optional<facebook::jsi::Value> decodeError(facebook::jsi::Runtime& runtime,
                                                  FrameReader& reader);

  FrameWriter writer_;
  uint32_t maxPropEntries_{kPropNameCacheMaxEntries};
  std::vector<PropEntry> propEntries_;
  std::vector<uint32_t> propFreeSlots_;
  std::map<std::string, uint32_t, std::less<>> propIndex_;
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

// --- encode -----------------------------------------------------------------

inline bool JsiFrameBridge::encodeBridgeRef(const facebook::jsi::HostObject& host,
                                            FrameWriter& writer) {
  if (const auto* closure = dynamic_cast<const WorkletClosureRef*>(&host)) {
    return writer.writeWorkletClosureRef(closure->workletHash(), closure->scopeId());
  }
  if (const auto* remote = dynamic_cast<const RemoteFunctionRef*>(&host)) {
    return writer.writeRemoteFunctionRef(remote->remoteId(), remote->flags());
  }
  if (const auto* handle = dynamic_cast<const HandleRef*>(&host)) {
    return writer.writeHandleRef(handle->slot(), handle->generation(), handle->handleKind());
  }
  // ExternalMemoryRef payloads and unknown HostObjects cannot cross a runtime
  // boundary as a Frame: reject loudly instead of silently dropping them.
  return false;
}

inline bool JsiFrameBridge::encodeArray(facebook::jsi::Runtime& runtime,
                                        const facebook::jsi::Object& object, uint64_t identity,
                                        FrameWriter& writer, uint32_t depth) {
  const facebook::jsi::Array array = object.getArray(runtime);
  const size_t count = array.size(runtime);
  if (count > kFrameMaxContainerEntries) {
    return false;
  }
  if (!writer.beginArray(identity, static_cast<uint32_t>(count))) {
    return false;
  }
  for (size_t index = 0; index < count; ++index) {
    if (!encodeValue(runtime, array.getValueAtIndex(runtime, index), writer, depth + 1)) {
      return false;
    }
  }
  return writer.endContainer();
}

inline bool JsiFrameBridge::encodeTypedArray(facebook::jsi::Runtime& runtime,
                                             const facebook::jsi::Object& object, uint64_t identity,
                                             FrameWriter& writer) {
  facebook::jsi::TypedArray typed = object.asTypedArray(runtime);
  const facebook::jsi::Value constructorValue = typed.getProperty(runtime, "constructor");
  if (!constructorValue.isObject()) {
    return false;
  }
  const std::string kindName =
      propertyAsString(runtime, constructorValue.asObject(runtime), "name");
  FrameTypedArrayKind kind = FrameTypedArrayKind::Uint8;
  if (!typedArrayKindFromName(kindName, kind)) {
    return false;
  }
  const facebook::jsi::ArrayBuffer buffer = typed.buffer(runtime);
  const size_t offset = typed.byteOffset(runtime);
  const size_t byteLength = typed.byteLength(runtime);
  const uint8_t* base = buffer.data(runtime);
  if (byteLength != 0 && base == nullptr) {
    return false;
  }
  const auto* start = reinterpret_cast<const char*>(base == nullptr ? base : base + offset);
  return writer.writeTypedArray(kind, identity, std::string_view(start, byteLength));
}

inline bool JsiFrameBridge::encodeMap(facebook::jsi::Runtime& runtime,
                                      const facebook::jsi::Object& object, uint64_t identity,
                                      FrameWriter& writer, uint32_t depth) {
  const facebook::jsi::Value sizeValue = object.getProperty(runtime, "size");
  if (!sizeValue.isNumber()) {
    return false;
  }
  const double entryCount = sizeValue.asNumber();
  if (entryCount < 0.0 || entryCount > static_cast<double>(kFrameMaxContainerEntries)) {
    return false;
  }
  if (!writer.beginMap(identity, static_cast<uint32_t>(entryCount))) {
    return false;
  }
  const facebook::jsi::Array entries =
      arrayFrom(runtime, facebook::jsi::Value(runtime, object));
  if (entries.size(runtime) != static_cast<size_t>(entryCount)) {
    return false;
  }
  for (size_t index = 0; index < static_cast<size_t>(entryCount); ++index) {
    const facebook::jsi::Value pairValue = entries.getValueAtIndex(runtime, index);
    if (!pairValue.isObject()) {
      return false;
    }
    const facebook::jsi::Array pair = pairValue.asObject(runtime).asArray(runtime);
    if (pair.size(runtime) != 2) {
      return false;
    }
    if (!encodeValue(runtime, pair.getValueAtIndex(runtime, 0), writer, depth + 1) ||
        !encodeValue(runtime, pair.getValueAtIndex(runtime, 1), writer, depth + 1)) {
      return false;
    }
  }
  return writer.endContainer();
}

inline bool JsiFrameBridge::encodeSet(facebook::jsi::Runtime& runtime,
                                      const facebook::jsi::Object& object, uint64_t identity,
                                      FrameWriter& writer, uint32_t depth) {
  const facebook::jsi::Value sizeValue = object.getProperty(runtime, "size");
  if (!sizeValue.isNumber()) {
    return false;
  }
  const double entryCount = sizeValue.asNumber();
  if (entryCount < 0.0 || entryCount > static_cast<double>(kFrameMaxContainerEntries)) {
    return false;
  }
  if (!writer.beginSet(identity, static_cast<uint32_t>(entryCount))) {
    return false;
  }
  const facebook::jsi::Array values = arrayFrom(runtime, facebook::jsi::Value(runtime, object));
  if (values.size(runtime) != static_cast<size_t>(entryCount)) {
    return false;
  }
  for (size_t index = 0; index < static_cast<size_t>(entryCount); ++index) {
    if (!encodeValue(runtime, values.getValueAtIndex(runtime, index), writer, depth + 1)) {
      return false;
    }
  }
  return writer.endContainer();
}

// Plain object: own enumerable property names. Symbol keys have no Frame
// representation and are counted, never silently folded into a string key.
inline bool JsiFrameBridge::encodePlainObject(facebook::jsi::Runtime& runtime,
                                              const facebook::jsi::Object& object,
                                              uint64_t identity, FrameWriter& writer,
                                              uint32_t depth) {
  const facebook::jsi::Array names = object.getPropertyNames(runtime);
  const size_t nameCount = names.size(runtime);
  std::vector<std::string> keys;
  keys.reserve(nameCount < kFrameMaxContainerEntries ? nameCount : kFrameMaxContainerEntries);
  for (size_t index = 0; index < nameCount; ++index) {
    const facebook::jsi::Value name = names.getValueAtIndex(runtime, index);
    if (!name.isString()) {
      skippedSymbolKeys_ += 1;
      continue;
    }
    keys.push_back(name.asString(runtime).utf8(runtime));
    if (keys.size() > kFrameMaxContainerEntries) {
      return false;
    }
  }
  if (!writer.beginObject(identity, static_cast<uint32_t>(keys.size()))) {
    return false;
  }
  for (const std::string& key : keys) {
    if (!writer.writePropertyName(key)) {
      return false;
    }
    if (!encodeValue(runtime, object.getProperty(runtime, key.c_str()), writer, depth + 1)) {
      return false;
    }
  }
  return writer.endContainer();
}

inline bool JsiFrameBridge::encodeObject(facebook::jsi::Runtime& runtime,
                                         const facebook::jsi::Object& object, FrameWriter& writer,
                                         uint32_t depth) {
  if (depth > kFrameMaxDepth) {
    return false;
  }
  const uint64_t identity = objectIdentity(runtime, object);

  if (object.isHostObject(runtime)) {
    const std::shared_ptr<facebook::jsi::HostObject> host = object.getHostObject(runtime);
    if (host == nullptr) {
      return false;
    }
    return encodeBridgeRef(*host, writer);
  }
  if (object.isArray(runtime)) {
    return encodeArray(runtime, object, identity, writer, depth);
  }
  if (object.isTypedArray(runtime)) {
    return encodeTypedArray(runtime, object, identity, writer);
  }
  if (object.isArrayBuffer(runtime)) {
    const facebook::jsi::ArrayBuffer buffer = object.getArrayBuffer(runtime);
    const size_t size = buffer.size(runtime);
    const uint8_t* data = buffer.data(runtime);
    if (size != 0 && data == nullptr) {
      return false;
    }
    return writer.writeArrayBuffer(identity,
                                  std::string_view(reinterpret_cast<const char*>(data), size));
  }
  if (isInstanceOf(runtime, object, "Map")) {
    return encodeMap(runtime, object, identity, writer, depth);
  }
  if (isInstanceOf(runtime, object, "Set")) {
    return encodeSet(runtime, object, identity, writer, depth);
  }
  if (isInstanceOf(runtime, object, "RegExp")) {
    const std::string pattern = propertyAsString(runtime, object, "source");
    const std::string flags = propertyAsString(runtime, object, "flags");
    return writer.writeRegExp(pattern, flags);
  }
  if (isInstanceOf(runtime, object, "Error")) {
    const std::string name = propertyAsString(runtime, object, "name");
    const std::string message = propertyAsString(runtime, object, "message");
    const std::string stack = propertyAsString(runtime, object, "stack");
    return writer.writeError(name, message, stack);
  }
  return encodePlainObject(runtime, object, identity, writer, depth);
}

inline bool JsiFrameBridge::encodeValue(facebook::jsi::Runtime& runtime,
                                        const facebook::jsi::Value& value, FrameWriter& writer,
                                        uint32_t depth) {
  if (depth > kFrameMaxDepth) {
    return false;
  }
  if (value.isUndefined()) {
    return writer.writeUndefined();
  }
  if (value.isNull()) {
    return writer.writeNull();
  }
  if (value.isBool()) {
    return writer.writeBool(value.getBool());
  }
  if (value.isNumber()) {
    return writer.writeNumber(value.getNumber());
  }
  if (value.isString()) {
    return writer.writeString(value.getString(runtime).utf8(runtime));
  }
  if (value.isObject()) {
    return encodeObject(runtime, value.getObject(runtime), writer, depth);
  }
  // Symbols and BigInts are outside the Frame vocabulary: fail, do not coerce.
  return false;
}

// --- decode -----------------------------------------------------------------

inline std::optional<facebook::jsi::Value> JsiFrameBridge::decodeArray(
    facebook::jsi::Runtime& runtime, FrameReader& reader, uint32_t depth) {
  uint32_t count = 0;
  if (!reader.readContainerCount(count)) {
    return std::nullopt;
  }
  facebook::jsi::Array array(runtime, count);
  for (uint32_t index = 0; index < count; ++index) {
    std::optional<facebook::jsi::Value> element = decodeValue(runtime, reader, depth + 1);
    if (!element.has_value()) {
      return std::nullopt;
    }
    array.setValueAtIndex(runtime, index, std::move(*element));
  }
  if (!reader.endContainer()) {
    return std::nullopt;
  }
  return facebook::jsi::Value(std::move(array));
}

inline std::optional<facebook::jsi::Value> JsiFrameBridge::decodeObject(
    facebook::jsi::Runtime& runtime, FrameReader& reader, uint32_t depth) {
  uint32_t count = 0;
  if (!reader.readContainerCount(count)) {
    return std::nullopt;
  }
  facebook::jsi::Object object(runtime);
  for (uint32_t index = 0; index < count; ++index) {
    std::string_view key;
    if (!reader.readPropertyName(key)) {
      return std::nullopt;
    }
    std::optional<facebook::jsi::Value> property = decodeValue(runtime, reader, depth + 1);
    if (!property.has_value()) {
      return std::nullopt;
    }
    object.setProperty(runtime, propNameId(runtime, key), std::move(*property));
  }
  if (!reader.endContainer()) {
    return std::nullopt;
  }
  return facebook::jsi::Value(std::move(object));
}

inline std::optional<facebook::jsi::Value> JsiFrameBridge::decodeArrayBuffer(
    facebook::jsi::Runtime& runtime, FrameReader& reader) {
  std::string_view bytes;
  if (!reader.readBlob(bytes)) {
    return std::nullopt;
  }
  auto storage = std::make_shared<FrameByteBuffer>(bytes);
  facebook::jsi::ArrayBuffer buffer(runtime, std::move(storage));
  // P2: the bytes live in native memory, so report them to Hermes.
  buffer.setExternalMemoryPressure(runtime, bytes.size());
  return facebook::jsi::Value(std::move(buffer));
}

inline std::optional<facebook::jsi::Value> JsiFrameBridge::decodeTypedArray(
    facebook::jsi::Runtime& runtime, FrameReader& reader) {
  FrameTypedArrayKind kind = FrameTypedArrayKind::Uint8;
  std::string_view bytes;
  if (!reader.readTypedArray(kind, bytes)) {
    return std::nullopt;
  }
  auto storage = std::make_shared<FrameByteBuffer>(bytes);
  facebook::jsi::ArrayBuffer buffer(runtime, std::move(storage));
  const facebook::jsi::Function constructor = globalFunction(runtime, typedArrayKindName(kind));
  facebook::jsi::Object typed = constructor.callAsConstructor(runtime, buffer).asObject(runtime);
  typed.setExternalMemoryPressure(runtime, bytes.size());
  return facebook::jsi::Value(std::move(typed));
}

inline std::optional<facebook::jsi::Value> JsiFrameBridge::decodeMap(
    facebook::jsi::Runtime& runtime, FrameReader& reader, uint32_t depth) {
  uint32_t entryCount = 0;
  if (!reader.readContainerCount(entryCount)) {
    return std::nullopt;
  }
  const facebook::jsi::Function constructor = globalFunction(runtime, "Map");
  facebook::jsi::Object map =
      constructor.callAsConstructor(runtime, facebook::jsi::Value::undefined()).asObject(runtime);
  const facebook::jsi::Function set = map.getPropertyAsFunction(runtime, "set");
  for (uint32_t index = 0; index < entryCount; ++index) {
    std::optional<facebook::jsi::Value> key = decodeValue(runtime, reader, depth + 1);
    if (!key.has_value()) {
      return std::nullopt;
    }
    std::optional<facebook::jsi::Value> value = decodeValue(runtime, reader, depth + 1);
    if (!value.has_value()) {
      return std::nullopt;
    }
    (void)set.callWithThis(runtime, map, *key, *value);
  }
  if (!reader.endContainer()) {
    return std::nullopt;
  }
  return facebook::jsi::Value(std::move(map));
}

inline std::optional<facebook::jsi::Value> JsiFrameBridge::decodeSet(
    facebook::jsi::Runtime& runtime, FrameReader& reader, uint32_t depth) {
  uint32_t entryCount = 0;
  if (!reader.readContainerCount(entryCount)) {
    return std::nullopt;
  }
  const facebook::jsi::Function constructor = globalFunction(runtime, "Set");
  facebook::jsi::Object setObject =
      constructor.callAsConstructor(runtime, facebook::jsi::Value::undefined()).asObject(runtime);
  const facebook::jsi::Function add = setObject.getPropertyAsFunction(runtime, "add");
  for (uint32_t index = 0; index < entryCount; ++index) {
    std::optional<facebook::jsi::Value> element = decodeValue(runtime, reader, depth + 1);
    if (!element.has_value()) {
      return std::nullopt;
    }
    (void)add.callWithThis(runtime, setObject, *element);
  }
  if (!reader.endContainer()) {
    return std::nullopt;
  }
  return facebook::jsi::Value(std::move(setObject));
}

inline std::optional<facebook::jsi::Value> JsiFrameBridge::decodeRegExp(
    facebook::jsi::Runtime& runtime, FrameReader& reader) {
  std::string_view pattern;
  std::string_view flags;
  if (!reader.readRegExp(pattern, flags)) {
    return std::nullopt;
  }
  const facebook::jsi::Function constructor = globalFunction(runtime, "RegExp");
  return constructor.callAsConstructor(
      runtime, facebook::jsi::String::createFromUtf8(runtime, std::string(pattern)),
      facebook::jsi::String::createFromUtf8(runtime, std::string(flags)));
}

inline std::optional<facebook::jsi::Value> JsiFrameBridge::decodeError(
    facebook::jsi::Runtime& runtime, FrameReader& reader) {
  std::string_view name;
  std::string_view message;
  std::string_view stack;
  if (!reader.readError(name, message, stack)) {
    return std::nullopt;
  }
  const facebook::jsi::Function constructor = globalFunction(runtime, "Error");
  facebook::jsi::Object error =
      constructor
          .callAsConstructor(
              runtime, facebook::jsi::String::createFromUtf8(runtime, std::string(message)))
          .asObject(runtime);
  if (!name.empty()) {
    error.setProperty(runtime, "name",
                      facebook::jsi::String::createFromUtf8(runtime, std::string(name)));
  }
  if (!stack.empty()) {
    error.setProperty(runtime, "stack",
                      facebook::jsi::String::createFromUtf8(runtime, std::string(stack)));
  }
  return facebook::jsi::Value(std::move(error));
}

inline std::optional<facebook::jsi::Value> JsiFrameBridge::decodeValue(
    facebook::jsi::Runtime& runtime, FrameReader& reader, uint32_t depth) {
  if (depth > kFrameMaxDepth) {
    return std::nullopt;
  }
  FrameTag tag = FrameTag::Undefined;
  if (!reader.next(tag)) {
    return std::nullopt;
  }
  switch (tag) {
    case FrameTag::Undefined:
      return facebook::jsi::Value::undefined();
    case FrameTag::Null:
      return facebook::jsi::Value::null();
    case FrameTag::True:
      return facebook::jsi::Value(true);
    case FrameTag::False:
      return facebook::jsi::Value(false);
    case FrameTag::Number: {
      double number = 0.0;
      if (!reader.readNumber(number)) {
        return std::nullopt;
      }
      return facebook::jsi::Value(number);
    }
    case FrameTag::String: {
      std::string_view text;
      if (!reader.readString(text)) {
        return std::nullopt;
      }
      return facebook::jsi::Value(
          facebook::jsi::String::createFromUtf8(runtime, std::string(text)));
    }
    case FrameTag::Array:
      return decodeArray(runtime, reader, depth);
    case FrameTag::Object:
      return decodeObject(runtime, reader, depth);
    case FrameTag::ArrayBuffer:
      return decodeArrayBuffer(runtime, reader);
    case FrameTag::TypedArray:
      return decodeTypedArray(runtime, reader);
    case FrameTag::Map:
      return decodeMap(runtime, reader, depth);
    case FrameTag::Set:
      return decodeSet(runtime, reader, depth);
    case FrameTag::RegExp:
      return decodeRegExp(runtime, reader);
    case FrameTag::Error:
      return decodeError(runtime, reader);
    case FrameTag::WorkletClosureRef: {
      uint64_t workletHash = 0;
      uint64_t scopeId = 0;
      if (!reader.readWorkletClosureRef(workletHash, scopeId)) {
        return std::nullopt;
      }
      std::shared_ptr<BridgeRefHostObject> host =
          std::make_shared<WorkletClosureRef>(workletHash, scopeId);
      facebook::jsi::Object object = createBridgeObject(runtime, std::move(host));
      return facebook::jsi::Value(std::move(object));
    }
    case FrameTag::RemoteFunctionRef: {
      uint64_t remoteId = 0;
      uint32_t flags = 0;
      if (!reader.readRemoteFunctionRef(remoteId, flags)) {
        return std::nullopt;
      }
      std::shared_ptr<BridgeRefHostObject> host =
          std::make_shared<RemoteFunctionRef>(remoteId, flags);
      facebook::jsi::Object object = createBridgeObject(runtime, std::move(host));
      return facebook::jsi::Value(std::move(object));
    }
    case FrameTag::HandleRef: {
      uint32_t slot = 0;
      uint32_t generation = 0;
      uint8_t handleKind = 0;
      if (!reader.readHandleRef(slot, generation, handleKind)) {
        return std::nullopt;
      }
      std::shared_ptr<BridgeRefHostObject> host =
          std::make_shared<HandleRef>(slot, generation, handleKind);
      facebook::jsi::Object object = createBridgeObject(runtime, std::move(host));
      return facebook::jsi::Value(std::move(object));
    }
  }
  RW_UNREACHABLE();
}

} // namespace reanimated_core
