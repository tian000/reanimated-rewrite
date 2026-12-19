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
  if (jclass localHttp = environment->FindClass("com/reanimatedrewrite/worklets/WorkletsHttp")) {
    httpClass_ = static_cast<jclass>(environment->NewGlobalRef(localHttp));
    environment->DeleteLocalRef(localHttp);
    if (httpClass_ != nullptr) {
      httpRequest_ = environment->GetStaticMethodID(
          httpClass_, "httpRequest",
          "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;[B)[Ljava/lang/Object;");
      wsConnect_ = environment->GetStaticMethodID(
          httpClass_, "wsConnect", "(ILjava/lang/String;Ljava/lang/String;)V");
      wsSendText_ = environment->GetStaticMethodID(
          httpClass_, "wsSendText", "(I[B)Z");
      wsSendBinary_ = environment->GetStaticMethodID(
          httpClass_, "wsSendBinary", "(I[B)Z");
      wsClose_ = environment->GetStaticMethodID(
          httpClass_, "wsClose", "(IILjava/lang/String;)V");
    }
  } else {
    environment->ExceptionClear();
  }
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

JavaBridge::HttpResponse JavaBridge::httpRequest(const std::string& method,
                                                 const std::string& url,
                                                 const std::string& headersJson,
                                                 const std::vector<uint8_t>& body) {
  reanimated_core::assertNoCoreLockHeldForJsi();
  HttpResponse resp;
  if (vm_ == nullptr || httpClass_ == nullptr || httpRequest_ == nullptr) {
    resp.error = "WorkletsHttp is not initialized";
    return resp;
  }
  JNIEnv* environment = env();
  if (environment == nullptr) {
    resp.error = "JNIEnv unavailable";
    return resp;
  }
  jstring jMethod = environment->NewStringUTF(method.c_str());
  jstring jUrl = environment->NewStringUTF(url.c_str());
  jstring jHeaders = environment->NewStringUTF(headersJson.c_str());
  jbyteArray jBody = nullptr;
  if (!body.empty()) {
    jBody = environment->NewByteArray(static_cast<jsize>(body.size()));
    if (jBody != nullptr) {
      environment->SetByteArrayRegion(jBody, 0, static_cast<jsize>(body.size()),
                                      reinterpret_cast<const jbyte*>(body.data()));
    }
  }
  auto resultArr = static_cast<jobjectArray>(environment->CallStaticObjectMethod(
      httpClass_, httpRequest_, jMethod, jUrl, jHeaders, jBody));
  environment->DeleteLocalRef(jMethod);
  environment->DeleteLocalRef(jUrl);
  environment->DeleteLocalRef(jHeaders);
  if (jBody != nullptr) {
    environment->DeleteLocalRef(jBody);
  }
  if (environment->ExceptionCheck() == JNI_TRUE) {
    environment->ExceptionDescribe();
    environment->ExceptionClear();
    resp.error = "WorkletsHttp threw an exception";
    return resp;
  }
  if (resultArr == nullptr || environment->GetArrayLength(resultArr) < 6) {
    if (resultArr != nullptr) {
      environment->DeleteLocalRef(resultArr);
    }
    resp.error = "WorkletsHttp returned invalid result";
    return resp;
  }
  auto readStr = [&](jsize idx) -> std::string {
    auto s = static_cast<jstring>(environment->GetObjectArrayElement(resultArr, idx));
    if (s == nullptr) {
      return std::string();
    }
    const char* chars = environment->GetStringUTFChars(s, nullptr);
    std::string out = chars != nullptr ? std::string(chars) : std::string();
    if (chars != nullptr) {
      environment->ReleaseStringUTFChars(s, chars);
    }
    environment->DeleteLocalRef(s);
    return out;
  };
  jobject statusObj = environment->GetObjectArrayElement(resultArr, 0);
  if (statusObj != nullptr) {
    jclass intCls = environment->FindClass("java/lang/Integer");
    jmethodID intVal = environment->GetMethodID(intCls, "intValue", "()I");
    resp.status = static_cast<int32_t>(environment->CallIntMethod(statusObj, intVal));
    environment->DeleteLocalRef(intCls);
    environment->DeleteLocalRef(statusObj);
  }
  resp.statusText = readStr(1);
  resp.headersJson = readStr(2);
  auto bytesObj = static_cast<jbyteArray>(environment->GetObjectArrayElement(resultArr, 3));
  if (bytesObj != nullptr) {
    const jsize n = environment->GetArrayLength(bytesObj);
    if (n > 0) {
      resp.body.resize(static_cast<size_t>(n));
      environment->GetByteArrayRegion(bytesObj, 0, n,
                                      reinterpret_cast<jbyte*>(resp.body.data()));
    }
    environment->DeleteLocalRef(bytesObj);
  }
  resp.finalUrl = readStr(4);
  resp.error = readStr(5);
  if (environment->GetArrayLength(resultArr) >= 7) {
    if (auto* textBytes =
            static_cast<jbyteArray>(environment->GetObjectArrayElement(resultArr, 6))) {
      const jsize n = environment->GetArrayLength(textBytes);
      if (n > 0) {
        resp.decodedText.resize(static_cast<size_t>(n));
        environment->GetByteArrayRegion(textBytes, 0, n,
                                        reinterpret_cast<jbyte*>(resp.decodedText.data()));
      }
      environment->DeleteLocalRef(textBytes);
    }
  }
  environment->DeleteLocalRef(resultArr);
  return resp;
}

