#include "WorkletsProxy.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace rnw {

namespace {

namespace jsi = facebook::jsi;

// The full published surface of `WorkletsModuleProxy`, plus the three diagnostics
// entries this bridge adds (`__debugStats`, `getDynamicFeatureFlag`, and the
// deprecated-but-public `createSerializableLEGACY`).
const std::vector<const char*> kMethodNames = {
    "loadUnpackersWithCode",
    "loadUnpackersWithBytecode",
    "createSerializableImport",
    "createSerializableNative",
    "createSerializableString",
    "createSerializableNumber",
    "createSerializableBoolean",
    "createSerializableBigInt",
    "createSerializableUndefined",
    "createSerializableNull",
    "createSerializableTurboModuleLike",
    "createSerializableObject",
    "createSerializableHostObject",
    "createSerializableArray",
    "createSerializableArrayBuffer",
    "createSerializableMap",
    "createSerializableSet",
    "createSerializableError",
    "createSerializableRegExp",
    "createSerializableArrayBufferView",
    "createSerializableNonWorkletFunction",
    "createSerializableWorklet",
    "makeWeakSerializableRef",
    "derefWeakSerializableRef",
    "createCustomSerializable",
    "registerCustomSerializable",
    "createShareable",
    "scheduleOnRN",
    "scheduleOnRNDirect",
    "runOnRNSync",
    "scheduleOnUI",
    "runOnUISync",
    "createWorkletRuntime",
    "scheduleOnRuntime",
    "scheduleOnRuntimeWithId",
    "abortWorkletRuntime",
    "runOnRuntimeSync",
    "runOnRuntimeSyncWithId",
    "runOnRuntimeAsync",
    "runOnRuntimeAsyncWithId",
    "handlePromise",
    "reportFatalErrorOnJS",
    "createSynchronizable",
    "synchronizableGetDirty",
    "synchronizableGetBlocking",
    "synchronizableSetBlocking",
    "synchronizableSetDirty",
    "synchronizableLock",
    "synchronizableUnlock",
    "getStaticFeatureFlag",
    "getDynamicFeatureFlag",
    "setDynamicFeatureFlag",
    "isRuntimeAlive",
    "getCurrentThreadId",
    "getUIRuntimeHolder",
    "getUISchedulerHolder",
    "toggleSlowAnimationsOnUIRuntime",
    "createSerializableLEGACY",
    "__debugStats",
};

}  // namespace

// --- argument helpers -------------------------------------------------------

namespace {

jsi::Value argAt(jsi::Runtime& runtime, const jsi::Value* args, size_t count, size_t index) {
  return index < count ? jsi::Value(runtime, args[index]) : jsi::Value::undefined();
}

double numberArg(const jsi::Value* args, size_t count, size_t index) {
  if (index >= count || !args[index].isNumber()) {
    return 0.0;
  }
  return args[index].getNumber();
}

bool boolArg(const jsi::Value* args, size_t count, size_t index) {
  return index < count && args[index].isBool() && args[index].getBool();
}

std::string stringArg(jsi::Runtime& runtime, const jsi::Value* args, size_t count, size_t index) {
  const jsi::Value value = argAt(runtime, args, count, index);
  if (!value.isString()) {
    return std::string();
  }
  return value.getString(runtime).utf8(runtime);
}

// `new globalThis[name](...)`: the one place the proxy constructs a JS builtin it
// then serializes (Map, Set, Error, RegExp, a typed array).
jsi::Value constructGlobal(jsi::Runtime& runtime, const char* name, const jsi::Value* args,
                           size_t count) {
  const jsi::Value constructorValue = runtime.global().getProperty(runtime, name);
  if (!constructorValue.isObject()) {
    return jsi::Value::undefined();
  }
  const jsi::Function constructor = constructorValue.getObject(runtime).getFunction(runtime);
  switch (count) {
    case 0:
      return constructor.callAsConstructor(runtime);
    case 1:
      return constructor.callAsConstructor(runtime, args[0]);
    case 2:
      return constructor.callAsConstructor(runtime, args[0], args[1]);
    case 3:
      return constructor.callAsConstructor(runtime, args[0], args[1], args[2]);
    default:
      return constructor.callAsConstructor(runtime, args[0], args[1], args[2], args[3]);
  }
}

}  // namespace

// --- construction & property access ----------------------------------------

WorkletsProxy::WorkletsProxy(std::shared_ptr<WorkletsEngine> engine, uint32_t runtimeId)
    : engine_(std::move(engine)), runtimeId_(runtimeId) {
  RW_ASSERT(engine_ != nullptr);
  RW_ASSERT(runtimeId_ != 0);
}

const std::vector<const char*>& WorkletsProxy::methodNames() {
  return kMethodNames;
}

