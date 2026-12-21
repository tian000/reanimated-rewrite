#include "WorkletsCodec.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rnw {

namespace {

thread_local std::vector<std::pair<uint32_t, uint32_t>>* gActiveEncodeRefs = nullptr;

struct EncodeRefsScope {
  std::vector<std::pair<uint32_t, uint32_t>>* previous;
  explicit EncodeRefsScope(std::vector<std::pair<uint32_t, uint32_t>>* next) noexcept
      : previous(gActiveEncodeRefs) {
    gActiveEncodeRefs = next;
  }
  ~EncodeRefsScope() { gActiveEncodeRefs = previous; }
};

void recordEncodedRef(uint32_t slot, uint32_t generation) {
  if (gActiveEncodeRefs != nullptr && generation != 0) {
    gActiveEncodeRefs->emplace_back(slot, generation);
  }
}

namespace jsi = facebook::jsi;
using reanimated_core::Frame;
using reanimated_core::FrameArrayData;
using reanimated_core::FrameMapData;
using reanimated_core::FrameObjectData;
using reanimated_core::FrameTag;
using reanimated_core::FrameValue;

const SerializableRefHostObject* referenceOf(jsi::Runtime& runtime, const jsi::Object& object) {
  if (object.isHostObject(runtime)) {
    const std::shared_ptr<jsi::HostObject> host = object.getHostObject(runtime);
    return dynamic_cast<const SerializableRefHostObject*>(host.get());
  }
  const jsi::Value flag = object.getProperty(runtime, kSerializableRefProperty);
  if (!flag.isBool() || !flag.getBool()) {
    return nullptr;
  }
  const jsi::Value handle = object.getProperty(runtime, kNativeHandleProperty);
  if (!handle.isObject()) {
    return nullptr;
  }
  const jsi::Object handleObject = handle.getObject(runtime);
  if (!handleObject.isHostObject(runtime)) {
    return nullptr;
  }
  const std::shared_ptr<jsi::HostObject> host = handleObject.getHostObject(runtime);
  return dynamic_cast<const SerializableRefHostObject*>(host.get());
}

uint64_t identityOf(jsi::Runtime& runtime, const jsi::Object& object) {
  if (object.isHostObject(runtime)) {
    const std::shared_ptr<jsi::HostObject> host = object.getHostObject(runtime);
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(host.get()));
  }
  if (object.isArrayBuffer(runtime)) {
    const jsi::ArrayBuffer buffer = object.getArrayBuffer(runtime);
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(buffer.data(runtime)));
  }
  if (object.isTypedArray(runtime)) {
    jsi::TypedArray typed = object.asTypedArray(runtime);
    const jsi::ArrayBuffer buffer = typed.buffer(runtime);
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(buffer.data(runtime))) +
           static_cast<uint64_t>(typed.byteOffset(runtime));
  }
  return 0;
}

bool isInstanceOf(jsi::Runtime& runtime, const jsi::Object& object, const char* constructorName) {
  const jsi::Value constructorValue = runtime.global().getProperty(runtime, constructorName);
  if (!constructorValue.isObject()) {
    return false;
  }
  const jsi::Function constructor = constructorValue.getObject(runtime).getFunction(runtime);
  return object.instanceOf(runtime, constructor);
}

std::string stringProperty(jsi::Runtime& runtime, const jsi::Object& object, const char* name) {
  const jsi::Value value = object.getProperty(runtime, name);
  if (!value.isString()) {
    return std::string();
  }
  return value.getString(runtime).utf8(runtime);
}

jsi::Array arrayFrom(jsi::Runtime& runtime, const jsi::Value& value) {
  const jsi::Function arrayConstructor = runtime.global().getPropertyAsFunction(runtime, "Array");
  const jsi::Function from = arrayConstructor.getPropertyAsFunction(runtime, "from");
  const jsi::Value result = from.call(runtime, value);
  RW_ASSERT(result.isObject());
  return result.getObject(runtime).getArray(runtime);
}

}  // namespace

// --- scalar payloads --------------------------------------------------------

