#pragma once

// The native model of a Worklets serializable (P2, P3, P4).
//
// A serializable is what crosses a runtime boundary in this rewrite. It is
// *not* a JS value: it is one immutable `Frame` (the core's flat codec) plus the
// native payload a Frame cannot carry (a worklet's compiled code, a Shareable
// cell, a Synchronizable cell, the identity of a function owned by another
// runtime).
//
// Two rules shape the model:
//
//  1. **One direction only (P4).** A JS reference HostObject keeps a *handle*
//     (slot + generation) into `SerializableTable`; the table owns the payload.
//     Nothing native keeps a strong `jsi::Object` of the value it stands for:
//     an opaque same-runtime object is held as a `jsi::WeakObject`.
//  2. **Generation-checked handles.** A slot is never reused with the same
//     generation, so a reference that outlived its payload resolves to "gone"
//     instead of to a different value.

#include <jsi/jsi.h>

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "WorkletsCommon.h"
#include "reanimated_core/Assert.h"
#include "reanimated_core/Frame/Frame.h"
#include "reanimated_core/Frame/JsiFrameBridge.h"
#include "reanimated_core/Frame/ShareableCell.h"
#include "reanimated_core/ThreadSafety.h"

namespace rnw {

// The payload a serializable stands for. Never renumber: the value is the
// `handleKind` byte of a Frame HandleRef, so it travels the wire.
enum class SerializableKind : uint8_t {
  Value = 0,           // `payload` is the immutable encoding of the value
  Worklet = 1,         // `code` + `workletHash` + `payload` (its closure)
  RemoteFunction = 2,  // a function owned by `remoteRuntimeId`
  Shareable = 3,       // a reanimated_core::ShareableCell
  Synchronizable = 4,  // a SynchronizableSlot
  Custom = 5,          // a Custom Serializable: `customTypeId` + `payload`
  BigInt = 6,          // `payload` is a Frame String holding the decimal digits
  OpaqueObject = 7,    // a same-runtime object, held weakly
  HostObject = 8,      // a cross-runtime jsi::HostObject (e.g. Nitro BoxedHybridObject)
  HostFunction = 9,    // a cross-runtime jsi::HostFunction
  ArrayBufferView = 10, // TypedArray subrange or DataView with full backing buffer + byteOffset + length
  TurboModuleLike = 11, // own props Frame + prototype jsi::HostObject
};

inline constexpr uint8_t kSerializableKindCount = 12;

[[nodiscard]] const char* serializableKindName(SerializableKind kind) noexcept;

enum class SynchronizableScalarKind : uint8_t {
  Frame = 0,
  Number = 1,
  Bool = 2,
  HostObject = 3,
};

struct SynchronizableValue {
  SynchronizableScalarKind kind{SynchronizableScalarKind::Frame};
  double numberValue{0.0};
  bool boolValue{false};
  std::shared_ptr<const reanimated_core::Frame> frame;
  std::shared_ptr<facebook::jsi::HostObject> hostObject;
};

class NativeSerializable;

// A Synchronizable's value: one immutable frame (or zero-alloc scalar fast
// path for number/bool) plus the dirty flag and the explicit lock the
// published API exposes. Never held across JSI.
class SynchronizableSlot {
 public:
  SynchronizableSlot(std::shared_ptr<const reanimated_core::Frame> initial, bool isFixed);
  ~SynchronizableSlot() = default;

  SynchronizableSlot(const SynchronizableSlot&) = delete;
  SynchronizableSlot& operator=(const SynchronizableSlot&) = delete;

  // Reads the value and consumes the dirty flag (getDirty semantics).
  SynchronizableValue takeDirty();
  // Reads the value without touching the dirty flag (getBlocking semantics).
  SynchronizableValue read();
  // Publishes a new value and marks it dirty. `owner` (optional) keeps any
  // HandleRef childRefs encoded inside `next` alive until overwritten (P4).
  void write(std::shared_ptr<const reanimated_core::Frame> next,
             std::shared_ptr<NativeSerializable> owner = nullptr);
  void writeNumber(double value);
  void writeBool(bool value);
  void writeHostObject(std::shared_ptr<facebook::jsi::HostObject> hostObject);

