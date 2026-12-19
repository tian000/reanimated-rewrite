#include <jni.h>

#include <jsi/jsi.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

#include "WorkletsCommon.h"
#include "WorkletsEngine.h"
#include "reanimated_core/Assert.h"
#include "reanimated_core/ThreadSafety.h"
// JNI entry points of the Worklets module (P3, P5).
//
// Install order, driven from Java's `installTurboModule`:
//   1. nativeCreateEngine   - on the JS thread: bind React Native's Hermes runtime.
//   2. nativeStartUIRuntime - on the Android main thread: create the UI runtime.
//   3. nativeInstallProxy   - on the JS thread: install `__workletsModuleProxy`.
//
// The two drains (`nativeDrainMainQueue`, `nativeDrainJsQueue`) are static because
// Java posts them from a Handler / `runOnJSQueueThread`; they always serve the one
// live engine of the process, which is exactly one per JS context.

namespace {

using rnw::WorkletsEngine;

std::mutex gEngineMutex;
std::shared_ptr<WorkletsEngine> gEngine;
uint64_t gEngineHandle = 0;

// The live engine, or nullptr when nothing is installed.
std::shared_ptr<WorkletsEngine> liveEngine() {
  std::lock_guard<std::mutex> guard(gEngineMutex);
  return gEngine;
}

// The live engine only when `handle` still names it: a stale handle (from a prior
// JS context) must never touch the new engine.
std::shared_ptr<WorkletsEngine> engineForHandle(jlong handle) {
  std::lock_guard<std::mutex> guard(gEngineMutex);
  if (gEngine == nullptr || static_cast<uint64_t>(handle) != gEngineHandle) {
    return nullptr;
  }
  return gEngine;
}

// Tears the current engine down. The caller decides which thread it runs on: the
// Java module tears down from the main thread so the UI runtime is released there.
void releaseEngine(const std::shared_ptr<WorkletsEngine>& engine) {
  if (engine == nullptr) {
    return;
  }
  engine->teardown();
}

}  // namespace

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void* /*reserved*/) {
  JNIEnv* environment = nullptr;
  if (vm->GetEnv(reinterpret_cast<void**>(&environment), JNI_VERSION_1_6) != JNI_OK ||
      environment == nullptr) {
    return JNI_ERR;
  }
  jclass moduleClass = environment->FindClass("com/reanimatedrewrite/worklets/WorkletsModule");
  if (moduleClass == nullptr) {
    environment->ExceptionClear();
    rnw::android::logError("JNI_OnLoad: WorkletsModule class not found");
    return JNI_ERR;
  }
  rnw::android::JavaBridge::shared().initialize(vm, moduleClass);
  environment->DeleteLocalRef(moduleClass);
  return JNI_VERSION_1_6;
}