std::shared_ptr<const Frame> WorkletsCodec::encodeString(const std::string& text) {
  std::optional<Frame> frame = Frame::fromString(text);
  if (!frame.has_value()) {
    return nullptr;
  }
  return std::make_shared<const Frame>(std::move(*frame));
}

std::shared_ptr<const Frame> WorkletsCodec::encodeNumber(double value) {
  return std::make_shared<const Frame>(Frame::fromNumber(value));
}

std::shared_ptr<const Frame> WorkletsCodec::encodeBoolean(bool value) {
  return std::make_shared<const Frame>(Frame::fromBool(value));
}

std::shared_ptr<const Frame> WorkletsCodec::encodeUndefined() {
  return std::make_shared<const Frame>(Frame::fromUndefined());
}

std::shared_ptr<const Frame> WorkletsCodec::encodeNull() {
  return std::make_shared<const Frame>(Frame::fromNull());
}

bool WorkletsCodec::readString(const Frame& frame, std::string& out) {
  if (frame.empty() || frame.tag() != FrameTag::String) {
    return false;
  }
  out = std::get<std::string>(frame.root().payload);
  return true;
}

// --- encode (single direct pass: jsi::Value -> immutable FrameValue) --------

std::shared_ptr<const Frame> WorkletsCodec::encode(
    RuntimeContext& context, const jsi::Value& value,
    std::vector<std::pair<uint32_t, uint32_t>>* outRefs) {
  reanimated_core::assertNoCoreLockHeldForJsi();
  RW_ASSERT(context.runtime != nullptr);
  EncodeRefsScope refsScope(outRefs);
  EncodeBudget budget;
  std::optional<FrameValue> root = encodeValue(context, value, budget, 0);
  if (!root.has_value()) {
    return nullptr;
  }
  std::optional<Frame> frame = Frame::create(std::move(*root));
  if (!frame.has_value()) {
    return nullptr;
  }
  return std::make_shared<const Frame>(std::move(*frame));
}

std::optional<FrameValue> WorkletsCodec::encodeValue(RuntimeContext& context,
                                                     const jsi::Value& value, EncodeBudget& budget,
                                                     uint32_t depth) {
  jsi::Runtime& runtime = *context.runtime;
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
    if (utf8.size() > reanimated_core::kFrameMaxStringBytes) {
      return std::nullopt;
    }
    return FrameValue::makeString(std::move(utf8));
  }
  if (value.isObject()) {
    return encodeObject(context, value.getObject(runtime), budget, depth);
  }
  if (value.isBigInt()) {
    const std::shared_ptr<NativeSerializable> serializable =
        host_.serializableForBigInt(context, value);
    if (serializable == nullptr || !serializable->hasHandle()) {
      return std::nullopt;
    }
    recordEncodedRef(serializable->handleSlot(), serializable->handleGeneration());
    return FrameValue::makeHandleRef(serializable->handleSlot(), serializable->handleGeneration(),
                                     static_cast<uint8_t>(SerializableKind::BigInt));
  }
  if (value.isSymbol()) {
    return FrameValue::makeString(value.getSymbol(runtime).toString(runtime));
  }
  return std::nullopt;
}

std::optional<FrameValue> WorkletsCodec::encodeReference(RuntimeContext& context,
                                                         const jsi::Object& object) {
  jsi::Runtime& runtime = *context.runtime;
  const SerializableRefHostObject* reference = referenceOf(runtime, object);
  if (reference == nullptr) {
    return std::nullopt;
  }
  RW_ASSERT(reference->generation() != 0);
  if (reference->serializableKind() == SerializableKind::Value) {
    const std::shared_ptr<NativeSerializable> child =
        host_.lookupSerializable(reference->slot(), reference->generation());
    if (child != nullptr && !child->shouldPersistRemote() && child->payload() != nullptr &&
        child->payload()->stats().refCount == 0) {
      // Pure immutable value: share its root directly with zero re-encoding.
      return child->payload()->root();
    }
  }
  recordEncodedRef(reference->slot(), reference->generation());
  return FrameValue::makeHandleRef(reference->slot(), reference->generation(),
                                   static_cast<uint8_t>(reference->serializableKind()));
}