  // Explicit lock/unlock pair of the published API. Blocks foreign threads
  // until the lock owner unlocks; recursive for the owning thread.
  bool lock();
  void unlock();

  [[nodiscard]] bool isFixed() const noexcept { return isFixed_; }
  [[nodiscard]] uint64_t writes() const;
  [[nodiscard]] uint64_t reads() const;

 private:
  void waitUntilUnlockedLocked(std::unique_lock<std::mutex>& lock);

  mutable std::mutex mu_;
  std::condition_variable cv_;
  SynchronizableScalarKind scalarKind_{SynchronizableScalarKind::Frame};
  double numberValue_{0.0};
  bool boolValue_{false};
  std::shared_ptr<const reanimated_core::Frame> frame_;
  std::shared_ptr<NativeSerializable> frameOwner_;
  std::shared_ptr<facebook::jsi::HostObject> hostObject_;
  bool dirty_{true};
  bool isFixed_{false};
  std::thread::id lockOwner_{};
  uint32_t lockDepth_{0};
  uint64_t writes_{0};
  uint64_t reads_{0};
};

// One serializable payload.
class SerializableTable;

class NativeSerializable {
 public:
  explicit NativeSerializable(SerializableKind kind) noexcept : kind_(kind) {}
  ~NativeSerializable();

  NativeSerializable(const NativeSerializable&) = delete;
  NativeSerializable& operator=(const NativeSerializable&) = delete;

  // Retains child HandleRefs encoded inside `payload_` for the lifetime of this
  // payload, releasing them automatically when this payload is destroyed (P4).
  void adoptChildRefs(std::weak_ptr<void> owner,
                      SerializableTable* table,
                      std::vector<std::pair<uint32_t, uint32_t>> refs);

  [[nodiscard]] SerializableKind kind() const noexcept { return kind_; }

  // Immutable encoding of the value / closure / custom payload / bigint digits.
  [[nodiscard]] const std::shared_ptr<const reanimated_core::Frame>& payload() const noexcept {
    return payload_;
  }
  void setPayload(std::shared_ptr<const reanimated_core::Frame> payload) noexcept {
    payload_ = std::move(payload);
  }

  // Worklet payload.
  void setWorklet(uint64_t workletHash, std::string code) {
    workletHash_ = workletHash;
    usesRecur_ = code.find("_recur") != std::string::npos;
    usesClosure_ = code.find("this.__closure") != std::string::npos;
    code_ = std::move(code);
  }
  [[nodiscard]] uint64_t workletHash() const noexcept { return workletHash_; }
  [[nodiscard]] const std::string& code() const noexcept { return code_; }
  [[nodiscard]] bool usesRecur() const noexcept { return usesRecur_; }
  [[nodiscard]] bool usesClosure() const noexcept { return usesClosure_; }

  // Remote function payload.
  void setRemote(uint32_t runtimeId, uint32_t remoteId, std::string name) {
    remoteRuntimeId_ = runtimeId;
    remoteId_ = remoteId;
    name_ = std::move(name);
  }
  [[nodiscard]] uint32_t remoteRuntimeId() const noexcept { return remoteRuntimeId_; }
  [[nodiscard]] uint32_t remoteId() const noexcept { return remoteId_; }

  // Custom Serializable payload.
  void setOnDestroy(std::function<void()> onDestroy) { onDestroy_ = std::move(onDestroy); }

  void setShouldPersistRemote(bool persist) noexcept { shouldPersistRemote_ = persist; }
  [[nodiscard]] bool shouldPersistRemote() const noexcept { return shouldPersistRemote_; }

