#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace reanimated_core {

struct PropValue;
using PropMap = std::unordered_map<std::string, PropValue>;
using PropList = std::vector<PropValue>;

struct PropValue {
  std::variant<std::monostate, bool, double, std::string, PropList, PropMap> data;

  PropValue() = default;
  PropValue(std::nullptr_t) : data(std::monostate{}) {}
  PropValue(bool v) : data(v) {}
  PropValue(double v) : data(v) {}
  PropValue(int32_t v) : data(static_cast<double>(v)) {}
  PropValue(std::string v) : data(std::move(v)) {}
  PropValue(PropList v) : data(std::move(v)) {}
  PropValue(PropMap v) : data(std::move(v)) {}
};

struct ViewHandle {
  int32_t tag{-1};
  uint64_t generation{0};

  [[nodiscard]] bool valid() const noexcept { return tag >= 0 && generation > 0; }
};

struct MeasuredRect {
  double x{0.0};
  double y{0.0};
  double width{0.0};
  double height{0.0};
  double pageX{0.0};
  double pageY{0.0};
  bool ok{false};
};

// Narrow Fabric-only React Native adapter boundary (P7).
// All RN 0.88+ / Fabric / ShadowNode / CommitHook internals live behind this interface.
class RNAdapter {
 public:
  virtual ~RNAdapter() = default;

  virtual void applyPropsOverlay(const std::vector<std::pair<ViewHandle, PropMap>>& batch) = 0;
  virtual void scheduleFrame() = 0;
  virtual MeasuredRect measure(int32_t viewTag) = 0;
  virtual void scrollTo(int32_t viewTag, double x, double y, bool animated) = 0;
  virtual void dispatchCommand(int32_t viewTag, const std::string& commandName, const PropList& args) = 0;
  virtual void removeDetachedView(int32_t viewTag) = 0;
};

} // namespace reanimated_core
