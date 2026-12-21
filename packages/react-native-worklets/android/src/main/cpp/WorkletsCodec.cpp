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
using reanimated_core::FrameReader;
using reanimated_core::FrameTag;
using reanimated_core::FrameWriter;

// The native handle behind a JS value, or nullptr when the value is not a
// reference. A materialized reference is a HostObject; a Synchronizable is a
// plain object whose `__nativeHandle` is that HostObject, because the JS layer
// re-decorates it with its own accessors.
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

// A native identity for cycle detection: a HostObject's address, or the data
// pointer of an ArrayBuffer/TypedArray. Plain objects have no identity in the
// JSI surface, so they rely on the frame depth bound instead.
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

std::shared_ptr<const Frame> finishWriter(FrameWriter& writer) {
  std::optional<Frame> frame = writer.finish();
  if (!frame.has_value()) {
    return nullptr;
  }
  RW_ASSERT(reanimated_core::FrameValidator::validate(*frame) ==
            reanimated_core::FrameStatus::Ok);
  return std::make_shared<const Frame>(std::move(*frame));
}

}  // namespace

// --- scalar payloads --------------------------------------------------------

std::shared_ptr<const Frame> WorkletsCodec::encodeString(const std::string& text) {
  FrameWriter writer;
  if (!writer.writeString(text)) {
    return nullptr;
  }
  return finishWriter(writer);
}

std::shared_ptr<const Frame> WorkletsCodec::encodeNumber(double value) {
  FrameWriter writer;
  if (!writer.writeNumber(value)) {
    return nullptr;
  }
  return finishWriter(writer);
}

std::shared_ptr<const Frame> WorkletsCodec::encodeBoolean(bool value) {
  FrameWriter writer;
  if (!writer.writeBool(value)) {
    return nullptr;
  }
  return finishWriter(writer);
}

std::shared_ptr<const Frame> WorkletsCodec::encodeUndefined() {
  FrameWriter writer;
  if (!writer.writeUndefined()) {
    return nullptr;
  }
  return finishWriter(writer);
}

std::shared_ptr<const Frame> WorkletsCodec::encodeNull() {
  FrameWriter writer;
  if (!writer.writeNull()) {
    return nullptr;
  }
  return finishWriter(writer);
}

bool WorkletsCodec::readString(const Frame& frame, std::string& out) {
  FrameReader reader(frame);
  FrameTag tag = FrameTag::Undefined;
  if (!reader.next(tag) || tag != FrameTag::String) {
    return false;
  }
  std::string_view text;
  if (!reader.readString(text) || !reader.atEnd()) {
    return false;
  }
  out.assign(text);
  return true;
}

// --- encode -----------------------------------------------------------------

std::shared_ptr<const Frame> WorkletsCodec::encode(
    RuntimeContext& context,
    const jsi::Value& value,
    std::vector<std::pair<uint32_t, uint32_t>>* outRefs) {
  reanimated_core::assertNoCoreLockHeldForJsi();
  RW_ASSERT(context.runtime != nullptr);
  EncodeRefsScope refsScope(outRefs);
  jsi::Runtime& runtime = *context.runtime;
  // Fast path: on the RN runtime (where JS `serializable.ts` already routed
  // custom serializables and ArrayBufferViews) or for primitives, the core
  // bridge encodes plain graphs in one pass.
  if (context.runtimeId == kRnRuntimeId || !value.isObject()) {
    if (std::optional<Frame> plain = context.bridge.encode(runtime, value); plain.has_value()) {
      return std::make_shared<const Frame>(std::move(*plain));
    }
  }
  context.encodeFallbacks += 1;
  FrameWriter writer;
  if (!writeValue(context, value, writer, 0)) {
    return nullptr;
  }
  return finishWriter(writer);
}