std::optional<FrameValue> WorkletsCodec::encodeArray(RuntimeContext& context,
                                                     const jsi::Object& object,
                                                     EncodeBudget& budget, uint32_t depth) {
  jsi::Runtime& runtime = *context.runtime;
  const jsi::Array array = object.getArray(runtime);
  const size_t count = array.size(runtime);
  if (count > reanimated_core::kFrameMaxContainerEntries) {
    return std::nullopt;
  }
  const uint64_t identity = identityOf(runtime, object);
  if (!budget.enterContainer(identity)) {
    return std::nullopt;
  }
  std::vector<FrameValue> items;
  items.reserve(count);
  for (size_t index = 0; index < count; ++index) {
    std::optional<FrameValue> elem =
        encodeValue(context, array.getValueAtIndex(runtime, index), budget, depth + 1);
    if (!elem.has_value()) {
      budget.leaveContainer(identity);
      return std::nullopt;
    }
    items.push_back(std::move(*elem));
  }
  budget.leaveContainer(identity);
  return FrameValue::makeArray(std::move(items));
}

std::optional<FrameValue> WorkletsCodec::encodeTypedArray(RuntimeContext& context,
                                                          const jsi::Object& object) {
  jsi::Runtime& runtime = *context.runtime;
  const jsi::TypedArray typed = object.asTypedArray(runtime);
  const jsi::Value constructorValue = typed.getProperty(runtime, "constructor");
  if (!constructorValue.isObject()) {
    return std::nullopt;
  }
  const std::string name = stringProperty(runtime, constructorValue.getObject(runtime), "name");
  reanimated_core::FrameTypedArrayKind kind = reanimated_core::FrameTypedArrayKind::Uint8;
  if (!reanimated_core::typedArrayKindFromName(name, kind)) {
    return std::nullopt;
  }
  jsi::TypedArray mutableTyped = object.asTypedArray(runtime);
  const jsi::ArrayBuffer buffer = mutableTyped.buffer(runtime);
  const size_t offset = mutableTyped.byteOffset(runtime);
  const size_t byteLength = mutableTyped.byteLength(runtime);
  const uint8_t* base = buffer.data(runtime);
  if ((byteLength != 0 && base == nullptr) || byteLength > reanimated_core::kFrameMaxBlobBytes) {
    return std::nullopt;
  }
  const uint8_t* start = base == nullptr ? nullptr : base + offset;
  std::vector<uint8_t> bytes;
  if (byteLength > 0) {
    bytes.assign(start, start + byteLength);
  }
  return FrameValue::makeTypedArray(kind, std::move(bytes));
}

std::optional<FrameValue> WorkletsCodec::encodeMap(RuntimeContext& context,
                                                   const jsi::Object& object, EncodeBudget& budget,
                                                   uint32_t depth) {
  jsi::Runtime& runtime = *context.runtime;
  const jsi::Value sizeValue = object.getProperty(runtime, "size");
  if (!sizeValue.isNumber()) {
    return std::nullopt;
  }
  const double entryCount = sizeValue.getNumber();
  if (entryCount < 0.0 ||
      entryCount > static_cast<double>(reanimated_core::kFrameMaxContainerEntries)) {
    return std::nullopt;
  }
  const uint32_t entries = static_cast<uint32_t>(entryCount);
  const uint64_t identity = identityOf(runtime, object);
  if (!budget.enterContainer(identity)) {
    return std::nullopt;
  }
  const jsi::Array pairs = arrayFrom(runtime, jsi::Value(runtime, object));
  if (pairs.size(runtime) != entries) {
    budget.leaveContainer(identity);
    return std::nullopt;
  }
  std::vector<FrameValue::MapEntry> out;
  out.reserve(entries);
  for (uint32_t index = 0; index < entries; ++index) {
    const jsi::Value pairValue = pairs.getValueAtIndex(runtime, index);
    if (!pairValue.isObject()) {
      budget.leaveContainer(identity);
      return std::nullopt;
    }
    const jsi::Array pair = pairValue.getObject(runtime).getArray(runtime);
    if (pair.size(runtime) != 2) {
      budget.leaveContainer(identity);
      return std::nullopt;
    }
    std::optional<FrameValue> k =
        encodeValue(context, pair.getValueAtIndex(runtime, 0), budget, depth + 1);
    std::optional<FrameValue> v =
        encodeValue(context, pair.getValueAtIndex(runtime, 1), budget, depth + 1);
    if (!k.has_value() || !v.has_value()) {
      budget.leaveContainer(identity);
      return std::nullopt;
    }
    out.push_back(FrameValue::MapEntry{std::move(*k), std::move(*v)});
  }
  budget.leaveContainer(identity);
  return FrameValue::makeMap(std::move(out));
}