  void setCustomTypeId(uint32_t typeId) noexcept { customTypeId_ = typeId; }
  [[nodiscard]] uint32_t customTypeId() const noexcept { return customTypeId_; }

  // The runtime that hosts a Shareable (its owning Worklet Runtime).
  void setHostRuntimeId(uint32_t runtimeId) noexcept { hostRuntimeId_ = runtimeId; }
  [[nodiscard]] uint32_t hostRuntimeId() const noexcept { return hostRuntimeId_; }

  // Shareable / Synchronizable payloads.
  void setShareable(std::shared_ptr<reanimated_core::ShareableCell> cell) {
    shareable_ = std::move(cell);
  }
  [[nodiscard]] const std::shared_ptr<reanimated_core::ShareableCell>& shareable() const noexcept {
    return shareable_;
  }
  void setSynchronizable(std::shared_ptr<SynchronizableSlot> slot) {
    synchronizable_ = std::move(slot);
  }
  [[nodiscard]] const std::shared_ptr<SynchronizableSlot>& synchronizable() const noexcept {
    return synchronizable_;
  }

  // The decorators of a Shareable (absent when the caller passed none).
  void setDecorators(std::shared_ptr<NativeSerializable> host,
                     std::shared_ptr<NativeSerializable> guest) {
    hostDecorator_ = std::move(host);
    guestDecorator_ = std::move(guest);
  }
  [[nodiscard]] const std::shared_ptr<NativeSerializable>& hostDecorator() const noexcept {
    return hostDecorator_;
  }
  [[nodiscard]] const std::shared_ptr<NativeSerializable>& guestDecorator() const noexcept {
    return guestDecorator_;
  }

  // Opaque same-runtime object (weak, P4) and the runtime that owns it.
  void setOpaque(uint32_t runtimeId, std::optional<facebook::jsi::WeakObject> object) {
    opaqueRuntimeId_ = runtimeId;
    opaqueObject_ = std::move(object);
  }
  [[nodiscard]] uint32_t opaqueRuntimeId() const noexcept { return opaqueRuntimeId_; }
  [[nodiscard]] const std::optional<facebook::jsi::WeakObject>& opaqueObject() const noexcept {
    return opaqueObject_;
  }

  // The handle this payload was inserted under. Set once by
  // SerializableTable::add; never changed afterwards, because a payload's handle
  // is what every Frame that carries it encoded.
  void setHandle(uint32_t slot, uint32_t generation) noexcept {
    handleSlot_ = slot;
    handleGeneration_ = generation;
  }
  [[nodiscard]] uint32_t handleSlot() const noexcept { return handleSlot_; }
  [[nodiscard]] uint32_t handleGeneration() const noexcept { return handleGeneration_; }
  [[nodiscard]] bool hasHandle() const noexcept { return handleGeneration_ != 0; }

  // Cross-runtime HostObject / HostFunction / ArrayBufferView payloads.
  void setHostObject(std::shared_ptr<facebook::jsi::HostObject> hostObject) noexcept {
    hostObject_ = std::move(hostObject);
  }
  [[nodiscard]] const std::shared_ptr<facebook::jsi::HostObject>& hostObject() const noexcept {
    return hostObject_;
  }
  void setHostFunction(facebook::jsi::HostFunctionType hostFunction, std::string name) {
    hostFunction_ = std::move(hostFunction);
    name_ = std::move(name);
  }
  [[nodiscard]] const facebook::jsi::HostFunctionType& hostFunction() const noexcept {
    return hostFunction_;
  }
  [[nodiscard]] const std::string& hostFunctionName() const noexcept { return name_; }
  void setArrayBufferView(std::string typeName,
                          std::vector<uint8_t> bufferBytes,
                          size_t byteOffset,
                          size_t length) {
    abvTypeName_ = std::move(typeName);
    abvBytes_ = std::move(bufferBytes);
    abvByteOffset_ = byteOffset;
    abvLength_ = length;
  }
  [[nodiscard]] const std::string& abvTypeName() const noexcept { return abvTypeName_; }
  [[nodiscard]] const std::vector<uint8_t>& abvBytes() const noexcept { return abvBytes_; }
  [[nodiscard]] size_t abvByteOffset() const noexcept { return abvByteOffset_; }
  [[nodiscard]] size_t abvLength() const noexcept { return abvLength_; }