bool WorkletsCodec::writeValue(RuntimeContext& context,
                               const jsi::Value& value,
                               FrameWriter& writer,
                               uint32_t depth) {
  jsi::Runtime& runtime = *context.runtime;
  if (depth > reanimated_core::kFrameMaxDepth) {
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
    return writeObject(context, value.getObject(runtime), writer, depth);
  }
  if (value.isBigInt()) {
    const std::shared_ptr<NativeSerializable> serializable =
        host_.serializableForBigInt(context, value);
    if (serializable == nullptr || !serializable->hasHandle()) {
      return false;
    }
    recordEncodedRef(serializable->handleSlot(), serializable->handleGeneration());
    return writer.writeHandleRef(serializable->handleSlot(), serializable->handleGeneration(),
                                 static_cast<uint8_t>(SerializableKind::BigInt));
  }
  if (value.isSymbol()) {
    return writer.writeString(value.getSymbol(runtime).toString(runtime));
  }
  return false;
}

bool WorkletsCodec::writeReference(RuntimeContext& context,
                                   const jsi::Object& object,
                                   FrameWriter& writer) {
  jsi::Runtime& runtime = *context.runtime;
  const SerializableRefHostObject* reference = referenceOf(runtime, object);
  if (reference == nullptr) {
    return false;
  }
  RW_ASSERT(reference->generation() != 0);
  if (reference->serializableKind() == SerializableKind::Value) {
    const std::shared_ptr<NativeSerializable> child =
        host_.lookupSerializable(reference->slot(), reference->generation());
    if (child != nullptr && !child->shouldPersistRemote() && child->payload() != nullptr &&
        child->payload()->stats().refCount == 0) {
      bool decoded = false;
      const jsi::Value inner = decode(context, *child->payload(), decoded);
      if (decoded) {
        return writeValue(context, inner, writer, 0);
      }
    }
  }
  recordEncodedRef(reference->slot(), reference->generation());
  return writer.writeHandleRef(reference->slot(), reference->generation(),
                               static_cast<uint8_t>(reference->serializableKind()));
}

bool WorkletsCodec::writeArray(RuntimeContext& context,
                               const jsi::Object& object,
                               FrameWriter& writer,
                               uint32_t depth) {
  jsi::Runtime& runtime = *context.runtime;
  const jsi::Array array = object.getArray(runtime);
  const size_t count = array.size(runtime);
  if (count > reanimated_core::kFrameMaxContainerEntries) {
    return false;
  }
  if (!writer.beginArray(identityOf(runtime, object), static_cast<uint32_t>(count))) {
    return false;
  }
  for (size_t index = 0; index < count; ++index) {
    if (!writeValue(context, array.getValueAtIndex(runtime, index), writer, depth + 1)) {
      return false;
    }
  }
  return writer.endContainer();
}

bool WorkletsCodec::writeTypedArray(RuntimeContext& context,
                                    const jsi::Object& object,
                                    FrameWriter& writer) {
  jsi::Runtime& runtime = *context.runtime;
  const jsi::TypedArray typed = object.asTypedArray(runtime);
  const jsi::Value constructorValue = typed.getProperty(runtime, "constructor");
  if (!constructorValue.isObject()) {
    return false;
  }
  const std::string name =
      stringProperty(runtime, constructorValue.getObject(runtime), "name");
  reanimated_core::FrameTypedArrayKind kind = reanimated_core::FrameTypedArrayKind::Uint8;
  if (!reanimated_core::typedArrayKindFromName(name, kind)) {
    return false;
  }
  jsi::TypedArray mutableTyped = object.asTypedArray(runtime);
  const jsi::ArrayBuffer buffer = mutableTyped.buffer(runtime);
  const size_t offset = mutableTyped.byteOffset(runtime);
  const size_t byteLength = mutableTyped.byteLength(runtime);
  const uint8_t* base = buffer.data(runtime);
  if (byteLength != 0 && base == nullptr) {
    return false;
  }
  const char* start =
      reinterpret_cast<const char*>(base == nullptr ? base : base + offset);
  return writer.writeTypedArray(kind, identityOf(runtime, object),
                               std::string_view(start, byteLength));
}

