#include <jni.h>
#include <jsi/jsi.h>

#include <memory>
#include <string>
#include <vector>

#include "reanimated_core/Assert.h"
#include "reanimated_core/RNAdapter.h"
#include "reanimated_core/Reanimated/ReanimatedEngine.h"
#include "reanimated_core/ThreadSafety.h"

namespace {

namespace jsi = facebook::jsi;
using namespace reanimated_core;
using namespace reanimated_core::reanimated;

class AndroidFabricAdapter final : public RNAdapter {
 public:
  void applyPropsOverlay(const std::vector<std::pair<ViewHandle, PropMap>>& batch) override {
    assertNoCoreLockHeldForJsi();
    (void)batch;
  }
  void scheduleFrame() override {}
  MeasuredRect measure(int32_t) override { return MeasuredRect{}; }
  void scrollTo(int32_t, double, double, bool) override {}
  void dispatchCommand(int32_t, const std::string&, const PropList&) override {}
  void removeDetachedView(int32_t) override { assertNoCoreLockHeldForJsi(); }
};

class AndroidReanimatedHostObject final : public jsi::HostObject {
 public:
  AndroidReanimatedHostObject() : engine_(adapter_) {}

  jsi::Value get(jsi::Runtime& rt, const jsi::PropNameID& name) override {
    assertNoCoreLockHeldForJsi();
    const std::string key = name.utf8(rt);
    if (key == "onFrameTick") {
      return jsi::Function::createFromHostFunction(
          rt, name, 1, [this](jsi::Runtime&, const jsi::Value&, const jsi::Value* args, size_t count) {
            const double nowMs = (count >= 1 && args[0].isNumber()) ? args[0].asNumber() : 0.0;
            const FrameTickSummary summary = engine_.onFrameTick(nowMs);
            return jsi::Value(static_cast<double>(summary.viewsFlushed));
          });
    }
    if (key == "droppedStaleCount") {
      return jsi::Function::createFromHostFunction(
          rt, name, 0, [this](jsi::Runtime&, const jsi::Value&, const jsi::Value*, size_t) {
            return jsi::Value(static_cast<double>(engine_.overlay().stats().droppedStaleCount));
          });
    }
    return jsi::Value::undefined();
  }

  std::vector<jsi::PropNameID> getPropertyNames(jsi::Runtime& rt) override {
    assertNoCoreLockHeldForJsi();
    std::vector<jsi::PropNameID> props;
    props.push_back(jsi::PropNameID::forAscii(rt, "onFrameTick"));
    props.push_back(jsi::PropNameID::forAscii(rt, "droppedStaleCount"));
    return props;
  }

 private:
  AndroidFabricAdapter adapter_{};
  ReanimatedEngine engine_;
};

} // namespace

extern "C" JNIEXPORT jboolean JNICALL
Java_com_reanimatedrewrite_reanimated_ReanimatedModule_nativeInstall(
    JNIEnv*,
    jobject,
    jlong jsiRuntimePtr) {
  if (jsiRuntimePtr == 0) {
    return JNI_FALSE;
  }
  assertNoCoreLockHeldForJsi();
  auto* rt = reinterpret_cast<jsi::Runtime*>(jsiRuntimePtr);
  auto host = std::make_shared<AndroidReanimatedHostObject>();
  rt->global().setProperty(
      *rt, "__reanimatedRewriteEngineNative", jsi::Object::createFromHostObject(*rt, host));
  return JNI_TRUE;
}
