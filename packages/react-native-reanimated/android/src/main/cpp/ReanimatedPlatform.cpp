#include "ReanimatedPlatform.h"

#include <android/log.h>

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <pthread.h>
#include <utility>

#include "reanimated_core/Assert.h"

namespace rnr {
namespace platform {

namespace {

constexpr const char* kLogTag = "RNReanimated";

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
  return __android_log_vprint(priority, kLogTag, fmt, args) >= 0;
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
  using Clock = std::chrono::steady_clock;
  static const Clock::time_point start = Clock::now();
  return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

// --- JavaBridge -------------------------------------------------------------

JavaBridge& JavaBridge::shared() {
  static JavaBridge* instance = new JavaBridge();
  return *instance;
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

void JavaBridge::initialize(JavaVM* vm, jclass moduleClass, jclass uiOperationsClass) {
  RW_ASSERT(vm != nullptr && moduleClass != nullptr && uiOperationsClass != nullptr);
  if (vm_ != nullptr) {
    return;
  }
  vm_ = vm;
  JNIEnv* environment = env();
  RW_ASSERT(environment != nullptr);
  moduleClass_ = static_cast<jclass>(environment->NewGlobalRef(moduleClass));
  uiOperationsClass_ = static_cast<jclass>(environment->NewGlobalRef(uiOperationsClass));
  RW_ASSERT(moduleClass_ != nullptr && uiOperationsClass_ != nullptr);
  postToMain_ = environment->GetStaticMethodID(moduleClass_, "postToMainQueue", "(J)V");
  measure_ = environment->GetStaticMethodID(uiOperationsClass_, "measure", "(I[D)Z");
  scrollTo_ = environment->GetStaticMethodID(uiOperationsClass_, "scrollTo", "(IDDZ)Z");
  dispatchCommand_ = environment->GetStaticMethodID(
      uiOperationsClass_, "dispatchCommand", "(ILjava/lang/String;Ljava/lang/String;)Z");
  updateView_ = environment->GetStaticMethodID(
      uiOperationsClass_, "updateView", "(ILjava/lang/String;)Z");
  getViewProp_ = environment->GetStaticMethodID(
      uiOperationsClass_, "getViewProp", "(ILjava/lang/String;)Ljava/lang/String;");
  removeView_ = environment->GetStaticMethodID(uiOperationsClass_, "removeView", "(I)Z");
  RW_ASSERT(postToMain_ != nullptr && measure_ != nullptr && scrollTo_ != nullptr &&
            dispatchCommand_ != nullptr && updateView_ != nullptr && removeView_ != nullptr);
  logInfo("JavaBridge initialized");
}

bool JavaBridge::postToMainQueue(uint64_t handle) {
  if (vm_ == nullptr || postToMain_ == nullptr) {
    return false;
  }
  JNIEnv* environment = env();
  if (environment == nullptr) {
    return false;
  }
  environment->CallStaticVoidMethod(moduleClass_, postToMain_, static_cast<jlong>(handle));
  if (environment->ExceptionCheck() == JNI_TRUE) {
    environment->ExceptionDescribe();
    environment->ExceptionClear();
    return false;
  }
  return true;
}

bool JavaBridge::measureView(int32_t viewTag, double* outSixValues) {
  RW_ASSERT(outSixValues != nullptr);
  if (vm_ == nullptr || measure_ == nullptr) {
    return false;
  }
  JNIEnv* environment = env();
  if (environment == nullptr) {
    return false;
  }
  jdoubleArray buffer = environment->NewDoubleArray(6);
  if (buffer == nullptr) {
    return false;
  }
  const jboolean measured =
      environment->CallStaticBooleanMethod(uiOperationsClass_, measure_, static_cast<jint>(viewTag),
                                           buffer);
  bool ok = false;
  if (environment->ExceptionCheck() == JNI_TRUE) {
    environment->ExceptionDescribe();
    environment->ExceptionClear();
  } else if (measured == JNI_TRUE) {
    environment->GetDoubleArrayRegion(buffer, 0, 6, outSixValues);
    ok = true;
  }
  environment->DeleteLocalRef(buffer);
  return ok;
}

bool JavaBridge::scrollView(int32_t viewTag, double x, double y, bool animated) {
  if (vm_ == nullptr || scrollTo_ == nullptr) {
    return false;
  }
  JNIEnv* environment = env();
  if (environment == nullptr) {
    return false;
  }
  const jboolean scrolled = environment->CallStaticBooleanMethod(
      uiOperationsClass_, scrollTo_, static_cast<jint>(viewTag), static_cast<jdouble>(x),
      static_cast<jdouble>(y), animated ? JNI_TRUE : JNI_FALSE);
  if (environment->ExceptionCheck() == JNI_TRUE) {
    environment->ExceptionDescribe();
    environment->ExceptionClear();
    return false;
  }
  return scrolled == JNI_TRUE;
}

bool JavaBridge::dispatchCommand(int32_t viewTag, const std::string& commandName,
                                 const std::string& argsJson) {
  if (vm_ == nullptr || dispatchCommand_ == nullptr) {
    return false;
  }
  JNIEnv* environment = env();
  if (environment == nullptr) {
    return false;
  }
  jstring name = environment->NewStringUTF(commandName.c_str());
  jstring args = environment->NewStringUTF(argsJson.c_str());
  if (name == nullptr || args == nullptr) {
    return false;
  }
  const jboolean dispatched = environment->CallStaticBooleanMethod(
      uiOperationsClass_, dispatchCommand_, static_cast<jint>(viewTag), name, args);
  if (environment->ExceptionCheck() == JNI_TRUE) {
    environment->ExceptionDescribe();
    environment->ExceptionClear();
  }
  environment->DeleteLocalRef(name);
  environment->DeleteLocalRef(args);
  return dispatched == JNI_TRUE;
}

bool JavaBridge::updateViewProps(int32_t viewTag, const std::string& propsJson) {
  if (vm_ == nullptr || updateView_ == nullptr) {
    return false;
  }
  JNIEnv* environment = env();
  if (environment == nullptr) {
    return false;
  }
  jstring props = environment->NewStringUTF(propsJson.c_str());
  if (props == nullptr) {
    return false;
  }
  const jboolean updated = environment->CallStaticBooleanMethod(
      uiOperationsClass_, updateView_, static_cast<jint>(viewTag), props);
  if (environment->ExceptionCheck() == JNI_TRUE) {
    environment->ExceptionDescribe();
    environment->ExceptionClear();
  }
  environment->DeleteLocalRef(props);
  return updated == JNI_TRUE;
}

bool JavaBridge::getViewProp(int32_t viewTag, const std::string& propName, std::string& outValue) {
  if (vm_ == nullptr || getViewProp_ == nullptr) {
    return false;
  }
  JNIEnv* environment = env();
  if (environment == nullptr) {
    return false;
  }
  jstring prop = environment->NewStringUTF(propName.c_str());
  if (prop == nullptr) {
    return false;
  }
  auto value = static_cast<jstring>(environment->CallStaticObjectMethod(
      uiOperationsClass_, getViewProp_, static_cast<jint>(viewTag), prop));
  environment->DeleteLocalRef(prop);
  if (environment->ExceptionCheck() == JNI_TRUE) {
    environment->ExceptionDescribe();
    environment->ExceptionClear();
    return false;
  }
  if (value == nullptr) {
    return false;
  }
  const char* chars = environment->GetStringUTFChars(value, nullptr);
  if (chars != nullptr) {
    outValue.assign(chars);
    environment->ReleaseStringUTFChars(value, chars);
  }
  environment->DeleteLocalRef(value);
  return true;
}

bool JavaBridge::removeView(int32_t viewTag) {
  if (vm_ == nullptr || removeView_ == nullptr) {
    return false;
  }
  JNIEnv* environment = env();
  if (environment == nullptr) {
    return false;
  }
  const jboolean removed = environment->CallStaticBooleanMethod(
      uiOperationsClass_, removeView_, static_cast<jint>(viewTag));
  if (environment->ExceptionCheck() == JNI_TRUE) {
    environment->ExceptionDescribe();
    environment->ExceptionClear();
  }
  return removed == JNI_TRUE;
}

// --- MainQueue --------------------------------------------------------------

bool MainQueue::push(std::function<void()> job) {
  RW_ASSERT(job != nullptr);
  std::lock_guard<std::mutex> guard(mu_);
  if (jobs_.size() >= kMaxMainQueueJobs) {
    return false;
  }
  jobs_.push_back(std::move(job));
  return true;
}

uint32_t MainQueue::drain(uint32_t maxSteps) {
  uint32_t executed = 0;
  for (uint32_t step = 0; step < maxSteps; ++step) {
    std::function<void()> job;
    {
      std::lock_guard<std::mutex> guard(mu_);
      if (clearRequested_ || jobs_.empty()) {
        return executed;
      }
      job = std::move(jobs_.front());
      jobs_.erase(jobs_.begin());
    }
    if (job) {
      job();
      executed += 1;
    }
  }
  return executed;
}

uint32_t MainQueue::size() const {
  std::lock_guard<std::mutex> guard(mu_);
  return static_cast<uint32_t>(jobs_.size());
}

void MainQueue::clear() {
  std::lock_guard<std::mutex> guard(mu_);
  jobs_.clear();
  clearRequested_ = true;
}

}  // namespace platform
}  // namespace rnr