  // Native bytes this payload retains outside the JS heap, reported to Hermes
  // through setExternalMemoryPressure (P2).
  [[nodiscard]] size_t retainedBytes() const noexcept;

 private:
  SerializableKind kind_;
  std::shared_ptr<const reanimated_core::Frame> payload_;
  std::string code_;
  std::string name_;
  std::shared_ptr<reanimated_core::ShareableCell> shareable_;
  std::shared_ptr<SynchronizableSlot> synchronizable_;
  std::shared_ptr<NativeSerializable> hostDecorator_;
  std::shared_ptr<NativeSerializable> guestDecorator_;
  std::optional<facebook::jsi::WeakObject> opaqueObject_;
  std::shared_ptr<facebook::jsi::HostObject> hostObject_;
  facebook::jsi::HostFunctionType hostFunction_;
  std::string abvTypeName_;
  std::vector<uint8_t> abvBytes_;
  size_t abvByteOffset_{0};
  size_t abvLength_{0};
  uint64_t workletHash_{0};
  bool usesRecur_{false};
  bool usesClosure_{false};
  uint32_t remoteRuntimeId_{0};
  uint32_t remoteId_{0};
  bool shouldPersistRemote_{false};
  uint32_t customTypeId_{0};
  uint32_t opaqueRuntimeId_{0};
  uint32_t hostRuntimeId_{0};
  uint32_t handleSlot_{0};
  uint32_t handleGeneration_{0};
  std::weak_ptr<void> childTableOwner_{};
  SerializableTable* childTable_{nullptr};
  std::vector<std::pair<uint32_t, uint32_t>> childRefs_;
  std::function<void()> onDestroy_;
};

// The JS-visible reference: a HostObject that carries the generation-checked
// handle of its payload.
//
// It is a `BridgeRefHostObject`, the core's base for a native reference. The
// core bridge does not know this kind (it only encodes its own closure/remote/
// handle references), so a value graph that contains a reference fails the
// bridge's fast path and is encoded by `WorkletsCodec` instead, which is exactly
// where the reference's (slot, generation, kind) triple is written.
class SerializableTable;

class SerializableRefHostObject final : public reanimated_core::BridgeRefHostObject {
 public:
  SerializableRefHostObject(uint32_t slot,
                            uint32_t generation,
                            SerializableKind kind,
                            size_t retainedBytes,
                            std::weak_ptr<void> owner = {},
                            SerializableTable* table = nullptr)
      : slot_(slot),
        generation_(generation),
        kind_(kind),
        retainedBytes_(retainedBytes),
        owner_(std::move(owner)),
        table_(table) {
    RW_ASSERT(generation_ != 0);
  }

  ~SerializableRefHostObject() override;

  [[nodiscard]] reanimated_core::BridgeRefKind refKind() const noexcept override {
    return reanimated_core::BridgeRefKind::Handle;
  }
  [[nodiscard]] size_t retainedBytes() const noexcept override { return retainedBytes_; }

  [[nodiscard]] uint32_t slot() const noexcept { return slot_; }
  [[nodiscard]] uint32_t generation() const noexcept { return generation_; }
  [[nodiscard]] SerializableKind serializableKind() const noexcept { return kind_; }

