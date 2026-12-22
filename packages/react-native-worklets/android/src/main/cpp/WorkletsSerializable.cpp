#include "WorkletsSerializable.h"

#include <utility>

namespace rnw {

const char* serializableKindName(SerializableKind kind) noexcept {
  switch (kind) {
    case SerializableKind::Value:
      return "Value";
    case SerializableKind::Worklet:
      return "Worklet";
    case SerializableKind::RemoteFunction:
      return "RemoteFunction";
    case SerializableKind::Shareable:
      return "Shareable";
    case SerializableKind::Synchronizable:
      return "Synchronizable";
    case SerializableKind::Custom:
      return "Custom";
    case SerializableKind::BigInt:
      return "BigInt";
    case SerializableKind::OpaqueObject:
      return "OpaqueObject";
    case SerializableKind::HostObject:
      return "HostObject";
    case SerializableKind::HostFunction:
      return "HostFunction";
    case SerializableKind::ArrayBufferView:
      return "ArrayBufferView";
    case SerializableKind::TurboModuleLike:
      return "TurboModuleLike";
  }
  RW_UNREACHABLE();
}

// --- SerializableRefHostObject ---------------------------------------------

facebook::jsi::Value SerializableRefHostObject::get(facebook::jsi::Runtime& runtime,
                                                   const facebook::jsi::PropNameID& name) {
  const std::string key = name.utf8(runtime);
  if (key == "__serializableRef") {
    return facebook::jsi::Value(true);
  }
  if (key == "__remoteFunction") {
    const SerializableKind self = serializableKind();
    return facebook::jsi::Value(self == SerializableKind::Worklet ||
                                self == SerializableKind::RemoteFunction);
  }
  return facebook::jsi::Value::undefined();
}

std::vector<facebook::jsi::PropNameID> SerializableRefHostObject::getPropertyNames(
    facebook::jsi::Runtime& runtime) {
  std::vector<facebook::jsi::PropNameID> properties;
  properties.reserve(2);
  properties.push_back(facebook::jsi::PropNameID::forAscii(runtime, "__serializableRef"));
  properties.push_back(facebook::jsi::PropNameID::forAscii(runtime, "__remoteFunction"));
  return properties;
}

// --- SynchronizableSlot -----------------------------------------------------

SynchronizableSlot::SynchronizableSlot(std::shared_ptr<const reanimated_core::Frame> initial,
                                       bool isFixed)
    : frame_(std::move(initial)), isFixed_(isFixed) {}

void SynchronizableSlot::waitUntilUnlockedLocked(std::unique_lock<std::mutex>& lock) {
  const std::thread::id self = std::this_thread::get_id();
  cv_.wait(lock, [this, self]() { return lockDepth_ == 0 || lockOwner_ == self; });
}

SynchronizableValue SynchronizableSlot::takeDirty() {
  std::unique_lock<std::mutex> guard(mu_);
  waitUntilUnlockedLocked(guard);
  dirty_ = false;
  reads_ += 1;
  return SynchronizableValue{scalarKind_, numberValue_, boolValue_, frame_, hostObject_};
}

SynchronizableValue SynchronizableSlot::read() {
  std::unique_lock<std::mutex> guard(mu_);
  waitUntilUnlockedLocked(guard);
  reads_ += 1;
  return SynchronizableValue{scalarKind_, numberValue_, boolValue_, frame_, hostObject_};
}

void SynchronizableSlot::write(std::shared_ptr<const reanimated_core::Frame> next,
                               std::shared_ptr<NativeSerializable> owner) {
  RW_ASSERT(next != nullptr);
  std::shared_ptr<NativeSerializable> droppedOwner;
  std::shared_ptr<facebook::jsi::HostObject> droppedHost;
  {
    std::unique_lock<std::mutex> guard(mu_);
    waitUntilUnlockedLocked(guard);
    scalarKind_ = SynchronizableScalarKind::Frame;
    frame_ = std::move(next);
    droppedOwner = std::move(frameOwner_);
    frameOwner_ = std::move(owner);
    droppedHost = std::move(hostObject_);
    dirty_ = true;
    writes_ += 1;
  }
  // P5: release previous owners outside mu_.
  droppedOwner.reset();
  droppedHost.reset();
}

void SynchronizableSlot::writeNumber(double value) {
  std::shared_ptr<NativeSerializable> droppedOwner;
  std::shared_ptr<facebook::jsi::HostObject> droppedHost;
  {
    std::unique_lock<std::mutex> guard(mu_);
    waitUntilUnlockedLocked(guard);
    scalarKind_ = SynchronizableScalarKind::Number;
    numberValue_ = value;
    frame_.reset();
    droppedOwner = std::move(frameOwner_);
    droppedHost = std::move(hostObject_);
    dirty_ = true;
    writes_ += 1;
  }
  droppedOwner.reset();
  droppedHost.reset();
}

void SynchronizableSlot::writeBool(bool value) {
  std::shared_ptr<NativeSerializable> droppedOwner;
  std::shared_ptr<facebook::jsi::HostObject> droppedHost;
  {
    std::unique_lock<std::mutex> guard(mu_);
    waitUntilUnlockedLocked(guard);
    scalarKind_ = SynchronizableScalarKind::Bool;
    boolValue_ = value;
    frame_.reset();
    droppedOwner = std::move(frameOwner_);
    droppedHost = std::move(hostObject_);
    dirty_ = true;
    writes_ += 1;
  }
  droppedOwner.reset();
  droppedHost.reset();
}

void SynchronizableSlot::writeHostObject(std::shared_ptr<facebook::jsi::HostObject> hostObject) {
  std::shared_ptr<NativeSerializable> droppedOwner;
  std::shared_ptr<facebook::jsi::HostObject> droppedHost;
  {
    std::unique_lock<std::mutex> guard(mu_);
    waitUntilUnlockedLocked(guard);
    scalarKind_ = SynchronizableScalarKind::HostObject;
    frame_.reset();
    droppedOwner = std::move(frameOwner_);
    droppedHost = std::move(hostObject_);
    hostObject_ = std::move(hostObject);
    dirty_ = true;
    writes_ += 1;
  }
  droppedOwner.reset();
  droppedHost.reset();
}

bool SynchronizableSlot::lock() {
  std::unique_lock<std::mutex> guard(mu_);
  waitUntilUnlockedLocked(guard);
  lockOwner_ = std::this_thread::get_id();
  lockDepth_ += 1;
  return true;
}

void SynchronizableSlot::unlock() {
  bool released = false;
  {
    std::unique_lock<std::mutex> guard(mu_);
    if (lockDepth_ > 0 && lockOwner_ == std::this_thread::get_id()) {
      lockDepth_ -= 1;
      if (lockDepth_ == 0) {
        lockOwner_ = std::thread::id{};
        released = true;
      }
    }
  }
  if (released) {
    cv_.notify_all();
  }
}

uint64_t SynchronizableSlot::writes() const {
  std::lock_guard<std::mutex> guard(mu_);
  return writes_;
}

uint64_t SynchronizableSlot::reads() const {
  std::lock_guard<std::mutex> guard(mu_);
  return reads_;
}

// --- NativeSerializable -----------------------------------------------------

NativeSerializable::~NativeSerializable() {
  if (!childRefs_.empty() && childTable_ != nullptr && !childTableOwner_.expired()) {
    for (const auto& [slot, generation] : childRefs_) {
      childTable_->releaseRef(slot, generation);
    }
  }
  if (onDestroy_) {
    onDestroy_();
  }
}

void NativeSerializable::adoptChildRefs(std::weak_ptr<void> owner,
                                        SerializableTable* table,
                                        std::vector<std::pair<uint32_t, uint32_t>> refs) {
  if (refs.empty() || table == nullptr || owner.expired()) {
    return;
  }
  for (const auto& [slot, generation] : refs) {
    table->retainRef(slot, generation);
  }
  childTableOwner_ = std::move(owner);
  childTable_ = table;
  childRefs_ = std::move(refs);
}

size_t NativeSerializable::retainedBytes() const noexcept {
  size_t bytes = sizeof(NativeSerializable);
  bytes += code_.capacity();
  bytes += name_.capacity();
  if (payload_ != nullptr) {
    bytes += payload_->size();
  }
  return bytes;
}

// --- SerializableRefHostObject ----------------------------------------------

SerializableRefHostObject::~SerializableRefHostObject() {
  if (table_ != nullptr) {
    if (auto alive = owner_.lock()) {
      table_->releaseRef(slot_, generation_);
    }
  }
}

// --- SerializableTable ------------------------------------------------------

SerializableTable::SerializableTable(uint32_t bound) : bound_(bound) {
  RW_ASSERT(bound_ > 0);
  RW_ASSERT(bound_ <= kMaxSerializableRefs);
  slots_.resize(bound_);
  freeSlots_.reserve(bound_);
  for (uint32_t slot = bound_; slot > 0; --slot) {
    freeSlots_.push_back(slot - 1);
  }
}

bool SerializableTable::add(std::shared_ptr<NativeSerializable> payload,
                            uint32_t& slotOut,
                            uint32_t& generationOut) RW_EXCLUDES(mu_) {
  RW_ASSERT(payload != nullptr);
  reanimated_core::ScopedLock guard(mu_);
  if (freeSlots_.empty()) {
    rejectedOverflow_ += 1;
    return false;
  }
  const uint32_t slot = freeSlots_.back();
  freeSlots_.pop_back();
  RW_ASSERT(slot < slots_.size());
  SlotEntry& entry = slots_[slot];
  RW_ASSERT(!entry.live);
  entry.payload = std::move(payload);
  entry.live = true;
  entry.jsRefs = 0;
  // Generation 0 is reserved: a handle with generation 0 is never valid, which
  // is what makes an uninitialized HandleRef fail loudly.
  entry.generation = nextGeneration_++;
  if (nextGeneration_ == 0) {
    nextGeneration_ = 1;
  }
  live_ += 1;
  slotOut = slot;
  generationOut = entry.generation;
  entry.payload->setHandle(slot, entry.generation);
  return true;
}

std::shared_ptr<NativeSerializable> SerializableTable::find(uint32_t slot,
                                                            uint32_t generation) const
    RW_EXCLUDES(mu_) {
  reanimated_core::ScopedLock guard(mu_);
  if (slot >= slots_.size()) {
    staleLookups_ += 1;
    return nullptr;
  }
  const SlotEntry& entry = slots_[slot];
  if (!entry.live || entry.generation != generation || generation == 0) {
    staleLookups_ += 1;
    return nullptr;
  }
  return entry.payload;
}

void SerializableTable::retainRef(uint32_t slot, uint32_t generation) RW_EXCLUDES(mu_) {
  reanimated_core::ScopedLock guard(mu_);
  if (slot >= slots_.size()) {
    return;
  }
  SlotEntry& entry = slots_[slot];
  if (entry.live && entry.generation == generation && generation != 0) {
    entry.jsRefs += 1;
  }
}

void SerializableTable::releaseRef(uint32_t slot, uint32_t generation) RW_EXCLUDES(mu_) {
  std::shared_ptr<NativeSerializable> dropped;
  {
    reanimated_core::ScopedLock guard(mu_);
    if (slot >= slots_.size()) {
      return;
    }
    SlotEntry& entry = slots_[slot];
    if (!entry.live || entry.generation != generation || generation == 0) {
      return;
    }
    if (entry.jsRefs > 0) {
      entry.jsRefs -= 1;
    }
    if (entry.jsRefs == 0) {
      dropped = std::move(entry.payload);
      entry.live = false;
      freeSlots_.push_back(slot);
      if (live_ > 0) {
        live_ -= 1;
      }
    }
  }
}

void SerializableTable::clear() RW_EXCLUDES(mu_) {
  reanimated_core::ScopedLock guard(mu_);
  for (SlotEntry& entry : slots_) {
    entry.payload.reset();
    entry.jsRefs = 0;
    entry.live = false;
  }
  freeSlots_.clear();
  for (uint32_t slot = bound_; slot > 0; --slot) {
    freeSlots_.push_back(slot - 1);
  }
  live_ = 0;
}

uint32_t SerializableTable::liveCount() const RW_EXCLUDES(mu_) {
  reanimated_core::ScopedLock guard(mu_);
  return live_;
}

uint64_t SerializableTable::staleLookups() const RW_EXCLUDES(mu_) {
  reanimated_core::ScopedLock guard(mu_);
  return staleLookups_;
}

uint64_t SerializableTable::rejectedOverflow() const RW_EXCLUDES(mu_) {
  reanimated_core::ScopedLock guard(mu_);
  return rejectedOverflow_;
}

// --- RemoteFunctionTable ----------------------------------------------------

bool RemoteFunctionTable::add(uint32_t runtimeId,
                              facebook::jsi::Object object,
                              std::string name,
                              uint32_t& idOut) RW_EXCLUDES(mu_) {
  reanimated_core::ScopedLock guard(mu_);
  if (entries_.size() >= kMaxRemoteFunctions) {
    return false;
  }
  const uint32_t id = nextId_++;
  if (nextId_ == 0) {
    nextId_ = 1;
  }
  Entry entry;
  entry.object = std::make_shared<facebook::jsi::Object>(std::move(object));
  entry.info.runtimeId = runtimeId;
  entry.info.name = std::move(name);
  entry.live = true;
  entries_.emplace(id, std::move(entry));
  idOut = id;
  return true;
}

bool RemoteFunctionTable::info(uint32_t id, Info& out) const RW_EXCLUDES(mu_) {
  reanimated_core::ScopedLock guard(mu_);
  const auto found = entries_.find(id);
  if (found == entries_.end() || !found->second.live) {
    return false;
  }
  out = found->second.info;
  return true;
}

std::shared_ptr<facebook::jsi::Object> RemoteFunctionTable::object(uint32_t id) const
    RW_EXCLUDES(mu_) {
  reanimated_core::ScopedLock guard(mu_);
  const auto found = entries_.find(id);
  if (found == entries_.end() || !found->second.live) {
    return nullptr;
  }
  return found->second.object;
}

void RemoteFunctionTable::remove(uint32_t id) RW_EXCLUDES(mu_) {
  std::shared_ptr<facebook::jsi::Object> dropped;
  {
    reanimated_core::ScopedLock guard(mu_);
    const auto it = entries_.find(id);
    if (it != entries_.end()) {
      dropped = std::move(it->second.object);
      entries_.erase(it);
    }
  }
  // P5: destroy the jsi::Object after releasing mu_.
  dropped.reset();
}

void RemoteFunctionTable::clear() RW_EXCLUDES(mu_) {
  reanimated_core::ScopedLock guard(mu_);
  entries_.clear();
}

uint32_t RemoteFunctionTable::liveCount() const RW_EXCLUDES(mu_) {
  reanimated_core::ScopedLock guard(mu_);
  return static_cast<uint32_t>(entries_.size());
}

}  // namespace rnw
