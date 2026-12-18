#pragma once

// `globalThis.__workletsModuleProxy`: the object every Worklets operation of a
// runtime goes through (P3).
//
// One instance per runtime. It is a `jsi::HostObject` whose properties are host
// functions; the dispatch table is a single list of published names, so a method
// that exists in `workletsModuleProxy.d.ts` but not here (or the other way round)
// is caught by the name list rather than by a typo at call time.
//
// The proxy holds the engine and its own runtime id only: no jsi value, no
// runtime pointer (P4). Every call resolves the caller context through the engine,
// under the runtime the caller already owns.

#include <jsi/jsi.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "WorkletsEngine.h"

namespace rnw {

class WorkletsProxy final : public facebook::jsi::HostObject {
 public:
  WorkletsProxy(std::shared_ptr<WorkletsEngine> engine, uint32_t runtimeId);

  facebook::jsi::Value get(facebook::jsi::Runtime& runtime,
                           const facebook::jsi::PropNameID& name) override;
  void set(facebook::jsi::Runtime& runtime,
           const facebook::jsi::PropNameID& name,
           const facebook::jsi::Value& value) override;
  std::vector<facebook::jsi::PropNameID> getPropertyNames(facebook::jsi::Runtime& runtime) override;

  // The published method names, in declaration order. Used by get() (is this a
  // method?) and by getPropertyNames() (what does this object expose?).
  [[nodiscard]] static const std::vector<const char*>& methodNames();

 private:
  // Static so a host function handed to JS never captures a `this` that could
  // outlive the host object.
  static facebook::jsi::Value dispatchCall(const std::shared_ptr<WorkletsEngine>& engine,
                                           uint32_t runtimeId,
                                           RuntimeContext& context,
                                           const std::string& name,
                                           const facebook::jsi::Value* args,
                                           size_t count);

  std::shared_ptr<WorkletsEngine> engine_;
  uint32_t runtimeId_{0};
};

}  // namespace rnw