jsi::Value WorkletsProxy::get(jsi::Runtime& runtime, const jsi::PropNameID& name) {
  reanimated_core::assertNoCoreLockHeldForJsi();
  const std::string key = name.utf8(runtime);
  if (key == kSerializableRefProperty) {
    // Answers the JS-side probe for a serializable-ish object; the proxy itself is
    // not a serializable, so it never claims to be one beyond this probe.
    return jsi::Value(false);
  }
  const std::vector<const char*>& names = methodNames();
  const bool known = std::find(names.begin(), names.end(), key) != names.end();
  if (!known) {
    return jsi::Value::undefined();
  }
  const std::shared_ptr<WorkletsEngine> engine = engine_;
  const uint32_t runtimeId = runtimeId_;
  return jsi::Value(jsi::Function::createFromHostFunction(
      runtime, jsi::PropNameID::forUtf8(runtime, key), 0,
      [engine, runtimeId, key](jsi::Runtime& rt, const jsi::Value&, const jsi::Value* args,
                               size_t count) {
        RuntimeContext* context = engine->contextOf(runtimeId);
        uint32_t effectiveRuntimeId = runtimeId;
        if (context == nullptr || context->runtime != &rt) {
          context = engine->contextOfRuntime(rt);
          if (context == nullptr) {
            throw jsi::JSError(rt, "the Worklet Runtime this proxy belongs to is gone");
          }
          effectiveRuntimeId = context->runtimeId;
        }
        return dispatchCall(engine, effectiveRuntimeId, *context, key, args, count);
      }));

}

void WorkletsProxy::set(jsi::Runtime& runtime, const jsi::PropNameID& name,
                        const jsi::Value& value) {
  (void)runtime;
  (void)value;
  // A host object holds no JS state: writing a property is refused loudly instead
  // of being ignored, so a wrong assumption surfaces at development time.
  throw jsi::JSError(runtime, "__workletsModuleProxy." + name.utf8(runtime) +
                                  " is read-only");
}

std::vector<jsi::PropNameID> WorkletsProxy::getPropertyNames(jsi::Runtime& runtime) {
  reanimated_core::assertNoCoreLockHeldForJsi();
  std::vector<jsi::PropNameID> properties;
  const std::vector<const char*>& names = methodNames();
  properties.reserve(names.size());
  for (const char* name : names) {
    properties.push_back(jsi::PropNameID::forAscii(runtime, name));
  }
  return properties;
}

// --- dispatch ---------------------------------------------------------------

namespace {

using EnginePtr = std::shared_ptr<WorkletsEngine>;

jsi::Value referenceOf(const EnginePtr& engine, RuntimeContext& context,
                       const std::shared_ptr<NativeSerializable>& payload) {
  if (payload == nullptr) {
    return jsi::Value::undefined();
  }
  return engine->makeReference(context, payload);
}

// Mints the reference of a value that already exists in the calling runtime.
jsi::Value encodeAsReference(const EnginePtr& engine, RuntimeContext& context, const jsi::Value& value) {
  return referenceOf(engine, context, engine->encodeValue(context, value));
}

// Builds one JS builtin in the calling runtime, then serializes it.
jsi::Value buildAndEncode(const EnginePtr& engine, RuntimeContext& context, const char* constructorName,
                          const jsi::Value* constructorArgs, size_t constructorArgCount) {
  jsi::Runtime& runtime = *context.runtime;
  const jsi::Value builtin = constructGlobal(runtime, constructorName, constructorArgs,
                                             constructorArgCount);
  if (builtin.isUndefined()) {
    return jsi::Value::undefined();
  }
  return encodeAsReference(engine, context, builtin);
}

}  // namespace