bool WorkletsCodec::writeMap(RuntimeContext& context,
                             const jsi::Object& object,
                             FrameWriter& writer,
                             uint32_t depth) {
  jsi::Runtime& runtime = *context.runtime;
  const jsi::Value sizeValue = object.getProperty(runtime, "size");
  if (!sizeValue.isNumber()) {
    return false;
  }
  const double entryCount = sizeValue.getNumber();
  if (entryCount < 0.0 ||
      entryCount > static_cast<double>(reanimated_core::kFrameMaxContainerEntries)) {
    return false;
  }
  const uint32_t entries = static_cast<uint32_t>(entryCount);
  if (!writer.beginMap(identityOf(runtime, object), entries)) {
    return false;
  }
  const jsi::Array pairs = arrayFrom(runtime, jsi::Value(runtime, object));
  if (pairs.size(runtime) != entries) {
    return false;
  }
  for (uint32_t index = 0; index < entries; ++index) {
    const jsi::Value pairValue = pairs.getValueAtIndex(runtime, index);
    if (!pairValue.isObject()) {
      return false;
    }
    const jsi::Array pair = pairValue.getObject(runtime).getArray(runtime);
    if (pair.size(runtime) != 2) {
      return false;
    }
    if (!writeValue(context, pair.getValueAtIndex(runtime, 0), writer, depth + 1) ||
        !writeValue(context, pair.getValueAtIndex(runtime, 1), writer, depth + 1)) {
      return false;
    }
  }
  return writer.endContainer();
}

bool WorkletsCodec::writeSet(RuntimeContext& context,
                             const jsi::Object& object,
                             FrameWriter& writer,
                             uint32_t depth) {
  jsi::Runtime& runtime = *context.runtime;
  const jsi::Value sizeValue = object.getProperty(runtime, "size");
  if (!sizeValue.isNumber()) {
    return false;
  }
  const double entryCount = sizeValue.getNumber();
  if (entryCount < 0.0 ||
      entryCount > static_cast<double>(reanimated_core::kFrameMaxContainerEntries)) {
    return false;
  }
  const uint32_t entries = static_cast<uint32_t>(entryCount);
  if (!writer.beginSet(identityOf(runtime, object), entries)) {
    return false;
  }
  const jsi::Array values = arrayFrom(runtime, jsi::Value(runtime, object));
  if (values.size(runtime) != entries) {
    return false;
  }
  for (uint32_t index = 0; index < entries; ++index) {
    if (!writeValue(context, values.getValueAtIndex(runtime, index), writer, depth + 1)) {
      return false;
    }
  }
  return writer.endContainer();
}

bool WorkletsCodec::writePlainObject(RuntimeContext& context,
                                     const jsi::Object& object,
                                     FrameWriter& writer,
                                     uint32_t depth) {
  jsi::Runtime& runtime = *context.runtime;
  const jsi::Array names = object.getPropertyNames(runtime);
  const size_t nameCount = names.size(runtime);
  std::vector<std::string> keys;
  keys.reserve(nameCount < reanimated_core::kFrameMaxContainerEntries
                   ? nameCount
                   : reanimated_core::kFrameMaxContainerEntries);
  for (size_t index = 0; index < nameCount; ++index) {
    const jsi::Value name = names.getValueAtIndex(runtime, index);
    if (!name.isString()) {
      // Symbol keys have no wire representation; skipping them is counted by the
      // bridge on its own path and reported there, never silently invented here.
      continue;
    }
    keys.push_back(name.getString(runtime).utf8(runtime));
    if (keys.size() > reanimated_core::kFrameMaxContainerEntries) {
      return false;
    }
  }
  if (!writer.beginObject(identityOf(runtime, object), static_cast<uint32_t>(keys.size()))) {
    return false;
  }
  for (const std::string& key : keys) {
    if (!writer.writePropertyName(key)) {
      return false;
    }
    if (!writeValue(context, object.getProperty(runtime, key.c_str()), writer, depth + 1)) {
      return false;
    }
  }
  return writer.endContainer();
}

