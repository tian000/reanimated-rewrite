#include <jni.h>
#include <jsi/jsi.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

#include "reanimated_core/Assert.h"
#include "reanimated_core/Frame/Frame.h"
#include "reanimated_core/Frame/WorkletRegistry.h"
#include "reanimated_core/Runtime/BundleModeLoader.h"
#include "reanimated_core/Runtime/HandleTable.h"
#include "reanimated_core/Runtime/ReleaseQueue.h"
#include "reanimated_core/Runtime/RunLoop.h"
#include "reanimated_core/ThreadSafety.h"

namespace {

namespace jsi = facebook::jsi;
using namespace reanimated_core;

class AndroidWorkletsHostObject final : public jsi::HostObject {
 public:
  AndroidWorkletsHostObject() = default;

  jsi::Value get(jsi::Runtime& rt, const jsi::PropNameID& name) override {
    assertNoCoreLockHeldForJsi();
    const std::string key = name.utf8(rt);
    if (key == "getCoreProtocolVersion") {
      return jsi::Function::createFromHostFunction(
          rt, name, 0, [](jsi::Runtime&, const jsi::Value&, const jsi::Value*, size_t) {
            return jsi::Value(static_cast<int>(1));
          });
    }
    if (key == "getRuntimeKind") {
      return jsi::Function::createFromHostFunction(
          rt, name, 0, [](jsi::Runtime&, const jsi::Value&, const jsi::Value*, size_t) {
            return jsi::Value(static_cast<int>(1)); // RuntimeKind::RN
          });
    }
    if (key == "isBundleModeEnabled") {
      return jsi::Function::createFromHostFunction(
          rt, name, 0, [](jsi::Runtime& runtime, const jsi::Value&, const jsi::Value*, size_t) {
            const jsi::Value flag = runtime.global().getProperty(runtime, "__WORKLETS_BUNDLE_MODE__");
            return jsi::Value(flag.isBool() && flag.getBool());
          });
    }
    return jsi::Value::undefined();
  }

  std::vector<jsi::PropNameID> getPropertyNames(jsi::Runtime& rt) override {
    assertNoCoreLockHeldForJsi();
    std::vector<jsi::PropNameID> props;
    props.push_back(jsi::PropNameID::forAscii(rt, "getCoreProtocolVersion"));
    props.push_back(jsi::PropNameID::forAscii(rt, "getRuntimeKind"));
    props.push_back(jsi::PropNameID::forAscii(rt, "isBundleModeEnabled"));
    return props;
  }
};

} // namespace

extern "C" JNIEXPORT jboolean JNICALL
Java_com_reanimatedrewrite_worklets_WorkletsModule_nativeInstall(
    JNIEnv*,
    jobject,
    jlong jsiRuntimePtr) {
  if (jsiRuntimePtr == 0) {
    return JNI_FALSE;
  }
  assertNoCoreLockHeldForJsi();
  auto* rt = reinterpret_cast<jsi::Runtime*>(jsiRuntimePtr);
  auto host = std::make_shared<AndroidWorkletsHostObject>();
  rt->global().setProperty(
      *rt, "__reanimatedRewriteWorkletsNative", jsi::Object::createFromHostObject(*rt, host));
  return JNI_TRUE;
}