namespace {

// Serializable factories: one entry per `createSerializable*` of the published
// interface. Values that exist as JS objects are rebuilt in the calling runtime and
// then encoded, so a receiving runtime always sees a plain value.
jsi::Value dispatchFactory(const EnginePtr& engine, RuntimeContext& context, const std::string& name,
                           const jsi::Value* args, size_t count, bool& handled) {
  jsi::Runtime& runtime = *context.runtime;
  handled = true;
  if (name == "createSerializableNative") {
    std::shared_ptr<NativeSerializable> payload = engine->encodePlainNative(
        context, argAt(runtime, args, count, 0), boolArg(args, count, 1));
    if (payload == nullptr) {
      return jsi::Value::undefined();
    }
    return referenceOf(engine, context, payload);
  }
  if (name == "createSerializableString") {
    return referenceOf(engine, context,
                       engine->mintValueFrame(context,
                                              WorkletsCodec::encodeString(stringArg(runtime, args, count, 0))));
  }
  if (name == "createSerializableNumber") {
    return referenceOf(engine, context,
                       engine->mintValueFrame(context, WorkletsCodec::encodeNumber(numberArg(args, count, 0))));
  }
  if (name == "createSerializableBoolean") {
    return referenceOf(engine, context,
                       engine->mintValueFrame(context, WorkletsCodec::encodeBoolean(boolArg(args, count, 0))));
  }
  if (name == "createSerializableUndefined") {
    return referenceOf(engine, context,
                       engine->mintValueFrame(context, WorkletsCodec::encodeUndefined()));
  }
  if (name == "createSerializableNull") {
    return referenceOf(engine, context, engine->mintValueFrame(context, WorkletsCodec::encodeNull()));
  }
  if (name == "createSerializableBigInt") {
    return referenceOf(engine, context, engine->serializableForBigInt(context, argAt(runtime, args, count, 0)));
  }
  if (name == "createSerializableTurboModuleLike") {
    return referenceOf(
        engine, context,
        engine->mintTurboModuleLike(context, argAt(runtime, args, count, 0),
                                    argAt(runtime, args, count, 1)));
  }
  if (name == "createSerializableObject") {
    std::shared_ptr<NativeSerializable> payload =
        engine->encodeValue(context, argAt(runtime, args, count, 0));
    if (payload != nullptr && count >= 2 && boolArg(args, count, 1)) {
      payload->setShouldPersistRemote(true);
    }
    return referenceOf(engine, context, payload);
  }
  if (name == "createSerializableArray" || name == "createSerializableArrayBuffer" ||
      name == "createSerializableLEGACY") {
    return encodeAsReference(engine, context, argAt(runtime, args, count, 0));
  }
  if (name == "createSerializableMap") {
    jsi::Array keys = argAt(runtime, args, count, 0).isObject()
                          ? argAt(runtime, args, count, 0).getObject(runtime).getArray(runtime)
                          : jsi::Array(runtime, 0);
    jsi::Array vals = argAt(runtime, args, count, 1).isObject()
                          ? argAt(runtime, args, count, 1).getObject(runtime).getArray(runtime)
                          : jsi::Array(runtime, 0);
    const jsi::Value mapVal = constructGlobal(runtime, "Map", nullptr, 0);
    if (!mapVal.isObject()) {
      return jsi::Value::undefined();
    }
    jsi::Object mapObj = mapVal.getObject(runtime);
    jsi::Function setFn = mapObj.getPropertyAsFunction(runtime, "set");
    const size_t n = std::min(keys.size(runtime), vals.size(runtime));
    for (size_t i = 0; i < n; ++i) {
      setFn.callWithThis(runtime, mapObj, keys.getValueAtIndex(runtime, i),
                         vals.getValueAtIndex(runtime, i));
    }
    return encodeAsReference(engine, context, jsi::Value(std::move(mapObj)));
  }
  if (name == "createSerializableSet") {
    jsi::Value setArgs[1] = {argAt(runtime, args, count, 0)};
    return buildAndEncode(engine, context, "Set", setArgs, 1);
  }
  if (name == "createSerializableHostObject") {
    const jsi::Value value = argAt(runtime, args, count, 0);
    if (!value.isObject()) {
      return jsi::Value::undefined();
    }
    const jsi::Object obj = value.getObject(runtime);
    if (obj.isHostObject(runtime)) {
      return referenceOf(engine, context,
                         engine->mintHostObject(context, obj.getHostObject(runtime)));
    }
    return referenceOf(engine, context, engine->mintOpaque(context, obj));
  }
  if (name == "createSerializableError") {
    jsi::Value builtinArgs[1] = {argAt(runtime, args, count, 1)};
    const jsi::Value builtin = constructGlobal(runtime, "Error", builtinArgs, 1);
    if (builtin.isObject()) {
      jsi::Object error = builtin.getObject(runtime);
      error.setProperty(runtime, "name", argAt(runtime, args, count, 0));
      const jsi::Value stack = argAt(runtime, args, count, 2);
      if (stack.isString()) {
        error.setProperty(runtime, "stack", stack);
      }
      return encodeAsReference(engine, context, builtin);
    }
    return jsi::Value::undefined();
  }
  if (name == "createSerializableRegExp") {
    jsi::Value builtinArgs[2] = {argAt(runtime, args, count, 0), argAt(runtime, args, count, 1)};
    return buildAndEncode(engine, context, "RegExp", builtinArgs, 2);
  }
  if (name == "createSerializableArrayBufferView") {
    const std::string typeName = stringArg(runtime, args, count, 0);
    jsi::Value buffer = argAt(runtime, args, count, 1);
    if (typeName.empty() || !buffer.isObject()) {
      return jsi::Value::undefined();
    }
    jsi::Object bufObj = buffer.getObject(runtime);
    if (bufObj.isArrayBuffer(runtime)) {
      jsi::ArrayBuffer ab = bufObj.getArrayBuffer(runtime);
      const size_t totalBytes = ab.size(runtime);
      std::vector<uint8_t> copy(totalBytes);
      if (totalBytes > 0) {
        std::memcpy(copy.data(), ab.data(runtime), totalBytes);
      }
      const size_t byteOffset = static_cast<size_t>(std::max(0.0, numberArg(args, count, 2)));
      const size_t length = static_cast<size_t>(std::max(0.0, numberArg(args, count, 3)));
      return referenceOf(
          engine, context,
          engine->mintArrayBufferView(context, typeName, std::move(copy), byteOffset, length));
    }
    jsi::Value builtinArgs[3] = {
        std::move(buffer), argAt(runtime, args, count, 2), argAt(runtime, args, count, 3)};
    return buildAndEncode(engine, context, typeName.c_str(), builtinArgs, 3);
  }
  if (name == "createSerializableNonWorkletFunction") {
    const jsi::Value value = argAt(runtime, args, count, 0);
    if (!value.isObject() || !value.getObject(runtime).isFunction(runtime)) {
      return jsi::Value::undefined();
    }
    const std::string functionName = stringArg(runtime, args, count, 1);
    jsi::Function fn = value.getObject(runtime).getFunction(runtime);
    const jsi::Value isRemote = fn.getProperty(runtime, "__remoteFunction");
    if (isRemote.isBool() && isRemote.getBool()) {
      return referenceOf(engine, context,
                         engine->serializableForFunction(context, fn, functionName));
    }
    if (fn.isHostFunction(runtime)) {
      return referenceOf(
          engine, context,
          engine->mintHostFunction(context, fn.getHostFunction(runtime), functionName));
    }
    return referenceOf(engine, context,
                       engine->serializableForFunction(context, fn, functionName));
  }
  if (name == "createSerializableWorklet") {
    const jsi::Value value = argAt(runtime, args, count, 0);
    if (!value.isObject()) {
      return jsi::Value::undefined();
    }
    return referenceOf(engine, context,
                       engine->mintWorklet(context, value.getObject(runtime), boolArg(args, count, 1)));
  }
  handled = false;
  return jsi::Value::undefined();
}

}  // namespace