bool WorkletsCodec::writeObject(RuntimeContext& context,
                                const jsi::Object& object,
                                FrameWriter& writer,
                                uint32_t depth) {
  jsi::Runtime& runtime = *context.runtime;
  if (depth > reanimated_core::kFrameMaxDepth) {
    return false;
  }
  if (referenceOf(runtime, object) != nullptr) {
    return writeReference(context, object, writer);
  }
  if (object.isFunction(runtime)) {
    const std::shared_ptr<NativeSerializable> serializable =
        host_.serializableForFunction(context, object.getFunction(runtime), std::string());
    if (serializable == nullptr || !serializable->hasHandle()) {
      return false;
    }
    // The wire carries a reference to the function's payload, never the function.
    recordEncodedRef(serializable->handleSlot(), serializable->handleGeneration());
    return writer.writeHandleRef(serializable->handleSlot(),
                                 serializable->handleGeneration(),
                                 static_cast<uint8_t>(SerializableKind::RemoteFunction));
  }
  const jsi::Value isRemotePlaceholder = object.getProperty(runtime, "__remoteFunction");
  if (isRemotePlaceholder.isBool() && isRemotePlaceholder.getBool()) {
    const jsi::Value remoteIdVal = object.getProperty(runtime, "__remoteFunctionId");
    const jsi::Value remoteRtVal = object.getProperty(runtime, "__remoteRuntimeId");
    if (remoteIdVal.isNumber() && remoteRtVal.isNumber()) {
      const std::shared_ptr<NativeSerializable> serializable =
          host_.serializableForRemotePlaceholder(
              static_cast<uint32_t>(remoteRtVal.getNumber()),
              static_cast<uint32_t>(remoteIdVal.getNumber()));
      if (serializable != nullptr && serializable->hasHandle()) {
        recordEncodedRef(serializable->handleSlot(), serializable->handleGeneration());
        return writer.writeHandleRef(serializable->handleSlot(),
                                     serializable->handleGeneration(),
                                     static_cast<uint8_t>(SerializableKind::RemoteFunction));
      }
    }
  }
  if (object.isArray(runtime)) {
    return writeArray(context, object, writer, depth);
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
        return writer.writeHandleRef(abv->handleSlot(), abv->handleGeneration(),
                                     static_cast<uint8_t>(SerializableKind::ArrayBufferView));
      }
    }
    return writeTypedArray(context, object, writer);
  }
  if (isInstanceOf(runtime, object, "DataView")) {
    const std::shared_ptr<NativeSerializable> abv =
        host_.serializableForArrayBufferView(context, object);
    if (abv != nullptr && abv->hasHandle()) {
      recordEncodedRef(abv->handleSlot(), abv->handleGeneration());
      return writer.writeHandleRef(abv->handleSlot(), abv->handleGeneration(),
                                   static_cast<uint8_t>(SerializableKind::ArrayBufferView));
    }
    return false;
  }
  if (context.runtimeId != kRnRuntimeId) {
    const std::shared_ptr<NativeSerializable> custom =
        host_.tryEncodeCustomSerializable(context, object);
    if (custom != nullptr && custom->hasHandle()) {
      recordEncodedRef(custom->handleSlot(), custom->handleGeneration());
      return writer.writeHandleRef(custom->handleSlot(), custom->handleGeneration(),
                                   static_cast<uint8_t>(SerializableKind::Custom));
    }
    if (object.isHostObject(runtime)) {
      const std::shared_ptr<NativeSerializable> hostRef =
          host_.serializableForHostObject(context, object.getHostObject(runtime));
      if (hostRef != nullptr && hostRef->hasHandle()) {
        recordEncodedRef(hostRef->handleSlot(), hostRef->handleGeneration());
        return writer.writeHandleRef(hostRef->handleSlot(), hostRef->handleGeneration(),
                                     static_cast<uint8_t>(SerializableKind::HostObject));
      }
    }
  }
  if (object.isArrayBuffer(runtime)) {
    const jsi::ArrayBuffer buffer = object.getArrayBuffer(runtime);
    const size_t size = buffer.size(runtime);
    const uint8_t* data = buffer.data(runtime);
    if (size != 0 && data == nullptr) {
      return false;
    }
    return writer.writeArrayBuffer(
        identityOf(runtime, object),
        std::string_view(reinterpret_cast<const char*>(data), size));
  }
  if (isInstanceOf(runtime, object, "Map")) {
    return writeMap(context, object, writer, depth);
  }
  if (isInstanceOf(runtime, object, "Set")) {
    return writeSet(context, object, writer, depth);
  }
  if (isInstanceOf(runtime, object, "RegExp")) {
    return writer.writeRegExp(stringProperty(runtime, object, "source"),
                              stringProperty(runtime, object, "flags"));
  }
  if (isInstanceOf(runtime, object, "Error")) {
    return writer.writeError(stringProperty(runtime, object, "name"),
                             stringProperty(runtime, object, "message"),
                             stringProperty(runtime, object, "stack"));
  }
  if (object.isHostObject(runtime)) {
    // A HostObject this module did not mint (a TurboModule, a third-party JSI
    // object) cannot cross a runtime boundary: fail instead of sending a shell.
    return false;
  }
  return writePlainObject(context, object, writer, depth);
}

