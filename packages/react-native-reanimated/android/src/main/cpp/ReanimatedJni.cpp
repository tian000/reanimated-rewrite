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
  return JNI_TRUE;
}

namespace {
std::atomic<facebook::jsi::Runtime*> gUiRuntime{nullptr};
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
  rnr::platform::logInfo("installed __reanimatedModuleProxy on UI runtime");
}

extern "C" JNIEXPORT void JNICALL
Java_com_reanimatedrewrite_reanimated_ReanimatedUiOperations_nativeDispatchScrollEvent(
    JNIEnv*, jclass, jint viewTag, jdouble x, jdouble y) {
  auto* runtime = gUiRuntime.load(std::memory_order_acquire);
  if (runtime == nullptr) {
    return;
  }
  try {
    const facebook::jsi::Value fn =
        runtime->global().getProperty(*runtime, "__reanimatedDispatchScrollEvent");
    if (!fn.isObject() || !fn.getObject(*runtime).isFunction(*runtime)) {
      return;
    }
    const facebook::jsi::Value args[3] = {
        facebook::jsi::Value(static_cast<double>(viewTag)),
        facebook::jsi::Value(x),
        facebook::jsi::Value(y),
    };
    (void)fn.getObject(*runtime).getFunction(*runtime).call(
        *runtime, static_cast<const facebook::jsi::Value*>(args), static_cast<size_t>(3));
  } catch (const facebook::jsi::JSError& err) {
    rnr::platform::logError("nativeDispatchScrollEvent error: %s", err.getMessage().c_str());
  } catch (const std::exception& err) {
    rnr::platform::logError("nativeDispatchScrollEvent error: %s", err.what());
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