namespace {

// A marker that refers to a payload without owning it. The payload lives in the
// engine's bounded table; the marker only remembers its handle.
class WeakMarkerHostObject final : public jsi::HostObject {
 public:
  WeakMarkerHostObject(uint32_t slot, uint32_t generation) noexcept
      : slot_(slot), generation_(generation) {}

  [[nodiscard]] uint32_t slot() const noexcept { return slot_; }
  [[nodiscard]] uint32_t generation() const noexcept { return generation_; }

  jsi::Value get(jsi::Runtime&, const jsi::PropNameID&) override {
    return jsi::Value::undefined();
  }

 private:
  uint32_t slot_{0};
  uint32_t generation_{0};
};

// Unpackers, weak references, custom serializables, shareables.
jsi::Value dispatchMemory(const EnginePtr& engine, RuntimeContext& context, const std::string& name,
                          const jsi::Value* args, size_t count, bool& handled) {
  jsi::Runtime& runtime = *context.runtime;
  handled = true;
  if (name == "loadUnpackersWithCode") {
    // 6 triples of (code, location, sourceMap) followed by isDev.
    constexpr const char* kUnpackerNames[6] = {"value",          "synchronizable",
                                               "customSerializable", "shareableHost",
                                               "shareableGuest", "remoteFunction"};
    std::vector<std::pair<std::string, std::string>> sources;
    for (uint32_t index = 0; index < 6; ++index) {
      const std::string code = stringArg(runtime, args, count, index * 3);
      if (code.empty()) {
        continue;
      }
      sources.emplace_back(kUnpackerNames[index], code);
    }
    engine->storeUnpackerCode(sources);
    return jsi::Value::undefined();
  }
  if (name == "loadUnpackersWithBytecode") {
    size_t bytes[6] = {0, 0, 0, 0, 0, 0};
    for (uint32_t index = 0; index < 6; ++index) {
      const jsi::Value value = argAt(runtime, args, count, index);
      if (value.isObject() && value.getObject(runtime).isArrayBuffer(runtime)) {
        bytes[index] = value.getObject(runtime).getArrayBuffer(runtime).size(runtime);
      }
    }
    engine->storeUnpackerBytecode(bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5]);
    return jsi::Value::undefined();
  }
  if (name == "createSerializableImport") {
    // Bundle Mode resolves imports against the module registry a bundle installs on
    // the global object; a runtime without one has nothing to resolve.
    const std::string source = stringArg(runtime, args, count, 0);
    const std::string imported = stringArg(runtime, args, count, 1);
    const jsi::Value modules = runtime.global().getProperty(runtime, "__WORKLETS_BUNDLE_MODULES__");
    if (modules.isObject()) {
      const jsi::Value module = modules.getObject(runtime).getProperty(runtime, source.c_str());
      if (module.isObject()) {
        return encodeAsReference(engine, context,
                                 module.getObject(runtime).getProperty(runtime, imported.c_str()));
      }
    }
    return jsi::Value::undefined();
  }
  if (name == "makeWeakSerializableRef") {
    const std::shared_ptr<NativeSerializable> payload =
        engine->resolveReference(context, argAt(runtime, args, count, 0));
    if (payload == nullptr || !payload->hasHandle()) {
      throw jsi::JSError(runtime, "[Worklets] makeWeakSerializableRef expects a serializable.");
    }
    auto marker =
        std::make_shared<WeakMarkerHostObject>(payload->handleSlot(), payload->handleGeneration());
    return jsi::Value(jsi::Object::createFromHostObject(runtime, std::move(marker)));
  }
  if (name == "derefWeakSerializableRef") {
    const jsi::Value marker = argAt(runtime, args, count, 0);
    if (!marker.isObject() || !marker.getObject(runtime).isHostObject(runtime)) {
      return jsi::Value::undefined();
    }
    const std::shared_ptr<jsi::HostObject> host = marker.getObject(runtime).getHostObject(runtime);
    const auto* weak = dynamic_cast<const WeakMarkerHostObject*>(host.get());
    if (weak == nullptr) {
      return jsi::Value::undefined();
    }
    const std::shared_ptr<NativeSerializable> payload =
        engine->lookupSerializable(weak->slot(), weak->generation());
    return referenceOf(engine, context, payload);
  }
  if (name == "createCustomSerializable") {
    return referenceOf(engine, context,
                       engine->mintCustom(context, argAt(runtime, args, count, 0),
                                          static_cast<uint32_t>(numberArg(args, count, 1))));
  }
  if (name == "registerCustomSerializable") {
    const uint32_t typeId = static_cast<uint32_t>(numberArg(args, count, 3));
    const std::shared_ptr<NativeSerializable> determinePayload =
        engine->resolveReference(context, argAt(runtime, args, count, 0));
    const std::shared_ptr<NativeSerializable> packPayload =
        engine->resolveReference(context, argAt(runtime, args, count, 1));
    const std::shared_ptr<NativeSerializable> unpackPayload =
        engine->resolveReference(context, argAt(runtime, args, count, 2));
    if (unpackPayload != nullptr) {
      engine->registerCustomSerializable(typeId, determinePayload, packPayload, unpackPayload);
    }
    android::logInfo("custom serializable registered (type id %u)", typeId);
    return jsi::Value::undefined();
  }
  if (name == "createShareable") {
    // The caller uses the Shareable immediately, so it gets the materialized host or
    // guest object (with its accessors), not a bare reference.
    return engine->materializeSerializable(
        context, engine->mintShareable(context, static_cast<uint32_t>(numberArg(args, count, 0)),
                                       argAt(runtime, args, count, 1), boolArg(args, count, 2),
                                       argAt(runtime, args, count, 3), argAt(runtime, args, count, 4)));
  }
  handled = false;
  return jsi::Value::undefined();
}

}  // namespace

