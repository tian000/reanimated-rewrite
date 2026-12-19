#include "WorkletsCommon.h"

#include <android/log.h>

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <pthread.h>
#include <sys/prctl.h>
#include <time.h>

#include "reanimated_core/Assert.h"
#include "reanimated_core/ThreadSafety.h"

namespace rnw {
namespace android {

namespace {

constexpr const char* kLogTag = "RNWorklets";

// One attached JNIEnv per thread, detached when the thread exits: attaching
// without detaching leaks a Java thread object per Hermes worker thread.
struct ThreadEnv {
  JNIEnv* env{nullptr};

  ~ThreadEnv() {
    if (env != nullptr) {
      JavaBridge::shared().vm()->DetachCurrentThread();
    }
  }
};

thread_local ThreadEnv tlsThreadEnv;

bool logFormatted(int priority, const char* fmt, va_list args) noexcept {
  const int written = __android_log_vprint(priority, kLogTag, fmt, args);
  return written >= 0;
}

}  // namespace

void logInfo(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  (void)logFormatted(ANDROID_LOG_INFO, fmt, args);
  va_end(args);
}

void logWarn(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  (void)logFormatted(ANDROID_LOG_WARN, fmt, args);
  va_end(args);
}

void logError(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  (void)logFormatted(ANDROID_LOG_ERROR, fmt, args);
  va_end(args);
}

double nowMs() noexcept {
  struct timespec ts {};
  if (::clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
    return static_cast<double>(ts.tv_sec) * 1000.0 + static_cast<double>(ts.tv_nsec) / 1e6;
  }
  using Clock = std::chrono::steady_clock;
  return std::chrono::duration<double, std::milli>(Clock::now().time_since_epoch()).count();
}

// --- JavaBridge -------------------------------------------------------------

JavaBridge& JavaBridge::shared() {
  // Never destroyed: runtime threads may still post during process teardown.
  static JavaBridge* instance = new JavaBridge();
  return *instance;
}

void JavaBridge::initialize(JavaVM* vm, jclass moduleClass) {
  if (vm == nullptr || moduleClass == nullptr) {
    RW_ASSERT(vm != nullptr && moduleClass != nullptr);
  }
  if (vm_ != nullptr) {
    // A second install (React Native reload) reuses the cached ids: the class and
    // the method table of the process do not change, only the engine behind them.
    return;
  }
  vm_ = vm;
  JNIEnv* environment = env();
  if (environment == nullptr) {
    RW_ASSERT(environment != nullptr);
  }
  moduleClass_ = static_cast<jclass>(environment->NewGlobalRef(moduleClass));
  RW_ASSERT(moduleClass_ != nullptr);

  postToMain_ = environment->GetStaticMethodID(moduleClass_, "postToMainQueue", "(J)V");
  postToJs_ = environment->GetStaticMethodID(moduleClass_, "postToJsQueue", "(J)V");
  readBundleAsset_ = environment->GetStaticMethodID(moduleClass_, "readBundleAsset", "()[B");
  RW_ASSERT(postToMain_ != nullptr && postToJs_ != nullptr);
  logInfo("JavaBridge initialized");
}

JNIEnv* JavaBridge::env() {
  if (tlsThreadEnv.env != nullptr) {
    return tlsThreadEnv.env;
  }
  if (vm_ == nullptr) {
    return nullptr;
  }
  void* raw = nullptr;
  jint result = vm_->GetEnv(&raw, JNI_VERSION_1_6);
  if (result == JNI_EDETACHED) {
    // Daemon attach: a worker thread never keeps the VM alive on its own.
    JNIEnv* attached = nullptr;
    result = vm_->AttachCurrentThreadAsDaemon(&attached, nullptr);
    if (result != JNI_OK) {
      return nullptr;
    }
    raw = attached;
  } else if (result != JNI_OK) {
    return nullptr;
  }
  tlsThreadEnv.env = static_cast<JNIEnv*>(raw);
  return tlsThreadEnv.env;
}

bool JavaBridge::postToMainQueue(uint64_t engineHandle) {
  reanimated_core::assertNoCoreLockHeldForJsi();
  if (vm_ == nullptr || postToMain_ == nullptr) {
    return false;
  }
  JNIEnv* environment = env();
  if (environment == nullptr) {
    return false;
  }
  environment->CallStaticVoidMethod(moduleClass_, postToMain_, static_cast<jlong>(engineHandle));
  if (environment->ExceptionCheck() == JNI_TRUE) {
    environment->ExceptionDescribe();
    environment->ExceptionClear();
    logError("postToMainQueue threw on the Java side");
    return false;
  }
  return true;
}

bool JavaBridge::postToJsQueue(uint64_t engineHandle) {
  reanimated_core::assertNoCoreLockHeldForJsi();
  if (vm_ == nullptr || postToJs_ == nullptr) {
    return false;
  }
  JNIEnv* environment = env();
  if (environment == nullptr) {
    return false;
  }
  environment->CallStaticVoidMethod(moduleClass_, postToJs_, static_cast<jlong>(engineHandle));
  if (environment->ExceptionCheck() == JNI_TRUE) {
    environment->ExceptionDescribe();
    environment->ExceptionClear();
    logError("postToJsQueue threw on the Java side");
    return false;
  }
  return true;
}

bool JavaBridge::readBundleAsset(std::vector<uint8_t>& out) {
  reanimated_core::assertNoCoreLockHeldForJsi();
  if (vm_ == nullptr || readBundleAsset_ == nullptr) {
    return false;
  }
  JNIEnv* environment = env();
  if (environment == nullptr) {
    return false;
  }
  auto arr = static_cast<jbyteArray>(
      environment->CallStaticObjectMethod(moduleClass_, readBundleAsset_));
  if (environment->ExceptionCheck() == JNI_TRUE) {
    environment->ExceptionDescribe();
    environment->ExceptionClear();
    return false;
  }
  if (arr == nullptr) {
    return false;
  }
  const jsize len = environment->GetArrayLength(arr);
  if (len <= 0) {
    environment->DeleteLocalRef(arr);
    return false;
  }
  out.resize(static_cast<size_t>(len));
  environment->GetByteArrayRegion(arr, 0, len, reinterpret_cast<jbyte*>(out.data()));
  environment->DeleteLocalRef(arr);
  return true;
}

std::string currentThreadName() {
  char buffer[kMaxThreadNameBytes] = {};
  if (::prctl(PR_GET_NAME, buffer, 0, 0, 0) != 0) {
    return std::string("<unknown-thread>");
  }
  buffer[kMaxThreadNameBytes - 1] = '\0';
  const size_t length = ::strnlen(buffer, kMaxThreadNameBytes);
  if (length == 0) {
    return std::string("<unknown-thread>");
  }
  return std::string(buffer, length);
}

}  // namespace android
}  // namespace rnw