std::optional<FrameValue> WorkletsCodec::encodeSet(RuntimeContext& context,
                                                   const jsi::Object& object, EncodeBudget& budget,
                                                   uint32_t depth) {
  jsi::Runtime& runtime = *context.runtime;
  const jsi::Value sizeValue = object.getProperty(runtime, "size");
  if (!sizeValue.isNumber()) {
    return std::nullopt;
  }
  const double entryCount = sizeValue.getNumber();
  if (entryCount < 0.0 ||
      entryCount > static_cast<double>(reanimated_core::kFrameMaxContainerEntries)) {
    return std::nullopt;
  }
  const uint32_t entries = static_cast<uint32_t>(entryCount);
  const uint64_t identity = identityOf(runtime, object);
  if (!budget.enterContainer(identity)) {
    return std::nullopt;
  }
  const jsi::Array values = arrayFrom(runtime, jsi::Value(runtime, object));
  if (values.size(runtime) != entries) {
    budget.leaveContainer(identity);
    return std::nullopt;
  }
  std::vector<FrameValue> out;
  out.reserve(entries);
  for (uint32_t index = 0; index < entries; ++index) {
    std::optional<FrameValue> elem =
        encodeValue(context, values.getValueAtIndex(runtime, index), budget, depth + 1);
    if (!elem.has_value()) {
      budget.leaveContainer(identity);
      return std::nullopt;
    }
    out.push_back(std::move(*elem));
  }
  budget.leaveContainer(identity);
  return FrameValue::makeSet(std::move(out));
}

std::optional<FrameValue> WorkletsCodec::encodePlainObject(RuntimeContext& context,
                                                           const jsi::Object& object,
                                                           EncodeBudget& budget, uint32_t depth) {
  jsi::Runtime& runtime = *context.runtime;
  const jsi::Array names = object.getPropertyNames(runtime);
  const size_t nameCount = names.size(runtime);
  const uint64_t identity = identityOf(runtime, object);
  if (!budget.enterContainer(identity)) {
    return std::nullopt;
  }
  std::vector<FrameValue::Property> props;
  props.reserve(nameCount < reanimated_core::kFrameMaxContainerEntries
                    ? nameCount
                    : reanimated_core::kFrameMaxContainerEntries);
  for (size_t index = 0; index < nameCount; ++index) {
    const jsi::Value name = names.getValueAtIndex(runtime, index);
    if (!name.isString()) {
      continue;
    }
    std::string key = name.getString(runtime).utf8(runtime);
    if (key.size() > reanimated_core::kFrameMaxStringBytes ||
        props.size() >= reanimated_core::kFrameMaxContainerEntries) {
      budget.leaveContainer(identity);
      return std::nullopt;
    }
    const jsi::PropNameID propId = context.bridge.propNameId(runtime, key);
    std::optional<FrameValue> val =
        encodeValue(context, object.getProperty(runtime, propId), budget, depth + 1);
    if (!val.has_value()) {
      budget.leaveContainer(identity);
      return std::nullopt;
    }
    props.push_back(FrameValue::Property{std::move(key), std::move(*val)});
  }
  budget.leaveContainer(identity);
  return FrameValue::makeObject(std::move(props));
}