namespace {

// The `runtimeId` of a Worklet Runtime handle produced by createWorkletRuntime.
uint32_t runtimeIdOf(jsi::Runtime& runtime, const jsi::Value& value) {
  if (!value.isObject()) {
    return 0;
  }
  const jsi::Value id = value.getObject(runtime).getProperty(runtime, "runtimeId");
  return id.isNumber() ? static_cast<uint32_t>(id.getNumber()) : 0;
}

// Cross-runtime scheduling.
jsi::Value dispatchScheduling(const EnginePtr& engine, RuntimeContext& context, const std::string& name,
                              const jsi::Value* args, size_t count, bool& handled) {
  jsi::Runtime& runtime = *context.runtime;
  handled = true;
  if (name == "scheduleOnUI") {
    (void)engine->scheduleOnUI(context, argAt(runtime, args, count, 0), argAt(runtime, args, count, 1));
    return jsi::Value::undefined();
  }
  if (name == "runOnUISync") {
    return engine->runOnUISync(context, argAt(runtime, args, count, 0));
  }
  if (name == "scheduleOnRNDirect") {
    const jsi::Value fn = argAt(runtime, args, count, 0);
    const size_t argCount = count > 1 ? count - 1 : 0;
    const jsi::Value* callArgs = argCount > 0 ? args + 1 : nullptr;
    (void)engine->scheduleOnRNDirect(context, fn, callArgs, argCount);
    return jsi::Value::undefined();
  }
  if (name == "scheduleOnRN") {
    (void)engine->scheduleOnRn(context, argAt(runtime, args, count, 0), argAt(runtime, args, count, 1));
    return jsi::Value::undefined();
  }
  if (name == "runOnRNSync") {
    return engine->runOnRnSync(context, argAt(runtime, args, count, 0), argAt(runtime, args, count, 1));
  }
  if (name == "scheduleOnRuntime" || name == "runOnRuntimeAsync") {
    (void)engine->scheduleOnRuntime(context, runtimeIdOf(runtime, argAt(runtime, args, count, 0)),
                                    argAt(runtime, args, count, 1));
    return jsi::Value::undefined();
  }
  if (name == "scheduleOnRuntimeWithId" || name == "runOnRuntimeAsyncWithId") {
    const uint32_t targetId = static_cast<uint32_t>(numberArg(args, count, 0));
    if (!engine->isRuntimeAlive(targetId)) {
      // A job currently running on an aborted runtime may schedule work on its
      // own runtime; the work is dropped without throwing so the running job
      // can finish cleanly.
      if (targetId == context.runtimeId) {
        return jsi::Value::undefined();
      }
      throw jsi::JSError(
          runtime,
          "[Worklets] scheduleOnRuntimeWithId: no worklet runtime found for id " +
              std::to_string(targetId));
    }
    const jsi::Value callArgs = count >= 3 ? argAt(runtime, args, count, 2) : jsi::Value::undefined();
    (void)engine->scheduleOnRuntime(context, targetId, argAt(runtime, args, count, 1), callArgs);
    return jsi::Value::undefined();
  }
  if (name == "runOnRuntimeSync") {
    return engine->runOnRuntimeSync(context, runtimeIdOf(runtime, argAt(runtime, args, count, 0)),
                                    argAt(runtime, args, count, 1));
  }
  if (name == "runOnRuntimeSyncWithId") {
    const uint32_t targetId = static_cast<uint32_t>(numberArg(args, count, 0));
    if (targetId != context.runtimeId && !engine->isRuntimeAlive(targetId)) {
      throw jsi::JSError(
          runtime,
          "[Worklets] runOnRuntimeSyncWithId: no worklet runtime found for id " +
              std::to_string(targetId));
    }
    const jsi::Value callArgs = count >= 3 ? argAt(runtime, args, count, 2) : jsi::Value::undefined();
    return engine->runOnRuntimeSync(context, targetId, argAt(runtime, args, count, 1), callArgs);
  }
  if (name == "handlePromise") {
    // Settles a promise of this runtime: the resolve/reject may be a plain function
    // of this runtime or a function owned by another one.
    const jsi::Value settle = argAt(runtime, args, count, 0);
    const jsi::Value valueArg = argAt(runtime, args, count, 1);
    if (settle.isObject() && settle.getObject(runtime).isFunction(runtime)) {
      jsi::Value argument(runtime, valueArg);
      const std::shared_ptr<NativeSerializable> payload = engine->resolveReference(context, valueArg);
      if (payload != nullptr && payload->payload() != nullptr) {
        bool decoded = false;
        argument = engine->decodePayloadFor(context, *payload->payload(), decoded);
        if (!decoded) {
          argument = jsi::Value::undefined();
        }
      }
      (void)settle.getObject(runtime).getFunction(runtime).call(runtime, argument);
      return jsi::Value::undefined();
    }
    if (settle.isObject()) {
      (void)engine->scheduleOnRn(context, settle, valueArg);
    }
    return jsi::Value::undefined();
  }
  if (name == "reportFatalErrorOnJS") {
    engine->reportFatalError(context, stringArg(runtime, args, count, 0),
                             stringArg(runtime, args, count, 1),
                             stringArg(runtime, args, count, 2));
    return jsi::Value::undefined();
  }
  handled = false;
  return jsi::Value::undefined();
}

}  // namespace