extern "C" JNIEXPORT jlong JNICALL
Java_com_reanimatedrewrite_worklets_WorkletsModule_nativeCreateEngine(
    JNIEnv*, jobject, jlong jsiRuntimePtr, jboolean bundleModeEnabled) {
  if (jsiRuntimePtr == 0) {
    return 0;
  }
  reanimated_core::assertNoCoreLockHeldForJsi();
  auto* runtime = reinterpret_cast<facebook::jsi::Runtime*>(jsiRuntimePtr);
  auto engine = std::make_shared<WorkletsEngine>();
  if (!engine->attachRnRuntime(*runtime, bundleModeEnabled == JNI_TRUE)) {
    rnw::android::logError("nativeCreateEngine: the engine is already attached");
    return 0;
  }
  uint64_t handle = 0;
  {
    std::lock_guard<std::mutex> guard(gEngineMutex);
    gEngine = engine;
    gEngineHandle += 1;
    handle = gEngineHandle;
  }
  return static_cast<jlong>(handle);
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_reanimatedrewrite_worklets_WorkletsModule_nativeStartUIRuntime(
    JNIEnv*, jobject, jlong handle) {
  const std::shared_ptr<WorkletsEngine> engine = engineForHandle(handle);
  if (engine == nullptr) {
    return JNI_FALSE;
  }
  return engine->startUiRuntime() ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_reanimatedrewrite_worklets_WorkletsModule_nativeInstallProxy(
    JNIEnv*, jobject, jlong handle) {
  const std::shared_ptr<WorkletsEngine> engine = engineForHandle(handle);
  if (engine == nullptr) {
    return JNI_FALSE;
  }
  return engine->installProxyInRnRuntime() ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_reanimatedrewrite_worklets_WorkletsModule_nativeDetachRnRuntime(JNIEnv*, jobject,
                                                                       jlong handle) {
  const std::shared_ptr<WorkletsEngine> engine = engineForHandle(handle);
  if (engine == nullptr) {
    return;
  }
  engine->detachRnRuntime();
}

extern "C" JNIEXPORT void JNICALL Java_com_reanimatedrewrite_worklets_WorkletsModule_nativeTeardown(
    JNIEnv*, jobject, jlong handle) {
  std::shared_ptr<WorkletsEngine> engine;
  {
    std::lock_guard<std::mutex> guard(gEngineMutex);
    if (gEngine == nullptr || static_cast<uint64_t>(handle) != gEngineHandle) {
      return;
    }
    engine = gEngine;
    gEngine.reset();
    gEngineHandle = 0;
  }
  releaseEngine(engine);
}

extern "C" __attribute__((visibility("default"))) void rnworklets_with_ui_runtime(
    void (*fn)(void*, void*), void* ctx) {
  const std::shared_ptr<WorkletsEngine> engine = liveEngine();
  if (engine == nullptr || fn == nullptr) {
    return;
  }
  struct Wrapper {
    void (*fn)(void*, void*);
    void* ctx;
  };
  Wrapper wrapper{fn, ctx};
  engine->withUiRuntime(
      [](facebook::jsi::Runtime& rt, void* raw) {
        auto* w = static_cast<Wrapper*>(raw);
        w->fn(&rt, w->ctx);
      },
      &wrapper);
}

extern "C" JNIEXPORT void JNICALL
Java_com_reanimatedrewrite_worklets_WorkletsHttp_nativeOnWsEvent(
    JNIEnv* env, jclass, jint id, jint kind, jint code, jstring text, jbyteArray binary) {
  std::string textStr;
  if (text != nullptr) {
    const char* chars = env->GetStringUTFChars(text, nullptr);
    if (chars != nullptr) {
      textStr.assign(chars);
      env->ReleaseStringUTFChars(text, chars);
    }
  }
  std::vector<uint8_t> bin;
  if (binary != nullptr) {
    const jsize len = env->GetArrayLength(binary);
    if (len > 0) {
      bin.resize(static_cast<size_t>(len));
      env->GetByteArrayRegion(binary, 0, len, reinterpret_cast<jbyte*>(bin.data()));
    }
  }
  rnw::android::JavaBridge::shared().dispatchWsEvent(id, kind, code, textStr, bin);
}

extern "C" JNIEXPORT void JNICALL
Java_com_reanimatedrewrite_worklets_WorkletsModule_nativeSetUiPaused(
    JNIEnv*, jclass, jboolean paused) {
  const std::shared_ptr<WorkletsEngine> engine = liveEngine();
  if (engine == nullptr) {
    return;
  }
  engine->setUiPaused(paused == JNI_TRUE);
}

extern "C" JNIEXPORT void JNICALL
Java_com_reanimatedrewrite_worklets_WorkletsModule_nativeDrainMainQueue(JNIEnv*, jclass) {
  const std::shared_ptr<WorkletsEngine> engine = liveEngine();
  if (engine == nullptr) {
    return;
  }
  (void)engine->drainMainQueue();
}

extern "C" JNIEXPORT void JNICALL
Java_com_reanimatedrewrite_worklets_WorkletsModule_nativeDrainJsQueue(JNIEnv*, jclass) {
  const std::shared_ptr<WorkletsEngine> engine = liveEngine();
  if (engine == nullptr) {
    return;
  }
  engine->drainJsQueue();
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_reanimatedrewrite_worklets_WorkletsModule_nativeToggleSlowAnimations(JNIEnv*, jobject) {
  const std::shared_ptr<WorkletsEngine> engine = liveEngine();
  if (engine == nullptr) {
    return JNI_FALSE;
  }
  return engine->toggleSlowAnimations() ? JNI_TRUE : JNI_FALSE;
}