std::optional<FrameValue> WorkletsCodec::encodeObject(RuntimeContext& context,
                                                      const jsi::Object& object,
                                                      EncodeBudget& budget, uint32_t depth) {
  jsi::Runtime& runtime = *context.runtime;
  if (depth > reanimated_core::kFrameMaxDepth) {
    return std::nullopt;
  }
  if (referenceOf(runtime, object) != nullptr) {
    return encodeReference(context, object);
  }
  if (object.isFunction(runtime)) {
    const std::shared_ptr<NativeSerializable> serializable =
        host_.serializableForFunction(context, object.getFunction(runtime), std::string());
    if (serializable == nullptr || !serializable->hasHandle()) {
      return std::nullopt;
    }
    recordEncodedRef(serializable->handleSlot(), serializable->handleGeneration());
    return FrameValue::makeHandleRef(serializable->handleSlot(), serializable->handleGeneration(),
                                     static_cast<uint8_t>(SerializableKind::RemoteFunction));
  }
  const jsi::Value isRemotePlaceholder = object.getProperty(runtime, "__remoteFunction");
  if (isRemotePlaceholder.isBool() && isRemotePlaceholder.getBool()) {
    const jsi::Value remoteIdVal = object.getProperty(runtime, "__remoteFunctionId");
    const jsi::Value remoteRtVal = object.getProperty(runtime, "__remoteRuntimeId");
    if (remoteIdVal.isNumber() && remoteRtVal.isNumber()) {
      const std::shared_ptr<NativeSerializable> serializable =
          host_.serializableForRemotePlaceholder(static_cast<uint32_t>(remoteRtVal.getNumber()),
                                                 static_cast<uint32_t>(remoteIdVal.getNumber()));
      if (serializable != nullptr && serializable->hasHandle()) {
        recordEncodedRef(serializable->handleSlot(), serializable->handleGeneration());
        return FrameValue::makeHandleRef(serializable->handleSlot(),
                                         serializable->handleGeneration(),
                                         static_cast<uint8_t>(SerializableKind::RemoteFunction));
      }
    }
  }
  if (object.isArray(runtime)) {
    return encodeArray(context, object, budget, depth);
  }
  if (object.isTypedArray(runtime)) {
    jsi::TypedArray ta = object.getTypedArray(runtime);
    const size_t offset = ta.byteOffset(runtime);
    const size_t len = ta.byteLength(runtime);
    const size_t total = ta.buffer(runtime).size(runtime);
    if (offset > 0 || len < total) {
      const std::shared_ptr<NativeSerializable> abv =
          host_.serializableForArrayBufferView(context, object);
      if (abv != nullptr && abv->hasHandle()) {
        recordEncodedRef(abv->handleSlot(), abv->handleGeneration());
        return FrameValue::makeHandleRef(abv->handleSlot(), abv->handleGeneration(),
                                         static_cast<uint8_t>(SerializableKind::ArrayBufferView));
      }
    }
    return encodeTypedArray(context, object);
  }
  if (isInstanceOf(runtime, object, "DataView")) {
    const std::shared_ptr<NativeSerializable> abv =
        host_.serializableForArrayBufferView(context, object);
    if (abv != nullptr && abv->hasHandle()) {
      recordEncodedRef(abv->handleSlot(), abv->handleGeneration());
      return FrameValue::makeHandleRef(abv->handleSlot(), abv->handleGeneration(),
                                       static_cast<uint8_t>(SerializableKind::ArrayBufferView));
    }
    return std::nullopt;
  }
  if (context.runtimeId != kRnRuntimeId) {
    const std::shared_ptr<NativeSerializable> custom =
        host_.tryEncodeCustomSerializable(context, object);
    if (custom != nullptr && custom->hasHandle()) {
      recordEncodedRef(custom->handleSlot(), custom->handleGeneration());
      return FrameValue::makeHandleRef(custom->handleSlot(), custom->handleGeneration(),
                                       static_cast<uint8_t>(SerializableKind::Custom));
    }
    if (object.isHostObject(runtime)) {
      const std::shared_ptr<NativeSerializable> hostRef =
          host_.serializableForHostObject(context, object.getHostObject(runtime));
      if (hostRef != nullptr && hostRef->hasHandle()) {
        recordEncodedRef(hostRef->handleSlot(), hostRef->handleGeneration());
        return FrameValue::makeHandleRef(hostRef->handleSlot(), hostRef->handleGeneration(),
                                         static_cast<uint8_t>(SerializableKind::HostObject));
      }
    }
  }
  if (object.isArrayBuffer(runtime)) {
    const jsi::ArrayBuffer buffer = object.getArrayBuffer(runtime);
    const size_t size = buffer.size(runtime);
    const uint8_t* data = buffer.data(runtime);
    if ((size != 0 && data == nullptr) || size > reanimated_core::kFrameMaxBlobBytes) {
      return std::nullopt;
    }
    std::vector<uint8_t> bytes;
    if (size > 0) {
      bytes.assign(data, data + size);
    }
    return FrameValue::makeArrayBuffer(std::move(bytes));
  }
  if (isInstanceOf(runtime, object, "Map")) {
    return encodeMap(context, object, budget, depth);
  }
  if (isInstanceOf(runtime, object, "Set")) {
    return encodeSet(context, object, budget, depth);
  }
  if (isInstanceOf(runtime, object, "RegExp")) {
    return FrameValue::makeRegExp(stringProperty(runtime, object, "source"),
                                  stringProperty(runtime, object, "flags"));
  }
  if (isInstanceOf(runtime, object, "Error")) {
    return FrameValue::makeError(stringProperty(runtime, object, "name"),
                                 stringProperty(runtime, object, "message"),
                                 stringProperty(runtime, object, "stack"));
  }
  if (object.isHostObject(runtime)) {
    return std::nullopt;
  }
  return encodePlainObject(context, object, budget, depth);
}