namespace {

// Worklet Runtime creation, aborting, holders and thread identity.
jsi::Value dispatchRuntime(const EnginePtr& engine, RuntimeContext& context, const std::string& name,
                           const jsi::Value* args, size_t count, bool& handled) {
  jsi::Runtime& runtime = *context.runtime;
  handled = true;
  if (name == "createWorkletRuntime") {
    const std::string runtimeName = stringArg(runtime, args, count, 0);
    const uint32_t runtimeId =
        engine->createWorkerRuntime(context, runtimeName, argAt(runtime, args, count, 1),
                                   boolArg(args, count, 4), boolArg(args, count, 5),
                                   boolArg(args, count, 7),
                                   count > 6 && args[6].isBool() ? args[6].getBool() : true);
    struct WorkerFinalizerHostObject final : jsi::HostObject {
      std::weak_ptr<WorkletsEngine> owner;
      uint32_t id;
      WorkerFinalizerHostObject(std::weak_ptr<WorkletsEngine> o, uint32_t rid)
          : owner(std::move(o)), id(rid) {}
      ~WorkerFinalizerHostObject() override {
        if (const std::shared_ptr<WorkletsEngine> eng = owner.lock()) {
          eng->releaseWorkerRuntime(id);
        }
      }
      jsi::Value get(jsi::Runtime&, const jsi::PropNameID&) override {
        return jsi::Value::undefined();
      }
      std::vector<jsi::PropNameID> getPropertyNames(jsi::Runtime&) override { return {}; }
    };
    jsi::Object handle(runtime);
    handle.setProperty(runtime, "name",
                       jsi::String::createFromUtf8(runtime, runtimeName));
    handle.setProperty(runtime, "runtimeId", jsi::Value(static_cast<double>(runtimeId)));
    const std::string repr = "[WorkletRuntime \"" + runtimeName + "\"]";
    handle.setProperty(
        runtime, "toString",
        jsi::Function::createFromHostFunction(
            runtime, jsi::PropNameID::forAscii(runtime, "toString"), 0,
            [repr](jsi::Runtime& rt, const jsi::Value&, const jsi::Value*, size_t) {
              return jsi::Value(jsi::String::createFromUtf8(rt, repr));
            }));
    handle.setProperty(
        runtime, "__nativeRuntime",
        jsi::Object::createFromHostObject(
            runtime, std::make_shared<WorkerFinalizerHostObject>(engine, runtimeId)));
    return jsi::Value(std::move(handle));
  }
  if (name == "abortWorkletRuntime") {
    const uint32_t targetId = static_cast<uint32_t>(numberArg(args, count, 0));
    if (targetId == kUiRuntimeId || targetId == kRnRuntimeId) {
      throw jsi::JSError(runtime, "only Worker Runtimes can be aborted");
    }
    const bool wasAlive = engine->isRuntimeAlive(targetId);
    const bool aborted = engine->abortWorkerRuntime(targetId);
    if (wasAlive && !aborted) {
      throw jsi::JSError(
          runtime, "[Worklets] This Worklet Runtime was not created with `abortable: true`.");
    }
    return jsi::Value(aborted);
  }
  if (name == "isRuntimeAlive") {
    return jsi::Value(engine->isRuntimeAlive(static_cast<uint32_t>(numberArg(args, count, 0))));
  }
  if (name == "getUIRuntimeHolder") {
    return engine->uiRuntimeHolder(context);
  }
  if (name == "getUISchedulerHolder") {
    return engine->uiSchedulerHolder(context);
  }
  if (name == "getCurrentThreadId") {
    return jsi::Value(jsi::String::createFromUtf8(runtime, engine->currentThreadId()));
  }
  handled = false;
  return jsi::Value::undefined();
}

}  // namespace