// --- decode -----------------------------------------------------------------

jsi::Value WorkletsCodec::readValue(RuntimeContext& context,
                                    FrameReader& reader,
                                    uint32_t depth,
                                    bool& ok) {
  jsi::Runtime& runtime = *context.runtime;
  if (depth > reanimated_core::kFrameMaxDepth) {
    ok = false;
    return jsi::Value::undefined();
  }
  FrameTag tag = FrameTag::Undefined;
  if (!reader.next(tag)) {
    ok = false;
    return jsi::Value::undefined();
  }
  switch (tag) {
    case FrameTag::Undefined:
      return jsi::Value::undefined();
    case FrameTag::Null:
      return jsi::Value::null();
    case FrameTag::True:
      return jsi::Value(true);
    case FrameTag::False:
      return jsi::Value(false);
    case FrameTag::Number: {
      double number = 0.0;
      if (!reader.readNumber(number)) {
        ok = false;
        return jsi::Value::undefined();
      }
      return jsi::Value(number);
    }
    case FrameTag::String: {
      std::string_view text;
      if (!reader.readString(text)) {
        ok = false;
        return jsi::Value::undefined();
      }
      return jsi::Value(jsi::String::createFromUtf8(runtime, std::string(text)));
    }
    case FrameTag::Array:
      return readArray(context, reader, depth, ok);
    case FrameTag::Object:
      return readObject(context, reader, depth, ok);
    case FrameTag::ArrayBuffer:
      return readArrayBuffer(context, reader, ok);
    case FrameTag::TypedArray:
      return readTypedArray(context, reader, ok);
    case FrameTag::Map:
      return readMap(context, reader, depth, ok);
    case FrameTag::Set:
      return readSet(context, reader, depth, ok);
    case FrameTag::RegExp:
      return readRegExp(context, reader, ok);
    case FrameTag::Error:
      return readError(context, reader, ok);
    case FrameTag::WorkletClosureRef:
    case FrameTag::RemoteFunctionRef:
    case FrameTag::HandleRef:
      return readReference(context, reader, ok);
  }
  ok = false;
  return jsi::Value::undefined();
}

jsi::Value WorkletsCodec::readArray(RuntimeContext& context,
                                    FrameReader& reader,
                                    uint32_t depth,
                                    bool& ok) {
  jsi::Runtime& runtime = *context.runtime;
  uint32_t count = 0;
  if (!reader.readContainerCount(count)) {
    ok = false;
    return jsi::Value::undefined();
  }
  jsi::Array array(runtime, count);
  for (uint32_t index = 0; index < count; ++index) {
    jsi::Value element = readValue(context, reader, depth + 1, ok);
    if (!ok) {
      return jsi::Value::undefined();
    }
    array.setValueAtIndex(runtime, index, std::move(element));
  }
  if (!reader.endContainer()) {
    ok = false;
    return jsi::Value::undefined();
  }
  return jsi::Value(std::move(array));
}

