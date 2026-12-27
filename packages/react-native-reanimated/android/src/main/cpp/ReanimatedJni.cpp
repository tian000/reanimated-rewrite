#include <dlfcn.h>
#include <jni.h>

#include <jsi/jsi.h>

#include <memory>
#include <mutex>

#include "ReanimatedPlatform.h"
#include "ReanimatedProxy.h"
#include "reanimated_core/Assert.h"
#include "reanimated_core/ThreadSafety.h"

// JNI entry points of the Reanimated module (P3, P5, P7).
//
// Install order, driven from Java's `installTurboModule`:
//   1. nativeCreateEngine - on the JS thread: build the proxy (engine + adapter).
//   2. nativeInstallProxy - on the JS thread: install `__reanimatedModuleProxy`.
// The main-thread drain serves the adapter's posted Fabric operations.

namespace {

using rnr::ReanimatedProxy;

std::mutex gProxyMutex;
std::shared_ptr<ReanimatedProxy> gProxy;

}  // namespace
namespace {

// The live proxy, or nullptr when nothing is installed.
std::shared_ptr<ReanimatedProxy> liveProxy() {
  std::lock_guard<std::mutex> guard(gProxyMutex);
  return gProxy;
}

void releaseProxy() {
  std::shared_ptr<ReanimatedProxy> proxy;
  {
    std::lock_guard<std::mutex> guard(gProxyMutex);
    proxy = std::move(gProxy);
    gProxy.reset();
  }
}

}  // namespace

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void* /*reserved*/) {
  JNIEnv* environment = nullptr;
  if (vm->GetEnv(reinterpret_cast<void**>(&environment), JNI_VERSION_1_6) != JNI_OK ||
      environment == nullptr) {
    return JNI_ERR;
  }
  jclass moduleClass =
      environment->FindClass("com/reanimatedrewrite/reanimated/ReanimatedModule");
  jclass uiOperationsClass =
      environment->FindClass("com/reanimatedrewrite/reanimated/ReanimatedUiOperations");
  if (moduleClass == nullptr || uiOperationsClass == nullptr) {
    environment->ExceptionClear();
    rnr::platform::logError("JNI_OnLoad: a Reanimated Java class was not found");
    return JNI_ERR;
  }
  rnr::platform::JavaBridge::shared().initialize(vm, moduleClass, uiOperationsClass);
  environment->DeleteLocalRef(moduleClass);
  environment->DeleteLocalRef(uiOperationsClass);
  return JNI_VERSION_1_6;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_reanimatedrewrite_reanimated_ReanimatedModule_nativeCreateEngine(JNIEnv*, jobject,
                                                                         jlong jsiRuntimePtr) {
  if (jsiRuntimePtr == 0) {
    return JNI_FALSE;
  }
  reanimated_core::assertNoCoreLockHeldForJsi();
  std::lock_guard<std::mutex> guard(gProxyMutex);
  if (gProxy != nullptr) {
    return JNI_TRUE;
  }
  gProxy = std::make_shared<ReanimatedProxy>();
  return JNI_TRUE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_reanimatedrewrite_reanimated_ReanimatedModule_nativeInstallProxy(JNIEnv*, jobject,
                                                                         jlong jsiRuntimePtr) {
  if (jsiRuntimePtr == 0) {
    return JNI_FALSE;
  }
  reanimated_core::assertNoCoreLockHeldForJsi();
  const std::shared_ptr<ReanimatedProxy> proxy = liveProxy();
  if (proxy == nullptr) {
    return JNI_FALSE;
  }
  auto* runtime = reinterpret_cast<facebook::jsi::Runtime*>(jsiRuntimePtr);
  runtime->global().setProperty(
      *runtime, "__reanimatedModuleProxy",
      facebook::jsi::Object::createFromHostObject(*runtime, proxy));
  rnr::platform::logInfo("installed __reanimatedModuleProxy");
  // If the UI runtime was already created before nativeInstallProxy ran,
  // install __reanimatedModuleProxy and UI hooks on it now.
  extern void rnreanimated_install_on_ui(void* jsiRuntime);
  using WithUiRuntimeFn = void (*)(void (*)(void*, void*), void*);
  void* lib = dlopen("librnworklets.so", RTLD_NOLOAD | RTLD_LAZY);
  if (lib == nullptr) {
    lib = dlopen("librnworklets.so", RTLD_LAZY);
  }
  WithUiRuntimeFn withUi = nullptr;
  if (lib != nullptr) {
    withUi = reinterpret_cast<WithUiRuntimeFn>(dlsym(lib, "rnworklets_with_ui_runtime"));
  }
  if (withUi == nullptr) {
    withUi = reinterpret_cast<WithUiRuntimeFn>(dlsym(RTLD_DEFAULT, "rnworklets_with_ui_runtime"));
  }
  if (withUi != nullptr) {
    withUi([](void* uiRt, void*) { rnreanimated_install_on_ui(uiRt); }, nullptr);
  }
  return JNI_TRUE;
}

namespace {
std::atomic<facebook::jsi::Runtime*> gUiRuntime{nullptr};

struct ExitingSnapshot {
  double x{0.0};
  double y{0.0};
  double width{0.0};
  double height{0.0};
  double opacity{1.0};
};
std::mutex gExitingMu;
std::unordered_map<int32_t, ExitingSnapshot> gExitingSnapshots;
}  // namespace

extern "C" __attribute__((visibility("default"))) void rnreanimated_install_on_ui(
    void* jsiRuntime) {
  if (jsiRuntime == nullptr) {
    return;
  }
  auto* runtime = static_cast<facebook::jsi::Runtime*>(jsiRuntime);
  gUiRuntime.store(runtime, std::memory_order_release);
  const std::shared_ptr<ReanimatedProxy> proxy = liveProxy();
  if (proxy == nullptr) {
    return;
  }
  runtime->global().setProperty(
      *runtime, "__reanimatedModuleProxy",
      facebook::jsi::Object::createFromHostObject(*runtime, proxy));
  // Install UI-runtime animation clock and prop-update hooks expected by
  // Reanimated worklets and the upstream ReJest test runner.
  runtime->global().setProperty(
      *runtime, "_getAnimationTimestamp",
      facebook::jsi::Function::createFromHostFunction(
          *runtime, facebook::jsi::PropNameID::forAscii(*runtime, "_getAnimationTimestamp"), 0,
          [](facebook::jsi::Runtime&, const facebook::jsi::Value&, const facebook::jsi::Value*,
             size_t) { return facebook::jsi::Value(rnr::platform::nowMs()); }));
  const facebook::jsi::Value existingNativeRaf =
      runtime->global().getProperty(*runtime, "__nativeRequestAnimationFrame");
  if (!existingNativeRaf.isObject() || !existingNativeRaf.getObject(*runtime).isFunction(*runtime)) {
    const facebook::jsi::Value raf = runtime->global().getProperty(*runtime, "requestAnimationFrame");
    if (raf.isObject() && raf.getObject(*runtime).isFunction(*runtime)) {
      runtime->global().setProperty(*runtime, "__nativeRequestAnimationFrame", raf);
    }
  }
  runtime->global().setProperty(
      *runtime, "_updateProps",
      facebook::jsi::Function::createFromHostFunction(
          *runtime, facebook::jsi::PropNameID::forAscii(*runtime, "_updateProps"), 1,
          [](facebook::jsi::Runtime& rt, const facebook::jsi::Value&,
             const facebook::jsi::Value* args, size_t count) {
            if (count < 1 || !args[0].isObject() || !args[0].getObject(rt).isArray(rt)) {
              return facebook::jsi::Value::undefined();
            }
            const facebook::jsi::Array ops = args[0].getObject(rt).getArray(rt);
            const facebook::jsi::Value jsonVal = rt.global().getProperty(rt, "JSON");
            if (!jsonVal.isObject()) {
              return facebook::jsi::Value::undefined();
            }
            const facebook::jsi::Function stringify =
                jsonVal.getObject(rt).getPropertyAsFunction(rt, "stringify");
            const size_t n = ops.size(rt);
            for (size_t i = 0; i < n; ++i) {
              const facebook::jsi::Value opVal = ops.getValueAtIndex(rt, i);
              if (!opVal.isObject()) {
                continue;
              }
              const facebook::jsi::Object op = opVal.getObject(rt);
              const facebook::jsi::Value tagVal = op.getProperty(rt, "tag");
              const facebook::jsi::Value updVal = op.getProperty(rt, "updates");
              if (!tagVal.isNumber() || !updVal.isObject()) {
                continue;
              }
              const int32_t tag = static_cast<int32_t>(tagVal.getNumber());
              if (tag < 0) {
                continue;
              }
              const facebook::jsi::Value strVal = stringify.call(rt, updVal);
              if (strVal.isString()) {
                (void)rnr::platform::JavaBridge::shared().updateViewProps(
                    tag, strVal.getString(rt).utf8(rt));
              }
            }
            return facebook::jsi::Value::undefined();
          }));
  runtime->global().setProperty(
      *runtime, "_notifyAboutProgress",
      facebook::jsi::Function::createFromHostFunction(
          *runtime, facebook::jsi::PropNameID::forAscii(*runtime, "_notifyAboutProgress"), 2,
          [](facebook::jsi::Runtime& rt, const facebook::jsi::Value&,
             const facebook::jsi::Value* args, size_t count) {
            if (count >= 2 && args[0].isNumber()) {
              const int32_t tag = static_cast<int32_t>(args[0].getNumber());
              if (args[1].isNull() || args[1].isUndefined()) {
                std::lock_guard<std::mutex> guard(gExitingMu);
                gExitingSnapshots.erase(tag);
              } else if (args[1].isObject()) {
                const facebook::jsi::Object obj = args[1].getObject(rt);
                std::lock_guard<std::mutex> guard(gExitingMu);
                ExitingSnapshot& snap = gExitingSnapshots[tag];
                const auto readField = [&](const char* name, double& dst) {
                  const facebook::jsi::Value v = obj.getProperty(rt, name);
                  if (v.isNumber()) {
                    dst = v.getNumber();
                  }
                };
                readField("opacity", snap.opacity);
                readField("width", snap.width);
                readField("height", snap.height);
                readField("left", snap.x);
                readField("top", snap.y);
              }
            }
            return facebook::jsi::Value::undefined();
          }));
  runtime->global().setProperty(
      *runtime, "_obtainProp",
      facebook::jsi::Function::createFromHostFunction(
          *runtime, facebook::jsi::PropNameID::forAscii(*runtime, "_obtainProp"), 2,
          [](facebook::jsi::Runtime& rt, const facebook::jsi::Value&,
             const facebook::jsi::Value* args, size_t count) {
            int32_t tag = -1;
            if (count >= 1) {
              if (args[0].isNumber()) {
                tag = static_cast<int32_t>(args[0].getNumber());
              } else if (args[0].isObject()) {
                const facebook::jsi::Value t = args[0].getObject(rt).getProperty(rt, "tag");
                if (t.isNumber()) {
                  tag = static_cast<int32_t>(t.getNumber());
                }
              }
            }
            const std::string prop =
                (count >= 2 && args[1].isString()) ? args[1].getString(rt).utf8(rt) : std::string();
            std::string val;
            if (tag >= 0 && !prop.empty() &&
                rnr::platform::JavaBridge::shared().getViewProp(tag, prop, val)) {
              return facebook::jsi::Value(facebook::jsi::String::createFromUtf8(rt, val));
            }
            return facebook::jsi::Value::null();
          }));
  runtime->global().setProperty(
      *runtime, "_obtainMountedViewProps",
      facebook::jsi::Function::createFromHostFunction(
          *runtime, facebook::jsi::PropNameID::forAscii(*runtime, "_obtainMountedViewProps"), 2,
          [](facebook::jsi::Runtime& rt, const facebook::jsi::Value&,
             const facebook::jsi::Value* args, size_t count) {
            if (count < 1 || !args[0].isNumber()) {
              return facebook::jsi::Value::null();
            }
            const int32_t tag = static_cast<int32_t>(args[0].getNumber());
            if (tag < 0) {
              return facebook::jsi::Value::null();
            }
            double rect[6] = {0, 0, 0, 0, 0, 0};
            if (!rnr::platform::JavaBridge::shared().measureView(tag, rect)) {
              std::lock_guard<std::mutex> guard(gExitingMu);
              const auto it = gExitingSnapshots.find(tag);
              if (it == gExitingSnapshots.end()) {
                return facebook::jsi::Value::null();
              }
              facebook::jsi::Object props(rt);
              props.setProperty(rt, "x", facebook::jsi::Value(it->second.x));
              props.setProperty(rt, "y", facebook::jsi::Value(it->second.y));
              props.setProperty(rt, "left", facebook::jsi::Value(it->second.x));
              props.setProperty(rt, "top", facebook::jsi::Value(it->second.y));
              props.setProperty(rt, "width", facebook::jsi::Value(it->second.width));
              props.setProperty(rt, "height", facebook::jsi::Value(it->second.height));
              props.setProperty(rt, "opacity", facebook::jsi::Value(it->second.opacity));
              return facebook::jsi::Value(std::move(props));
            }
            facebook::jsi::Object props(rt);
            props.setProperty(rt, "x", facebook::jsi::Value(rect[0]));
            props.setProperty(rt, "y", facebook::jsi::Value(rect[1]));
            props.setProperty(rt, "left", facebook::jsi::Value(rect[0]));
            props.setProperty(rt, "top", facebook::jsi::Value(rect[1]));
            props.setProperty(rt, "width", facebook::jsi::Value(rect[2]));
            props.setProperty(rt, "height", facebook::jsi::Value(rect[3]));
            std::string opacityStr;
            if (rnr::platform::JavaBridge::shared().getViewProp(tag, "opacity", opacityStr)) {
              try {
                props.setProperty(rt, "opacity", facebook::jsi::Value(std::stod(opacityStr)));
              } catch (...) {
                props.setProperty(rt, "opacity", facebook::jsi::Value(1.0));
              }
            }
            std::string bgStr;
            if (rnr::platform::JavaBridge::shared().getViewProp(tag, "backgroundColor", bgStr)) {
              props.setProperty(
                  rt, "backgroundColor", facebook::jsi::String::createFromUtf8(rt, bgStr));
            }
            return facebook::jsi::Value(std::move(props));
          }));
  rnr::platform::logInfo("installed __reanimatedModuleProxy on UI runtime");
}

extern "C" JNIEXPORT void JNICALL
Java_com_reanimatedrewrite_reanimated_ReanimatedUiOperations_nativeDispatchScrollEvent(
    JNIEnv*, jclass, jint viewTag, jdouble x, jdouble y) {
  struct ScrollArgs {
    jint viewTag;
    jdouble x;
    jdouble y;
  };
  ScrollArgs payload{viewTag, x, y};
  const auto dispatch = [](void* rawRuntime, void* rawArgs) {
    auto* runtime = static_cast<facebook::jsi::Runtime*>(rawRuntime);
    const auto* a = static_cast<const ScrollArgs*>(rawArgs);
    if (runtime == nullptr || a == nullptr) {
      return;
    }
    try {
      const facebook::jsi::Value fn =
          runtime->global().getProperty(*runtime, "__reanimatedDispatchScrollEvent");
      if (!fn.isObject() || !fn.getObject(*runtime).isFunction(*runtime)) {
        return;
      }
      const facebook::jsi::Value args[3] = {
          facebook::jsi::Value(static_cast<double>(a->viewTag)),
          facebook::jsi::Value(a->x),
          facebook::jsi::Value(a->y),
      };
      (void)fn.getObject(*runtime).getFunction(*runtime).call(
          *runtime, static_cast<const facebook::jsi::Value*>(args), static_cast<size_t>(3));
    } catch (const facebook::jsi::JSError& err) {
      rnr::platform::logError("nativeDispatchScrollEvent error: %s", err.getMessage().c_str());
    } catch (const std::exception& err) {
      rnr::platform::logError("nativeDispatchScrollEvent error: %s", err.what());
    }
  };
  using WithUiRuntimeFn = void (*)(void (*)(void*, void*), void*);
  static WithUiRuntimeFn sWithUiRuntime = []() -> WithUiRuntimeFn {
    void* lib = dlopen("librnworklets.so", RTLD_NOLOAD | RTLD_LAZY);
    if (lib == nullptr) {
      lib = dlopen("librnworklets.so", RTLD_LAZY);
    }
    if (lib != nullptr) {
      if (void* sym = dlsym(lib, "rnworklets_with_ui_runtime")) {
        return reinterpret_cast<WithUiRuntimeFn>(sym);
      }
    }
    return reinterpret_cast<WithUiRuntimeFn>(dlsym(RTLD_DEFAULT, "rnworklets_with_ui_runtime"));
  }();
  if (sWithUiRuntime != nullptr) {
    sWithUiRuntime(dispatch, &payload);
    return;
  }
  auto* runtime = gUiRuntime.load(std::memory_order_acquire);
  if (runtime != nullptr) {
    dispatch(runtime, &payload);
  }
}

extern "C" JNIEXPORT void JNICALL
Java_com_reanimatedrewrite_reanimated_ReanimatedUiOperations_nativeDispatchEvent(
    JNIEnv* env, jclass, jint viewTag, jstring jEventName, jstring jPayloadJson) {
  if (env == nullptr || jEventName == nullptr) {
    return;
  }
  const char* nameChars = env->GetStringUTFChars(jEventName, nullptr);
  std::string eventName = nameChars != nullptr ? std::string(nameChars) : std::string();
  if (nameChars != nullptr) {
    env->ReleaseStringUTFChars(jEventName, nameChars);
  }
  std::string payloadJson = "{}";
  if (jPayloadJson != nullptr) {
    const char* jsonChars = env->GetStringUTFChars(jPayloadJson, nullptr);
    if (jsonChars != nullptr) {
      payloadJson.assign(jsonChars);
      env->ReleaseStringUTFChars(jPayloadJson, jsonChars);
    }
  }
  struct EventArgs {
    jint viewTag;
    const std::string* eventName;
    const std::string* payloadJson;
  };
  EventArgs payload{viewTag, &eventName, &payloadJson};
  const auto dispatch = [](void* rawRuntime, void* rawArgs) {
    auto* runtime = static_cast<facebook::jsi::Runtime*>(rawRuntime);
    const auto* a = static_cast<const EventArgs*>(rawArgs);
    if (runtime == nullptr || a == nullptr) {
      return;
    }
    try {
      const facebook::jsi::Value fn =
          runtime->global().getProperty(*runtime, "__reanimatedDispatchEvent");
      if (!fn.isObject() || !fn.getObject(*runtime).isFunction(*runtime)) {
        return;
      }
      const facebook::jsi::Value args[3] = {
          facebook::jsi::Value(static_cast<double>(a->viewTag)),
          facebook::jsi::String::createFromUtf8(*runtime, *a->eventName),
          facebook::jsi::String::createFromUtf8(*runtime, *a->payloadJson),
      };
      (void)fn.getObject(*runtime).getFunction(*runtime).call(
          *runtime, static_cast<const facebook::jsi::Value*>(args), static_cast<size_t>(3));
    } catch (const facebook::jsi::JSError& err) {
      rnr::platform::logError("nativeDispatchEvent error: %s", err.getMessage().c_str());
    } catch (const std::exception& err) {
      rnr::platform::logError("nativeDispatchEvent error: %s", err.what());
    }
  };
  using WithUiRuntimeFn = void (*)(void (*)(void*, void*), void*);
  static WithUiRuntimeFn sWithUiRuntime = []() -> WithUiRuntimeFn {
    void* lib = dlopen("librnworklets.so", RTLD_NOLOAD | RTLD_LAZY);
    if (lib == nullptr) {
      lib = dlopen("librnworklets.so", RTLD_LAZY);
    }
    if (lib != nullptr) {
      if (void* sym = dlsym(lib, "rnworklets_with_ui_runtime")) {
        return reinterpret_cast<WithUiRuntimeFn>(sym);
      }
    }
    return reinterpret_cast<WithUiRuntimeFn>(dlsym(RTLD_DEFAULT, "rnworklets_with_ui_runtime"));
  }();
  if (sWithUiRuntime != nullptr) {
    sWithUiRuntime(dispatch, &payload);
    return;
  }
  auto* runtime = gUiRuntime.load(std::memory_order_acquire);
  if (runtime != nullptr) {
    dispatch(runtime, &payload);
  }
}

extern "C" JNIEXPORT void JNICALL
Java_com_reanimatedrewrite_reanimated_ReanimatedModule_nativeTeardown(JNIEnv*, jobject) {
  gUiRuntime.store(nullptr, std::memory_order_release);
  releaseProxy();
}

extern "C" JNIEXPORT void JNICALL
Java_com_reanimatedrewrite_reanimated_ReanimatedModule_nativeDrainMainQueue(JNIEnv*, jclass) {
  // The adapter's queue is owned by the proxy; without one there is nothing to
  // drain, and the next install creates both again.
  const std::shared_ptr<ReanimatedProxy> proxy = liveProxy();
  if (proxy == nullptr) {
    return;
  }
  proxy->drainMainQueue();
}