// --- decode (single direct pass: immutable FrameValue -> jsi::Value) --------

jsi::Value WorkletsCodec::decodeValue(RuntimeContext& context, const FrameValue& value,
                                      uint32_t depth, bool& ok) {
  jsi::Runtime& runtime = *context.runtime;
  if (depth > reanimated_core::kFrameMaxDepth) {
    ok = false;
    return jsi::Value::undefined();
  }
  switch (value.tag) {
    case FrameTag::Undefined:
      return jsi::Value::undefined();
    case FrameTag::Null:
      return jsi::Value::null();
    case FrameTag::True:
      return jsi::Value(true);
    case FrameTag::False:
      return jsi::Value(false);
    case FrameTag::Number:
      return jsi::Value(std::get<double>(value.payload));
    case FrameTag::String:
      return jsi::Value(jsi::String::createFromUtf8(runtime, std::get<std::string>(value.payload)));
    case FrameTag::Array: {
      const auto& items = std::get<std::shared_ptr<const FrameArrayData>>(value.payload)->items;
      jsi::Array array(runtime, items.size());
      for (size_t index = 0; index < items.size(); ++index) {
        jsi::Value element = decodeValue(context, items[index], depth + 1, ok);
        if (!ok) {
          return jsi::Value::undefined();
        }
        array.setValueAtIndex(runtime, index, std::move(element));
      }
      return jsi::Value(std::move(array));
    }
    case FrameTag::Object: {
      const auto& props = std::get<std::shared_ptr<const FrameObjectData>>(value.payload)->props;
      jsi::Object object(runtime);
      for (const FrameValue::Property& prop : props) {
        jsi::Value property = decodeValue(context, prop.value, depth + 1, ok);
        if (!ok) {
          return jsi::Value::undefined();
        }
        object.setProperty(runtime, context.bridge.propNameId(runtime, prop.key),
                           std::move(property));
      }
      return jsi::Value(std::move(object));
    }
    case FrameTag::ArrayBuffer: {
      const auto& bytes = std::get<std::vector<uint8_t>>(value.payload);
      auto storage = std::make_shared<reanimated_core::FrameByteBuffer>(bytes);
      jsi::ArrayBuffer buffer(runtime, std::move(storage));
      buffer.setExternalMemoryPressure(runtime, bytes.size());
      return jsi::Value(std::move(buffer));
    }
    case FrameTag::TypedArray: {
      const auto& typed = std::get<FrameValue::TypedArray>(value.payload);
      auto storage = std::make_shared<reanimated_core::FrameByteBuffer>(typed.bytes);
      jsi::ArrayBuffer buffer(runtime, std::move(storage));
      const jsi::Function constructor = runtime.global().getPropertyAsFunction(
          runtime, reanimated_core::typedArrayKindName(typed.kind));
      jsi::Object out = constructor.callAsConstructor(runtime, buffer).getObject(runtime);
      out.setExternalMemoryPressure(runtime, typed.bytes.size());
      return jsi::Value(std::move(out));
    }
    case FrameTag::Map: {
      const auto& entries = std::get<std::shared_ptr<const FrameMapData>>(value.payload)->entries;
      const jsi::Function constructor = runtime.global().getPropertyAsFunction(runtime, "Map");
      jsi::Object map =
          constructor.callAsConstructor(runtime, jsi::Value::undefined()).getObject(runtime);
      const jsi::Function set = map.getPropertyAsFunction(runtime, "set");
      for (const FrameValue::MapEntry& entry : entries) {
        jsi::Value key = decodeValue(context, entry.key, depth + 1, ok);
        if (!ok) {
          return jsi::Value::undefined();
        }
        jsi::Value val = decodeValue(context, entry.value, depth + 1, ok);
        if (!ok) {
          return jsi::Value::undefined();
        }
        (void)set.callWithThis(runtime, map, key, val);
      }
      return jsi::Value(std::move(map));
    }
    case FrameTag::Set: {
      const auto& items = std::get<std::shared_ptr<const FrameArrayData>>(value.payload)->items;
      const jsi::Function constructor = runtime.global().getPropertyAsFunction(runtime, "Set");
      jsi::Object setObject =
          constructor.callAsConstructor(runtime, jsi::Value::undefined()).getObject(runtime);
      const jsi::Function add = setObject.getPropertyAsFunction(runtime, "add");
      for (const FrameValue& item : items) {
        jsi::Value element = decodeValue(context, item, depth + 1, ok);
        if (!ok) {
          return jsi::Value::undefined();
        }
        (void)add.callWithThis(runtime, setObject, element);
      }
      return jsi::Value(std::move(setObject));
    }
    case FrameTag::RegExp: {
      const auto& rx = std::get<FrameValue::RegExp>(value.payload);
      const jsi::Function constructor = runtime.global().getPropertyAsFunction(runtime, "RegExp");
      return constructor.callAsConstructor(runtime, jsi::String::createFromUtf8(runtime, rx.pattern),
                                           jsi::String::createFromUtf8(runtime, rx.flags));
    }
    case FrameTag::Error: {
      const auto& err = std::get<FrameValue::Error>(value.payload);
      const jsi::Function constructor = runtime.global().getPropertyAsFunction(runtime, "Error");
      jsi::Object error =
          constructor.callAsConstructor(runtime, jsi::String::createFromUtf8(runtime, err.message))
              .getObject(runtime);
      if (!err.name.empty()) {
        error.setProperty(runtime, "name", jsi::String::createFromUtf8(runtime, err.name));
      }
      if (!err.stack.empty()) {
        error.setProperty(runtime, "stack", jsi::String::createFromUtf8(runtime, err.stack));
      }
      return jsi::Value(std::move(error));
    }
    case FrameTag::WorkletClosureRef:
    case FrameTag::RemoteFunctionRef:
      ok = false;
      return jsi::Value::undefined();
    case FrameTag::HandleRef: {
      const auto& ref = std::get<FrameValue::HandleRef>(value.payload);
      RW_ASSERT(ref.handleKind < kSerializableKindCount);
      const std::shared_ptr<NativeSerializable> serializable =
          host_.lookupSerializable(ref.slot, ref.generation);
      if (serializable == nullptr) {
        android::logWarn("decodeValue: stale handle slot=%u gen=%u kind=%u", ref.slot,
                         ref.generation, ref.handleKind);
        ok = false;
        return jsi::Value::undefined();
      }
      return host_.materializeSerializable(context, serializable);
    }
  }
  ok = false;
  return jsi::Value::undefined();
}

jsi::Value WorkletsCodec::decode(RuntimeContext& context, const Frame& frame, bool& ok) {
  reanimated_core::assertNoCoreLockHeldForJsi();
  RW_ASSERT(context.runtime != nullptr);
  if (frame.empty()) {
    ok = false;
    return jsi::Value::undefined();
  }
  ok = true;
  return decodeValue(context, frame.root(), 0, ok);
}

}  // namespace rnw