jsi::Value WorkletsCodec::readObject(RuntimeContext& context,
                                     FrameReader& reader,
                                     uint32_t depth,
                                     bool& ok) {
  jsi::Runtime& runtime = *context.runtime;
  uint32_t count = 0;
  if (!reader.readContainerCount(count)) {
    ok = false;
    return jsi::Value::undefined();
  }
  jsi::Object object(runtime);
  for (uint32_t index = 0; index < count; ++index) {
    std::string_view key;
    if (!reader.readPropertyName(key)) {
      ok = false;
      return jsi::Value::undefined();
    }
    jsi::Value property = readValue(context, reader, depth + 1, ok);
    if (!ok) {
      return jsi::Value::undefined();
    }
    // The bridge's bounded prop-name cache returns a PropNameID *by value* (P5).
    object.setProperty(runtime, context.bridge.propNameId(runtime, key), std::move(property));
  }
  if (!reader.endContainer()) {
    ok = false;
    return jsi::Value::undefined();
  }
  return jsi::Value(std::move(object));
}

jsi::Value WorkletsCodec::readArrayBuffer(RuntimeContext& context, FrameReader& reader, bool& ok) {
  jsi::Runtime& runtime = *context.runtime;
  std::string_view bytes;
  if (!reader.readBlob(bytes)) {
    ok = false;
    return jsi::Value::undefined();
  }
  auto storage = std::make_shared<reanimated_core::FrameByteBuffer>(bytes);
  jsi::ArrayBuffer buffer(runtime, std::move(storage));
  // P2: the bytes live in native memory, so report them to Hermes.
  buffer.setExternalMemoryPressure(runtime, bytes.size());
  return jsi::Value(std::move(buffer));
}

jsi::Value WorkletsCodec::readTypedArray(RuntimeContext& context, FrameReader& reader, bool& ok) {
  jsi::Runtime& runtime = *context.runtime;
  reanimated_core::FrameTypedArrayKind kind = reanimated_core::FrameTypedArrayKind::Uint8;
  std::string_view bytes;
  if (!reader.readTypedArray(kind, bytes)) {
    ok = false;
    return jsi::Value::undefined();
  }
  auto storage = std::make_shared<reanimated_core::FrameByteBuffer>(bytes);
  jsi::ArrayBuffer buffer(runtime, std::move(storage));
  const jsi::Function constructor =
      runtime.global().getPropertyAsFunction(runtime, reanimated_core::typedArrayKindName(kind));
  jsi::Object typed = constructor.callAsConstructor(runtime, buffer).getObject(runtime);
  typed.setExternalMemoryPressure(runtime, bytes.size());
  return jsi::Value(std::move(typed));
}

jsi::Value WorkletsCodec::readMap(RuntimeContext& context,
                                  FrameReader& reader,
                                  uint32_t depth,
                                  bool& ok) {
  jsi::Runtime& runtime = *context.runtime;
  uint32_t entries = 0;
  if (!reader.readContainerCount(entries)) {
    ok = false;
    return jsi::Value::undefined();
  }
  const jsi::Function constructor = runtime.global().getPropertyAsFunction(runtime, "Map");
  jsi::Object map =
      constructor.callAsConstructor(runtime, jsi::Value::undefined()).getObject(runtime);
  const jsi::Function set = map.getPropertyAsFunction(runtime, "set");
  for (uint32_t index = 0; index < entries; ++index) {
    jsi::Value key = readValue(context, reader, depth + 1, ok);
    if (!ok) {
      return jsi::Value::undefined();
    }
    jsi::Value value = readValue(context, reader, depth + 1, ok);
    if (!ok) {
      return jsi::Value::undefined();
    }
    (void)set.callWithThis(runtime, map, key, value);
  }
  if (!reader.endContainer()) {
    ok = false;
    return jsi::Value::undefined();
  }
  return jsi::Value(std::move(map));
}

