#include "ReanimatedProxy.h"

#include <algorithm>
#include <cstdio>
#include <optional>
#include <utility>

#include "reanimated_core/Assert.h"
#include "reanimated_core/ThreadSafety.h"

namespace rnr {

namespace {

thread_local std::function<void(uint64_t)>* tlActiveMapperDispatcher = nullptr;

namespace jsi = facebook::jsi;
using reanimated_core::PropList;
using reanimated_core::PropMap;
using reanimated_core::PropValue;
using reanimated_core::ViewHandle;
namespace rc = reanimated_core::reanimated;

// The published surface: `ReanimatedModuleProxy` plus the imperative operations and
// the diagnostics this bridge adds.
const std::vector<const char*> kMethodNames = {
    "registerEventHandler",
    "unregisterEventHandler",
    "getViewProp",
    "isSensorAvailable",
    "registerSensor",
    "unregisterSensor",
    "getStaticFeatureFlag",
    "setDynamicFeatureFlag",
    "subscribeForKeyboardEvents",
    "unsubscribeFromKeyboardEvents",
    "configureLayoutAnimationBatch",
    "setShouldAnimateExitingForTag",
    "setViewStyle",
    "setCSSEventHandler",
    "markNodeAsRemovable",
    "unmarkNodeAsRemovable",
    "registerCSSKeyframes",
    "unregisterCSSKeyframes",
    "applyCSSAnimations",
    "unregisterCSSAnimations",
    "runCSSTransition",
    "unregisterCSSTransition",
    "getSettledUpdates",
    "hasPendingSettledUpdates",
    "registerPseudoStyles",
    "unregisterPseudoStyles",
    "measure",
    "scrollTo",
    "dispatchCommand",
    "onFrameTick",
    "droppedStaleCount",
    "registerUiMapper",
    "markUiMapperDirty",
    "unregisterUiMapper",
    "runUiFrameTick",
    "flushViewOverlay",
};

// --- JSON of a prop value ---------------------------------------------------
//
// The adapter's only channel to Java is a string: one bounded JSON document per
// view, parsed by `ReanimatedUiOperations`. Building it here keeps the JNI surface
// to primitives and strings, which is what makes it checkable.

void appendJson(const PropValue& value, std::string& out) {
  const auto kind = static_cast<uint8_t>(value.data.index());
  switch (kind) {
    case 0:  // monostate
      out += "null";
      return;
    case 1:  // bool
      out += std::get<bool>(value.data) ? "true" : "false";
      return;
    case 2: {  // double
      char buffer[32];
      const int written = std::snprintf(buffer, sizeof(buffer), "%.17g", std::get<double>(value.data));
      if (written > 0) {
        out.append(buffer, static_cast<size_t>(written));
      }
      return;
    }
    case 3: {  // string
      out += '"';
      for (const char character : std::get<std::string>(value.data)) {
        if (character == '"' || character == '\\') {
          out += '\\';
        }
        out += character;
      }
      out += '"';
      return;
    }
    case 4: {  // list
      out += '[';
      bool first = true;
      for (const PropValue& element : std::get<PropList>(value.data)) {
        if (!first) {
          out += ',';
        }
        first = false;
        appendJson(element, out);
      }
      out += ']';
      return;
    }
    case 5: {  // map
      out += '{';
      bool first = true;
      for (const auto& entry : std::get<PropMap>(value.data)) {
        if (!first) {
          out += ',';
        }
        first = false;
        out += '"';
        out += entry.first;
        out += "\":";
        appendJson(entry.second, out);
      }
      out += '}';
      return;
    }
    default:
      out += "null";
      return;
  }
}

std::string jsonOf(const PropMap& props) {
  std::string out;
  // Bound: kMaxOverlayBatchSize props per view, each at most a few hundred bytes.
  out.reserve(256);
  PropValue value{props};
  appendJson(value, out);
  return out;
}

std::string jsonOf(const PropList& args) {
  std::string out;
  PropValue value{args};
  appendJson(value, out);
  return out;
}

// Reads a numeric property of a JS object, or `fallback` when absent.
double numberProperty(jsi::Runtime& runtime, const jsi::Object& object, const char* name,
                      double fallback) {
  const jsi::Value value = object.getProperty(runtime, name);
  return value.isNumber() ? value.getNumber() : fallback;
}

int32_t intProperty(jsi::Runtime& runtime, const jsi::Object& object, const char* name,
                    int32_t fallback) {
  const jsi::Value value = object.getProperty(runtime, name);
  return value.isNumber() ? static_cast<int32_t>(value.getNumber()) : fallback;
}

// A view tag or a shadow-node wrapper: both identify a view.
int32_t viewTagOf(jsi::Runtime& runtime, const jsi::Value& value) {
  if (value.isNumber()) {
    return static_cast<int32_t>(value.getNumber());
  }
  if (!value.isObject()) {
    return -1;
  }
  const jsi::Object object = value.getObject(runtime);
  const jsi::Value tag = object.getProperty(runtime, "tag");
  if (tag.isNumber()) {
    return static_cast<int32_t>(tag.getNumber());
  }
  const jsi::Value nativeTag = object.getProperty(runtime, "nativeTag");
  return nativeTag.isNumber() ? static_cast<int32_t>(nativeTag.getNumber()) : -1;
}

// Converts a JS style/props object into the core's PropMap. Only flat primitives and
// one level of array/object nesting are taken, which is what a style object is.
bool readPropValue(jsi::Runtime& runtime, const jsi::Value& value, PropValue& out, uint32_t depth) {
  if (depth > 3) {
    return false;
  }
  if (value.isUndefined() || value.isNull()) {
    out = PropValue(nullptr);
    return true;
  }
  if (value.isBool()) {
    out = PropValue(value.getBool());
    return true;
  }
  if (value.isNumber()) {
    out = PropValue(value.getNumber());
    return true;
  }
  if (value.isString()) {
    out = PropValue(value.getString(runtime).utf8(runtime));
    return true;
  }
  if (value.isObject()) {
    const jsi::Object object = value.getObject(runtime);
    if (object.isArray(runtime)) {
      const jsi::Array array = object.getArray(runtime);
      PropList list;
      const size_t count = std::min<size_t>(array.size(runtime),
                                            reanimated_core::kFrameMaxContainerEntries);
      list.reserve(count);
      for (size_t index = 0; index < count; ++index) {
        PropValue element;
        if (!readPropValue(runtime, array.getValueAtIndex(runtime, index), element, depth + 1)) {
          return false;
        }
        list.push_back(std::move(element));
      }
      out = PropValue(std::move(list));
      return true;
    }
    const jsi::Array names = object.getPropertyNames(runtime);
    const size_t nameCount = std::min<size_t>(names.size(runtime),
                                              reanimated_core::kFrameMaxContainerEntries);
    PropMap map;
    for (size_t index = 0; index < nameCount; ++index) {
      const jsi::Value name = names.getValueAtIndex(runtime, index);
      if (!name.isString()) {
        continue;
      }
      PropValue property;
      if (!readPropValue(runtime, object.getProperty(runtime, name.getString(runtime)), property,
                         depth + 1)) {
        return false;
      }
      map.emplace(name.getString(runtime).utf8(runtime), std::move(property));
    }
    out = PropValue(std::move(map));
    return true;
  }
  return false;
}

}  // namespace

// --- FabricAdapter ----------------------------------------------------------

void FabricAdapter::applyPropsOverlay(
    const std::vector<std::pair<ViewHandle, PropMap>>& batch) {
  propsBatches_.fetch_add(1, std::memory_order_acq_rel);
  // One posted job per batch, not per view: the main thread applies the whole batch
  // in the order the overlay flushed it.
  std::vector<std::pair<int32_t, std::string>> encoded;
  encoded.reserve(batch.size());
  for (const auto& entry : batch) {
    if (!entry.first.valid()) {
      continue;
    }
    encoded.emplace_back(entry.first.tag, jsonOf(entry.second));
    if (encoded.size() >= reanimated_core::kMaxOverlayBatchSize) {
      break;
    }
  }
  if (encoded.empty()) {
    return;
  }
  (void)queue_.push([encoded = std::move(encoded)]() {
    for (const auto& entry : encoded) {
      (void)platform::JavaBridge::shared().updateViewProps(entry.first, entry.second);
    }
  });
  (void)platform::JavaBridge::shared().postToMainQueue(0);
}

void FabricAdapter::scheduleFrame() {
  frameRequests_.fetch_add(1, std::memory_order_acq_rel);
  (void)platform::JavaBridge::shared().postToMainQueue(0);
}

reanimated_core::MeasuredRect FabricAdapter::measure(int32_t viewTag) {
  measurements_.fetch_add(1, std::memory_order_acq_rel);
  reanimated_core::MeasuredRect rect;
  // Measuring must answer synchronously (the published API returns the dimensions).
  // The calling thread is the JS thread: it waits on the bounded rendezvous while
  // the Java side runs the measurement on the UI queue, so the UI thread is never
  // the one blocking.
  double values[6] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
  if (!platform::JavaBridge::shared().measureView(viewTag, values)) {
    return rect;
  }
  rect.x = values[0];
  rect.y = values[1];
  rect.width = values[2];
  rect.height = values[3];
  rect.pageX = values[4];
  rect.pageY = values[5];
  rect.ok = true;
  return rect;
}

void FabricAdapter::scrollTo(int32_t viewTag, double x, double y, bool animated) {
  (void)queue_.push([viewTag, x, y, animated]() {
    (void)platform::JavaBridge::shared().scrollView(viewTag, x, y, animated);
  });
  (void)platform::JavaBridge::shared().postToMainQueue(0);
}

void FabricAdapter::dispatchCommand(int32_t viewTag, const std::string& commandName,
                                    const PropList& args) {
  commands_.fetch_add(1, std::memory_order_acq_rel);
  std::string encoded = jsonOf(args);
  (void)queue_.push([viewTag, commandName, encoded = std::move(encoded)]() {
    (void)platform::JavaBridge::shared().dispatchCommand(viewTag, commandName, encoded);
  });
  (void)platform::JavaBridge::shared().postToMainQueue(0);
}

void FabricAdapter::removeDetachedView(int32_t viewTag) {
  removedViews_.fetch_add(1, std::memory_order_acq_rel);
  (void)queue_.push([viewTag]() { (void)platform::JavaBridge::shared().removeView(viewTag); });
  (void)platform::JavaBridge::shared().postToMainQueue(0);
}

// --- ReanimatedProxy --------------------------------------------------------

ReanimatedProxy::ReanimatedProxy() = default;

const std::vector<const char*>& ReanimatedProxy::methodNames() {
  return kMethodNames;
}

double ReanimatedProxy::onFrameTick(double nowMs) RW_EXCLUDES(engineMu_) {
  reanimated_core::assertNoCoreLockHeldForJsi();
  const rc::FrameTickSummary summary = engine_.onFrameTick(nowMs);
  return static_cast<double>(summary.viewsFlushed);
}

uint32_t ReanimatedProxy::drainMainQueue() {
  return mainQueue_.drain(kMaxDrainSteps);
}

jsi::Value ReanimatedProxy::get(jsi::Runtime& runtime, const jsi::PropNameID& name) {
  reanimated_core::assertNoCoreLockHeldForJsi();
  const std::string key = name.utf8(runtime);
  const std::vector<const char*>& names = methodNames();
  if (std::find(names.begin(), names.end(), key) == names.end()) {
    return jsi::Value::undefined();
  }
  ReanimatedProxy* self = this;
  return jsi::Value(jsi::Function::createFromHostFunction(
      runtime, jsi::PropNameID::forUtf8(runtime, key), 0,
      [self, key](jsi::Runtime& rt, const jsi::Value&, const jsi::Value* args, size_t count) {
        return self->dispatch(rt, key, args, count);
      }));
}

void ReanimatedProxy::set(jsi::Runtime& runtime, const jsi::PropNameID& name,
                          const jsi::Value& value) {
  (void)value;
  throw jsi::JSError(runtime, "__reanimatedModuleProxy." + name.utf8(runtime) + " is read-only");
}

std::vector<jsi::PropNameID> ReanimatedProxy::getPropertyNames(jsi::Runtime& runtime) {
  reanimated_core::assertNoCoreLockHeldForJsi();
  std::vector<jsi::PropNameID> properties;
  const std::vector<const char*>& names = methodNames();
  properties.reserve(names.size());
  for (const char* name : names) {
    properties.push_back(jsi::PropNameID::forAscii(runtime, name));
  }
  return properties;
}

jsi::Value ReanimatedProxy::dispatch(jsi::Runtime& runtime, const std::string& name,
                                    const jsi::Value* args, size_t count) {
  reanimated_core::assertNoCoreLockHeldForJsi();
  const auto argument = [&runtime, args, count](size_t index) {
    return index < count ? jsi::Value(runtime, args[index]) : jsi::Value::undefined();
  };
  const auto numberAt = [&argument](size_t index) {
    const jsi::Value value = argument(index);
    return value.isNumber() ? value.getNumber() : 0.0;
  };
  const auto flagAt = [&argument](size_t index) {
    const jsi::Value value = argument(index);
    return value.isBool() && value.getBool();
  };
  const auto stringAt = [&runtime, &argument](size_t index) {
    const jsi::Value value = argument(index);
    return value.isString() ? value.getString(runtime).utf8(runtime) : std::string();
  };

  // --- event handlers, sensors, keyboard -----------------------------------
  if (name == "registerEventHandler") {
    if (eventHandlers_.size() >= kMaxEventHandlers) {
      platform::logWarn("registerEventHandler: registry full");
      return jsi::Value(-1);
    }
    const uint32_t id = nextEventHandlerId_++;
    eventHandlers_.emplace(id, stringAt(1));
    return jsi::Value(static_cast<double>(id));
  }
  if (name == "unregisterEventHandler") {
    (void)eventHandlers_.erase(static_cast<uint32_t>(numberAt(0)));
    return jsi::Value::undefined();
  }
  if (name == "getViewProp") {
    const int32_t viewTag = static_cast<int32_t>(numberAt(0));
    const std::string propName = stringAt(1);
    std::string propValue;
    const bool found =
        viewTag >= 0 && !propName.empty() &&
        platform::JavaBridge::shared().getViewProp(viewTag, propName, propValue);
    const jsi::Function promise = runtime.global().getPropertyAsFunction(runtime, "Promise");
    const jsi::Function resolve = promise.getPropertyAsFunction(runtime, "resolve");
    if (!found) {
      return resolve.call(runtime, jsi::Value::null());
    }
    return resolve.call(runtime, jsi::String::createFromUtf8(runtime, propValue));
  }
  if (name == "isSensorAvailable") {
    return jsi::Value(false);
  }
  if (name == "registerSensor") {
    if (sensors_.size() >= kMaxSensors) {
      return jsi::Value(-1);
    }
    const uint32_t id = nextSensorId_++;
    sensors_.emplace(id, static_cast<int32_t>(numberAt(0)));
    return jsi::Value(static_cast<double>(id));
  }
  if (name == "unregisterSensor") {
    (void)sensors_.erase(static_cast<uint32_t>(numberAt(0)));
    return jsi::Value::undefined();
  }
  if (name == "subscribeForKeyboardEvents") {
    if (keyboardListeners_.size() >= kMaxKeyboardListeners) {
      return jsi::Value(-1);
    }
    const uint32_t id = nextKeyboardListenerId_++;
    keyboardListeners_.emplace(id, 1);
    return jsi::Value(static_cast<double>(id));
  }
  if (name == "unsubscribeFromKeyboardEvents") {
    (void)keyboardListeners_.erase(static_cast<uint32_t>(numberAt(0)));
    return jsi::Value::undefined();
  }

  // --- flags ---------------------------------------------------------------
  if (name == "getStaticFeatureFlag") {
    // No static build-time flag of this module is enabled in a clean build.
    return jsi::Value(false);
  }
  if (name == "setDynamicFeatureFlag") {
    dynamicFlags_[stringAt(0)] = flagAt(1);
    return jsi::Value::undefined();
  }

  // --- layout animations ---------------------------------------------------
  if (name == "configureLayoutAnimationBatch") {
    const jsi::Value batchValue = argument(0);
    if (!batchValue.isObject() || !batchValue.getObject(runtime).isArray(runtime)) {
      return jsi::Value::undefined();
    }
    const jsi::Array batch = batchValue.getObject(runtime).getArray(runtime);
    const size_t itemCount = std::min<size_t>(batch.size(runtime),
                                              static_cast<size_t>(kMaxCssKeyframes) *
                                                  reanimated_core::kMaxOverlayBatchSize);
    for (size_t index = 0; index < itemCount; ++index) {
      const jsi::Value itemValue = batch.getValueAtIndex(runtime, index);
      if (!itemValue.isObject()) {
        continue;
      }
      const jsi::Object item = itemValue.getObject(runtime);
      const int32_t viewTag = intProperty(runtime, item, "viewTag", -1);
      if (viewTag < 0) {
        continue;
      }
      const int32_t type = intProperty(runtime, item, "type", 0);
      const double nowMs = platform::nowMs();
      switch (type) {
        case 1:  // entering
          (void)engine_.layout().mountView(viewTag, true, nowMs, 300.0);
          break;
        case 2:  // exiting
          (void)engine_.layout().startExiting(viewTag, nowMs, 300.0);
          break;
        case 3:  // layout
          (void)engine_.layout().startLayoutTransition(viewTag, nowMs, 300.0);
          break;
        default:
          (void)engine_.layout().mountView(viewTag, false, nowMs, 0.0);
          break;
      }
    }
    return jsi::Value::undefined();
  }
  if (name == "setShouldAnimateExitingForTag") {
    animateExitingByTag_[static_cast<int32_t>(numberAt(0))] = flagAt(1);
    return jsi::Value::undefined();
  }

  // --- overlay / CSS -------------------------------------------------------
  if (name == "setViewStyle") {
    const int32_t viewTag = static_cast<int32_t>(numberAt(0));
    const jsi::Value styleValue = argument(1);
    if (viewTag < 0 || !styleValue.isObject()) {
      return jsi::Value::undefined();
    }
    PropMap props;
    PropValue raw;
    if (readPropValue(runtime, styleValue, raw, 0) &&
        raw.data.index() == 5) {
      props = std::get<PropMap>(raw.data);
    }
    const ViewHandle handle = engine_.overlay().mountView(viewTag);
    (void)engine_.overlay().stageProps(handle, std::move(props));
    return jsi::Value::undefined();
  }
  if (name == "setCSSEventHandler") {
    // CSS events are dispatched by the JS layer of this rewrite; nothing to keep.
    return jsi::Value::undefined();
  }
  if (name == "markNodeAsRemovable") {
    const int32_t viewTag = viewTagOf(runtime, argument(0));
    if (viewTag >= 0) {
      (void)engine_.layout().mountView(viewTag, false, platform::nowMs(), 0.0);
    }
    return jsi::Value::undefined();
  }
  if (name == "unmarkNodeAsRemovable") {
    const int32_t viewTag = static_cast<int32_t>(numberAt(0));
    if (viewTag >= 0) {
      (void)engine_.layout().unmountDirect(viewTag);
    }
    return jsi::Value::undefined();
  }
  if (name == "registerCSSKeyframes") {
    if (cssKeyframes_.size() >= kMaxCssKeyframes) {
      platform::logWarn("registerCSSKeyframes: registry full");
      return jsi::Value::undefined();
    }
    cssKeyframes_[stringAt(0)] = true;
    return jsi::Value::undefined();
  }
  if (name == "unregisterCSSKeyframes") {
    (void)cssKeyframes_.erase(stringAt(0));
    return jsi::Value::undefined();
  }
  if (name == "applyCSSAnimations") {
    // Keyframe interpolation happens in the JS layer; the native CSS engine owns
    // transitions, which `runCSSTransition` starts.
    return jsi::Value::undefined();
  }
  if (name == "unregisterCSSAnimations" || name == "unregisterCSSTransition" ||
      name == "unregisterPseudoStyles") {
    const int32_t viewTag = static_cast<int32_t>(numberAt(0));
    if (viewTag >= 0) {
      (void)engine_.css().removeView(viewTag);
      (void)engine_.overlay().unmountView(viewTag);
    }
    return jsi::Value::undefined();
  }
  if (name == "runCSSTransition") {
    const int32_t viewTag = viewTagOf(runtime, argument(0));
    const jsi::Value configValue = argument(1);
    if (viewTag < 0 || !configValue.isObject()) {
      return jsi::Value::undefined();
    }
    const jsi::Object config = configValue.getObject(runtime);
    rc::CssTransitionSpec spec;
    spec.view = ViewHandle{viewTag, 1};
    spec.property = "opacity";
    const jsi::Value propertyValue = config.getProperty(runtime, "property");
    if (propertyValue.isString()) {
      spec.property = propertyValue.getString(runtime).utf8(runtime);
    }
    spec.initialValue = numberProperty(runtime, config, "initialValue", 0.0);
    spec.targetValue = numberProperty(runtime, config, "targetValue", 1.0);
    spec.durationMs = numberProperty(runtime, config, "durationMs", 300.0);
    spec.delayMs = numberProperty(runtime, config, "delayMs", 0.0);
    (void)engine_.css().startOrInterruptTransition(spec, platform::nowMs());
    return jsi::Value::undefined();
  }
  if (name == "getSettledUpdates") {
    return jsi::Value(jsi::Array(runtime, 0));
  }
  if (name == "hasPendingSettledUpdates") {
    return jsi::Value(false);
  }
  if (name == "registerPseudoStyles") {
    return jsi::Value::undefined();
  }

  // --- imperative view operations ------------------------------------------
  if (name == "measure") {
    const int32_t viewTag = viewTagOf(runtime, argument(0));
    if (viewTag < 0) {
      return jsi::Value::null();
    }
    const reanimated_core::MeasuredRect rect = adapter_.measure(viewTag);
    if (!rect.ok) {
      return jsi::Value::null();
    }
    jsi::Object result(runtime);
    result.setProperty(runtime, "x", jsi::Value(rect.x));
    result.setProperty(runtime, "y", jsi::Value(rect.y));
    result.setProperty(runtime, "width", jsi::Value(rect.width));
    result.setProperty(runtime, "height", jsi::Value(rect.height));
    result.setProperty(runtime, "pageX", jsi::Value(rect.pageX));
    result.setProperty(runtime, "pageY", jsi::Value(rect.pageY));
    return jsi::Value(std::move(result));
  }
  if (name == "scrollTo") {
    const int32_t viewTag = viewTagOf(runtime, argument(0));
    if (viewTag >= 0) {
      adapter_.scrollTo(viewTag, numberAt(1), numberAt(2), flagAt(3));
    }
    return jsi::Value::undefined();
  }
  if (name == "dispatchCommand") {
    const int32_t viewTag = viewTagOf(runtime, argument(0));
    if (viewTag >= 0) {
      PropList commandArgs;
      PropValue raw;
      if (readPropValue(runtime, argument(2), raw, 0) && raw.data.index() == 4) {
        commandArgs = std::get<PropList>(raw.data);
      }
      adapter_.dispatchCommand(viewTag, stringAt(1), commandArgs);
    }
    return jsi::Value::undefined();
  }
  if (name == "onFrameTick") {
    return jsi::Value(onFrameTick(numberAt(0)));
  }
  if (name == "droppedStaleCount") {
    return jsi::Value(static_cast<double>(engine_.overlay().stats().droppedStaleCount));
  }
  if (name == "registerUiMapper") {
    const uint64_t scopeId = static_cast<uint64_t>(std::max(0.0, numberAt(0)));
    const int32_t priority = static_cast<int32_t>(numberAt(1));
    auto slot = std::make_shared<uint64_t>(0);
    const uint64_t id = engine_.mappers().registerMapper(scopeId, priority, [slot]() {
      if (tlActiveMapperDispatcher != nullptr && *slot != 0) {
        (*tlActiveMapperDispatcher)(*slot);
      }
    });
    *slot = id;
    return jsi::Value(static_cast<double>(id));
  }
  if (name == "markUiMapperDirty") {
    const uint64_t id = static_cast<uint64_t>(std::max(0.0, numberAt(0)));
    return jsi::Value(engine_.mappers().markDirty(id));
  }
  if (name == "unregisterUiMapper") {
    const uint64_t id = static_cast<uint64_t>(std::max(0.0, numberAt(0)));
    return jsi::Value(engine_.mappers().stopMapper(id));
  }
  if (name == "runUiFrameTick") {
    const double nowMs = numberAt(0);
    const jsi::Value dispatcherVal = argument(1);
    if (dispatcherVal.isObject() && dispatcherVal.getObject(runtime).isFunction(runtime)) {
      const jsi::Function dispatcher = dispatcherVal.getObject(runtime).getFunction(runtime);
      std::function<void(uint64_t)> invoke = [&](uint64_t mapperId) {
        reanimated_core::assertNoCoreLockHeldForJsi();
        (void)dispatcher.call(runtime, jsi::Value(static_cast<double>(mapperId)));
      };
      std::function<void(uint64_t)>* previous = tlActiveMapperDispatcher;
      tlActiveMapperDispatcher = &invoke;
      const double flushed = onFrameTick(nowMs);
      tlActiveMapperDispatcher = previous;
      return jsi::Value(flushed);
    }
    return jsi::Value(onFrameTick(nowMs));
  }
  if (name == "flushViewOverlay") {
    reanimated_core::assertNoCoreLockHeldForJsi();
    const size_t flushed = engine_.overlay().flushToAdapter(adapter_);
    return jsi::Value(static_cast<double>(flushed));
  }
  return jsi::Value::undefined();
}

}  // namespace rnr