  // A reference answers the two probes the JS layer makes on a serializable:
  // `__serializableRef` (is this a reference?) and `__remoteFunction` (does its
  // subtree hold a JavaScript function?).
  facebook::jsi::Value get(facebook::jsi::Runtime& runtime,
                           const facebook::jsi::PropNameID& name) override;
  std::vector<facebook::jsi::PropNameID> getPropertyNames(
      facebook::jsi::Runtime& runtime) override;

 private:
  uint32_t slot_{0};
  uint32_t generation_{0};
  SerializableKind kind_{SerializableKind::Value};
  size_t retainedBytes_{0};
  std::weak_ptr<void> owner_{};
  SerializableTable* table_{nullptr};
};

// Generation-checked table of serializable payloads.
class SerializableTable {
 public:
  explicit SerializableTable(uint32_t bound = kMaxSerializableRefs);
  ~SerializableTable() = default;

  SerializableTable(const SerializableTable&) = delete;
  SerializableTable& operator=(const SerializableTable&) = delete;

  // Inserts a payload and mints its handle. False when the bounded table is full.
  bool add(std::shared_ptr<NativeSerializable> payload,
           uint32_t& slotOut,
           uint32_t& generationOut) RW_EXCLUDES(mu_);

  // Resolves a handle; nullptr when the slot is dead or the generation is stale.
  std::shared_ptr<NativeSerializable> find(uint32_t slot, uint32_t generation) const
      RW_EXCLUDES(mu_);

  void retainRef(uint32_t slot, uint32_t generation) RW_EXCLUDES(mu_);
  void releaseRef(uint32_t slot, uint32_t generation) RW_EXCLUDES(mu_);

  // Drops every payload (runtime teardown, P4).
  void clear() RW_EXCLUDES(mu_);

  [[nodiscard]] uint32_t liveCount() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t staleLookups() const RW_EXCLUDES(mu_);
  [[nodiscard]] uint64_t rejectedOverflow() const RW_EXCLUDES(mu_);

 private:
  struct SlotEntry {
    std::shared_ptr<NativeSerializable> payload;
    uint32_t generation{0};
    uint32_t jsRefs{0};
    bool live{false};
  };

  mutable reanimated_core::RankedMutex mu_{reanimated_core::LockRank::HandleTable};
  std::vector<SlotEntry> slots_;
  std::vector<uint32_t> freeSlots_;
  uint32_t bound_{kMaxSerializableRefs};
  uint32_t live_{0};
  uint32_t nextGeneration_{1};
  mutable uint64_t staleLookups_{0};
  uint64_t rejectedOverflow_{0};
};

// Functions owned by another runtime ("remote functions").
class RemoteFunctionTable {
 public:
  struct Info {
    uint32_t runtimeId{0};
    std::string name;
  };

  RemoteFunctionTable() = default;
  ~RemoteFunctionTable() = default;

  RemoteFunctionTable(const RemoteFunctionTable&) = delete;
  RemoteFunctionTable& operator=(const RemoteFunctionTable&) = delete;

  bool add(uint32_t runtimeId, facebook::jsi::Object object, std::string name,
           uint32_t& idOut) RW_EXCLUDES(mu_);

  bool info(uint32_t id, Info& out) const RW_EXCLUDES(mu_);

  // The callable object; only invoked on the owning runtime's thread and cleared
  // before runtime teardown (P4).
  std::shared_ptr<facebook::jsi::Object> object(uint32_t id) const RW_EXCLUDES(mu_);

  void remove(uint32_t id) RW_EXCLUDES(mu_);
  void clear() RW_EXCLUDES(mu_);
  [[nodiscard]] uint32_t liveCount() const RW_EXCLUDES(mu_);

 private:
  struct Entry {
    std::shared_ptr<facebook::jsi::Object> object;
    Info info;
    bool live{false};
  };

  mutable reanimated_core::RankedMutex mu_{reanimated_core::LockRank::HandleTable};
  std::unordered_map<uint32_t, Entry> entries_;
  uint32_t nextId_{1};
};

}  // namespace rnw