jsi::Value WorkletsCodec::readSet(RuntimeContext& context,
                                  FrameReader& reader,
                                  uint32_t depth,
                                  bool& ok) {
  jsi::Runtime& runtime = *context.runtime;
  uint32_t entries = 0;
  if (!reader.readContainerCount(entries)) {
    ok = false;
    return jsi::Value::undefined();
  }
  const jsi::Function constructor = runtime.global().getPropertyAsFunction(runtime, "Set");
  jsi::Object setObject =
      constructor.callAsConstructor(runtime, jsi::Value::undefined()).getObject(runtime);
  const jsi::Function add = setObject.getPropertyAsFunction(runtime, "add");
  for (uint32_t index = 0; index < entries; ++index) {
    jsi::Value element = readValue(context, reader, depth + 1, ok);
    if (!ok) {
      return jsi::Value::undefined();
    }
    (void)add.callWithThis(runtime, setObject, element);
  }
  if (!reader.endContainer()) {
    ok = false;
    return jsi::Value::undefined();
  }
  return jsi::Value(std::move(setObject));
}

jsi::Value WorkletsCodec::readRegExp(RuntimeContext& context, FrameReader& reader, bool& ok) {
  jsi::Runtime& runtime = *context.runtime;
  std::string_view pattern;
  std::string_view flags;
  if (!reader.readRegExp(pattern, flags)) {
    ok = false;
    return jsi::Value::undefined();
  }
  const jsi::Function constructor = runtime.global().getPropertyAsFunction(runtime, "RegExp");
  return constructor.callAsConstructor(
      runtime, jsi::String::createFromUtf8(runtime, std::string(pattern)),
      jsi::String::createFromUtf8(runtime, std::string(flags)));
}

jsi::Value WorkletsCodec::readError(RuntimeContext& context, FrameReader& reader, bool& ok) {
  jsi::Runtime& runtime = *context.runtime;
  std::string_view name;
  std::string_view message;
  std::string_view stack;
  if (!reader.readError(name, message, stack)) {
    ok = false;
    return jsi::Value::undefined();
  }
  const jsi::Function constructor = runtime.global().getPropertyAsFunction(runtime, "Error");
  jsi::Object error =
      constructor
          .callAsConstructor(runtime,
                             jsi::String::createFromUtf8(runtime, std::string(message)))
          .getObject(runtime);
  if (!name.empty()) {
    error.setProperty(runtime, "name", jsi::String::createFromUtf8(runtime, std::string(name)));
  }
  if (!stack.empty()) {
    error.setProperty(runtime, "stack", jsi::String::createFromUtf8(runtime, std::string(stack)));
  }
  return jsi::Value(std::move(error));
}

jsi::Value WorkletsCodec::readReference(RuntimeContext& context, FrameReader& reader, bool& ok) {
  uint32_t slot = 0;
  uint32_t generation = 0;
  uint8_t kind = 0;
  if (!reader.readHandleRef(slot, generation, kind)) {
    ok = false;
    return jsi::Value::undefined();
  }
  RW_ASSERT(kind < kSerializableKindCount);
  const std::shared_ptr<NativeSerializable> serializable =
      host_.lookupSerializable(slot, generation);
  if (serializable == nullptr) {
    // A reference whose payload was dropped must not turn into `undefined`
    // silently: the caller reports it.
    android::logWarn("readReference: stale handle slot=%u gen=%u kind=%u", slot, generation, kind);
    ok = false;
    return jsi::Value::undefined();
  }
  return host_.materializeSerializable(context, serializable);
}

jsi::Value WorkletsCodec::decode(RuntimeContext& context, const Frame& frame, bool& ok) {
  reanimated_core::assertNoCoreLockHeldForJsi();
  RW_ASSERT(context.runtime != nullptr);
  ok = true;
  FrameReader reader(frame);
  jsi::Value value = readValue(context, reader, 0, ok);
  if (!ok) {
    return jsi::Value::undefined();
  }
  if (!reader.atEnd() || reader.depth() != 0) {
    ok = false;
    return jsi::Value::undefined();
  }
  return value;
}

}  // namespace rnw