void JavaBridge::registerWsHandler(int32_t id, WsEventHandler handler) {
  std::lock_guard<std::mutex> guard(wsHandlersMu_);
  wsHandlers_[id] = std::move(handler);
}

void JavaBridge::unregisterWsHandler(int32_t id) {
  std::lock_guard<std::mutex> guard(wsHandlersMu_);
  wsHandlers_.erase(id);
}

void JavaBridge::dispatchWsEvent(int32_t id,
                                 int32_t kind,
                                 int32_t code,
                                 const std::string& text,
                                 const std::vector<uint8_t>& binary) {
  WsEventHandler handler;
  {
    std::lock_guard<std::mutex> guard(wsHandlersMu_);
    const auto it = wsHandlers_.find(id);
    if (it == wsHandlers_.end()) {
      return;
    }
    handler = it->second;
    if (kind == 4) {
      wsHandlers_.erase(it);
    }
  }
  if (handler) {
    handler(kind, code, text, binary);
  }
}

void JavaBridge::wsConnect(int32_t id, const std::string& url, const std::string& protocols) {
  if (httpClass_ == nullptr || wsConnect_ == nullptr) {
    return;
  }
  JNIEnv* environment = env();
  if (environment == nullptr) {
    return;
  }
  jstring jUrl = environment->NewStringUTF(url.c_str());
  jstring jProto = environment->NewStringUTF(protocols.c_str());
  environment->CallStaticVoidMethod(httpClass_, wsConnect_, static_cast<jint>(id), jUrl, jProto);
  if (environment->ExceptionCheck()) {
    environment->ExceptionClear();
  }
  environment->DeleteLocalRef(jUrl);
  environment->DeleteLocalRef(jProto);
}

bool JavaBridge::wsSendText(int32_t id, const std::string& text) {
  if (httpClass_ == nullptr || wsSendText_ == nullptr) {
    return false;
  }
  JNIEnv* environment = env();
  if (environment == nullptr) {
    return false;
  }
  jbyteArray jBytes = environment->NewByteArray(static_cast<jsize>(text.size()));
  if (!text.empty()) {
    environment->SetByteArrayRegion(jBytes, 0, static_cast<jsize>(text.size()),
                                    reinterpret_cast<const jbyte*>(text.data()));
  }
  const jboolean ok =
      environment->CallStaticBooleanMethod(httpClass_, wsSendText_, static_cast<jint>(id), jBytes);
  if (environment->ExceptionCheck()) {
    environment->ExceptionClear();
    environment->DeleteLocalRef(jBytes);
    return false;
  }
  environment->DeleteLocalRef(jBytes);
  return ok == JNI_TRUE;
}

bool JavaBridge::wsSendBinary(int32_t id, const std::vector<uint8_t>& data) {
  if (httpClass_ == nullptr || wsSendBinary_ == nullptr) {
    return false;
  }
  JNIEnv* environment = env();
  if (environment == nullptr) {
    return false;
  }
  jbyteArray jBytes = environment->NewByteArray(static_cast<jsize>(data.size()));
  if (!data.empty()) {
    environment->SetByteArrayRegion(jBytes, 0, static_cast<jsize>(data.size()),
                                    reinterpret_cast<const jbyte*>(data.data()));
  }
  const jboolean ok = environment->CallStaticBooleanMethod(
      httpClass_, wsSendBinary_, static_cast<jint>(id), jBytes);
  if (environment->ExceptionCheck()) {
    environment->ExceptionClear();
    environment->DeleteLocalRef(jBytes);
    return false;
  }
  environment->DeleteLocalRef(jBytes);
  return ok == JNI_TRUE;
}

void JavaBridge::wsClose(int32_t id, int32_t code, const std::string& reason) {
  if (httpClass_ == nullptr || wsClose_ == nullptr) {
    return;
  }
  JNIEnv* environment = env();
  if (environment == nullptr) {
    return;
  }
  jstring jReason = environment->NewStringUTF(reason.c_str());
  environment->CallStaticVoidMethod(httpClass_, wsClose_, static_cast<jint>(id),
                                    static_cast<jint>(code), jReason);
  if (environment->ExceptionCheck()) {
    environment->ExceptionClear();
  }
  environment->DeleteLocalRef(jReason);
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