namespace {

// The payload a Synchronizable/Synchronizable-like argument refers to.
std::shared_ptr<SynchronizableSlot> slotOf(const EnginePtr& engine, RuntimeContext& context,
                                           const jsi::Value& value) {
  const std::shared_ptr<NativeSerializable> payload = engine->resolveReference(context, value);
  if (payload == nullptr || payload->synchronizable() == nullptr) {
    return nullptr;
  }
  return payload->synchronizable();
}

// Synchronizables, feature flags and the diagnostic surface.
jsi::Value dispatchState(const EnginePtr& engine, RuntimeContext& context, const std::string& name,
                         const jsi::Value* args, size_t count, uint32_t runtimeId, bool& handled) {
  jsi::Runtime& runtime = *context.runtime;
  handled = true;
  if (name == "createSynchronizable") {
    // The JS layer decorates the returned object with its own accessors, so it gets
    // the materialized plain object rather than a bare reference.
    return engine->materializeSerializable(
        context, engine->mintSynchronizable(context, argAt(runtime, args, count, 0), boolArg(args, count, 1)));
  }
  if (name == "synchronizableGetDirty" || name == "synchronizableGetBlocking" ||
      name == "synchronizableSetBlocking" || name == "synchronizableSetDirty" ||
      name == "synchronizableLock" || name == "synchronizableUnlock") {
    const std::shared_ptr<SynchronizableSlot> slot = slotOf(engine, context, argAt(runtime, args, count, 0));
    if (slot == nullptr) {
      return jsi::Value::undefined();
    }
    const auto decodeStored = [&](const SynchronizableValue& stored) -> jsi::Value {
      switch (stored.kind) {
        case SynchronizableScalarKind::Number:
          return jsi::Value(stored.numberValue);
        case SynchronizableScalarKind::Bool:
          return jsi::Value(stored.boolValue);
        case SynchronizableScalarKind::HostObject:
          if (stored.hostObject == nullptr) {
            return jsi::Value::undefined();
          }
          return jsi::Value(jsi::Object::createFromHostObject(runtime, stored.hostObject));
        case SynchronizableScalarKind::Frame:
          break;
      }
      if (stored.frame == nullptr) {
        return jsi::Value::undefined();
      }
      bool decoded = false;
      jsi::Value value = engine->decodePayloadFor(context, *stored.frame, decoded);
      return decoded ? std::move(value) : jsi::Value::undefined();
    };
    if (name == "synchronizableGetDirty") {
      return decodeStored(slot->takeDirty());
    }
    if (name == "synchronizableGetBlocking") {
      return decodeStored(slot->read());
    }
    if (name == "synchronizableSetBlocking" || name == "synchronizableSetDirty") {
      const jsi::Value next = argAt(runtime, args, count, 1);
      if (next.isNumber()) {
        slot->writeNumber(next.asNumber());
        return jsi::Value::undefined();
      }
      if (next.isBool()) {
        slot->writeBool(next.getBool());
        return jsi::Value::undefined();
      }
      if (next.isObject() && next.getObject(runtime).isHostObject(runtime)) {
        const std::shared_ptr<jsi::HostObject> hostObj = next.getObject(runtime).getHostObject(runtime);
        if (dynamic_cast<const SerializableRefHostObject*>(hostObj.get()) == nullptr) {
          slot->writeHostObject(hostObj);
          return jsi::Value::undefined();
        }
      }
      if (std::optional<reanimated_core::Frame> plainFrame = context.bridge.encode(runtime, next);
          plainFrame.has_value()) {
        slot->write(std::make_shared<const reanimated_core::Frame>(std::move(*plainFrame)));
        return jsi::Value::undefined();
      }
      const std::shared_ptr<NativeSerializable> encoded = engine->encodeEphemeralValue(context, next);
      if (encoded != nullptr && encoded->payload() != nullptr) {
        slot->write(encoded->payload(), encoded);
      }
      return jsi::Value::undefined();
    }
    if (name == "synchronizableLock") {
      return jsi::Value(slot->lock());
    }
    slot->unlock();
    return jsi::Value::undefined();
  }
  if (name == "getStaticFeatureFlag") {
    return jsi::Value(engine->staticFlag(stringArg(runtime, args, count, 0)));
  }
  if (name == "getDynamicFeatureFlag") {
    return jsi::Value(engine->dynamicFlag(stringArg(runtime, args, count, 0)));
  }
  if (name == "setDynamicFeatureFlag") {
    engine->setDynamicFlag(stringArg(runtime, args, count, 0), boolArg(args, count, 1));
    return jsi::Value::undefined();
  }
  if (name == "toggleSlowAnimationsOnUIRuntime") {
    return jsi::Value(engine->toggleSlowAnimations());
  }
  if (name == "__debugStats") {
    jsi::Object stats(runtime);
    stats.setProperty(runtime, "runtimeId", jsi::Value(static_cast<double>(runtimeId)));
    stats.setProperty(runtime, "uiRunning", jsi::Value(engine->isRuntimeAlive(2)));
    stats.setProperty(runtime, "rnRunning", jsi::Value(engine->isRuntimeAlive(1)));
    stats.setProperty(runtime, "workletInvocations",
                      jsi::Value(static_cast<double>(context.workletInvocations)));
    stats.setProperty(runtime, "workletCompiles",
                      jsi::Value(static_cast<double>(context.workletCompiles)));
    return jsi::Value(std::move(stats));
  }
  handled = false;
  return jsi::Value::undefined();
}

}  // namespace

// --- the router -------------------------------------------------------------

jsi::Value WorkletsProxy::dispatchCall(const std::shared_ptr<WorkletsEngine>& engine,
                                       uint32_t runtimeId,
                                       RuntimeContext& context,
                                       const std::string& name,
                                       const jsi::Value* args,
                                       size_t count) {
  reanimated_core::assertNoCoreLockHeldForJsi();
  bool handled = false;
  jsi::Value result = dispatchFactory(engine, context, name, args, count, handled);
  if (handled) {
    return result;
  }
  result = dispatchMemory(engine, context, name, args, count, handled);
  if (handled) {
    return result;
  }
  result = dispatchScheduling(engine, context, name, args, count, handled);
  if (handled) {
    return result;
  }
  result = dispatchRuntime(engine, context, name, args, count, handled);
  if (handled) {
    return result;
  }
  result = dispatchState(engine, context, name, args, count, runtimeId, handled);
  if (handled) {
    return result;
  }
  // get() only hands out names that are in methodNames(), so reaching this point is
  // a programming error rather than a caller error.
  RW_UNREACHABLE();
}

}  // namespace rnw
