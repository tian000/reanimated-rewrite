#pragma once

// Immutable native value graph (P2, P3, P4).
//
// A `Frame` is the immutable C++ value tree that crosses runtime boundaries:
// once constructed and wrapped in `std::shared_ptr<const Frame>`, it holds no
// JSI handles and no mutable state, so any runtime can read it concurrently
// with zero locks and zero resend allocation.
//
// This header is JSI-free on purpose: the `reanimated_core` static library never
// includes <jsi/jsi.h>. The jsi::Value <-> Frame bridge lives in
// Frame/JsiFrameBridge.h, which is header-only and only included by JSI-aware
// targets (host gates, iOS, Android).
//
// Every bound in FrameLimits.h is checked on construction and re-verified by
// FrameValidator::validate (paired assertions, P2).

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "reanimated_core/Assert.h"
#include "reanimated_core/Frame/FrameLimits.h"

namespace reanimated_core {

// Kind tag of one immutable native value node.
enum class FrameTag : uint8_t {
  Undefined = 0,
  Null = 1,
  True = 2,
  False = 3,
  Number = 4,
  String = 5,
  Array = 6,
  Object = 7,
  ArrayBuffer = 8,
  TypedArray = 9,
  Map = 10,
  Set = 11,
  RegExp = 12,
  Error = 13,
  WorkletClosureRef = 14,
  RemoteFunctionRef = 15,
  HandleRef = 16,
};

inline constexpr uint8_t kFrameTagCount = 17;

[[nodiscard]] const char* frameTagName(FrameTag tag) noexcept;

// Why an encode/validate stopped. `Ok` is the only success value.
enum class FrameStatus : uint8_t {
  Ok = 0,
  DepthExceeded,
  Cycle,
  SizeExceeded,
  NodeLimitExceeded,
  ContainerLimitExceeded,
  StringTooLong,
  BlobTooLong,
  Unbalanced,
  Malformed,
  Truncated,
  TrailingBytes,
};

[[nodiscard]] const char* frameStatusName(FrameStatus status) noexcept;

// Element type of a TypedArray payload.
enum class FrameTypedArrayKind : uint8_t {
  Int8 = 0,
  Uint8 = 1,
  Uint8Clamped = 2,
  Int16 = 3,
  Uint16 = 4,
  Int32 = 5,
  Uint32 = 6,
  Float32 = 7,
  Float64 = 8,
  DataView = 9,
};

inline constexpr uint8_t kFrameTypedArrayKindCount = 10;

[[nodiscard]] uint32_t frameTypedArrayElementBytes(FrameTypedArrayKind kind) noexcept;

// Counters computed when sealing a Frame and re-derived by FrameValidator.
struct FrameStats {
  uint32_t nodeCount{0};
  uint32_t maxDepth{0};
  uint32_t containerCount{0};
  uint32_t refCount{0};
  size_t stringBytes{0};
  size_t blobBytes{0};
  size_t payloadBytes{0};
};

struct FrameProperty;
struct FrameMapEntry;
struct FrameArrayData;
struct FrameObjectData;
struct FrameMapData;

// One immutable native value node. No JSI pointers; plain C++ value semantics
// with immutable shared container payloads.
struct FrameValue {
  using Property = FrameProperty;
  using MapEntry = FrameMapEntry;
  struct TypedArray {
    FrameTypedArrayKind kind{FrameTypedArrayKind::Uint8};
    std::vector<uint8_t> bytes;
  };
  struct RegExp {
    std::string pattern;
    std::string flags;
  };
  struct Error {
    std::string name;
    std::string message;
    std::string stack;
  };
  struct WorkletClosureRef {
    uint64_t workletHash{0};
    uint64_t scopeId{0};
  };
  struct RemoteFunctionRef {
    uint64_t remoteId{0};
    uint32_t flags{0};
  };
  struct HandleRef {
    uint32_t slot{0};
    uint32_t generation{0};
    uint8_t handleKind{0};
  };

  using Payload =
      std::variant<std::monostate, double, std::string, std::shared_ptr<const FrameArrayData>,
                   std::shared_ptr<const FrameObjectData>, std::shared_ptr<const FrameMapData>,
                   std::vector<uint8_t>, TypedArray, RegExp, Error, WorkletClosureRef,
                   RemoteFunctionRef, HandleRef>;

  FrameTag tag{FrameTag::Undefined};
  Payload payload{std::monostate{}};

  [[nodiscard]] static FrameValue makeUndefined() noexcept {
    return FrameValue{FrameTag::Undefined, std::monostate{}};
  }
  [[nodiscard]] static FrameValue makeNull() noexcept {
    return FrameValue{FrameTag::Null, std::monostate{}};
  }
  [[nodiscard]] static FrameValue makeBool(bool value) noexcept {
    return FrameValue{value ? FrameTag::True : FrameTag::False, std::monostate{}};
  }
  [[nodiscard]] static FrameValue makeNumber(double value) noexcept {
    return FrameValue{FrameTag::Number, value};
  }
  [[nodiscard]] static FrameValue makeString(std::string utf8) noexcept {
    return FrameValue{FrameTag::String, std::move(utf8)};
  }
  [[nodiscard]] static FrameValue makeArray(std::vector<FrameValue> items);
  [[nodiscard]] static FrameValue makeObject(std::vector<FrameProperty> props);
  [[nodiscard]] static FrameValue makeArrayBuffer(std::vector<uint8_t> bytes) noexcept {
    return FrameValue{FrameTag::ArrayBuffer, std::move(bytes)};
  }
  [[nodiscard]] static FrameValue makeTypedArray(FrameTypedArrayKind kind,
                                                 std::vector<uint8_t> bytes) noexcept {
    return FrameValue{FrameTag::TypedArray, TypedArray{kind, std::move(bytes)}};
  }
  [[nodiscard]] static FrameValue makeMap(std::vector<FrameMapEntry> entries);
  [[nodiscard]] static FrameValue makeSet(std::vector<FrameValue> items);
  [[nodiscard]] static FrameValue makeRegExp(std::string pattern, std::string flags) noexcept {
    return FrameValue{FrameTag::RegExp, RegExp{std::move(pattern), std::move(flags)}};
  }
  [[nodiscard]] static FrameValue makeError(std::string name, std::string message,
                                            std::string stack) noexcept {
    return FrameValue{FrameTag::Error, Error{std::move(name), std::move(message), std::move(stack)}};
  }
  [[nodiscard]] static FrameValue makeWorkletClosureRef(uint64_t workletHash,
                                                        uint64_t scopeId) noexcept {
    return FrameValue{FrameTag::WorkletClosureRef, WorkletClosureRef{workletHash, scopeId}};
  }
  [[nodiscard]] static FrameValue makeRemoteFunctionRef(uint64_t remoteId,
                                                        uint32_t flags) noexcept {
    return FrameValue{FrameTag::RemoteFunctionRef, RemoteFunctionRef{remoteId, flags}};
  }
  [[nodiscard]] static FrameValue makeHandleRef(uint32_t slot, uint32_t generation,
                                                uint8_t handleKind) noexcept {
    return FrameValue{FrameTag::HandleRef, HandleRef{slot, generation, handleKind}};
  }
};

struct FrameProperty {
  std::string key;
  FrameValue value;
};

struct FrameMapEntry {
  FrameValue key;
  FrameValue value;
};

struct FrameArrayData {
  std::vector<FrameValue> items;
};

struct FrameObjectData {
  std::vector<FrameProperty> props;
};

struct FrameMapData {
  std::vector<FrameMapEntry> entries;
};

inline FrameValue FrameValue::makeArray(std::vector<FrameValue> items) {
  return FrameValue{FrameTag::Array, std::make_shared<const FrameArrayData>(
                                         FrameArrayData{std::move(items)})};
}
inline FrameValue FrameValue::makeObject(std::vector<FrameProperty> props) {
  return FrameValue{FrameTag::Object, std::make_shared<const FrameObjectData>(
                                          FrameObjectData{std::move(props)})};
}
inline FrameValue FrameValue::makeMap(std::vector<FrameMapEntry> entries) {
  return FrameValue{FrameTag::Map,
                    std::make_shared<const FrameMapData>(FrameMapData{std::move(entries)})};
}
inline FrameValue FrameValue::makeSet(std::vector<FrameValue> items) {
  return FrameValue{FrameTag::Set, std::make_shared<const FrameArrayData>(
                                       FrameArrayData{std::move(items)})};
}

// An immutable sealed native value tree. Only const access is exposed.
class Frame {
 public:
  Frame() = default;
  Frame(FrameValue root, const FrameStats& stats) noexcept;

  Frame(const Frame&) = default;
  Frame(Frame&&) noexcept = default;
  Frame& operator=(const Frame&) = default;
  Frame& operator=(Frame&&) noexcept = default;
  ~Frame() = default;

  // Validates `root` against FrameLimits and seals it into an immutable Frame.
  [[nodiscard]] static std::optional<Frame> create(FrameValue root,
                                                   FrameStatus* statusOut = nullptr);

  // Fast-path scalar constructors (never fail for bounded scalars).
  [[nodiscard]] static Frame fromUndefined() noexcept;
  [[nodiscard]] static Frame fromNull() noexcept;
  [[nodiscard]] static Frame fromBool(bool value) noexcept;
  [[nodiscard]] static Frame fromNumber(double value) noexcept;
  [[nodiscard]] static std::optional<Frame> fromString(std::string utf8);

  [[nodiscard]] const FrameValue& root() const noexcept { return root_; }
  [[nodiscard]] FrameTag tag() const noexcept { return root_.tag; }
  [[nodiscard]] size_t size() const noexcept { return stats_.payloadBytes; }
  [[nodiscard]] bool empty() const noexcept { return !sealed_; }
  [[nodiscard]] const FrameStats& stats() const noexcept { return stats_; }

 private:
  FrameValue root_{};
  FrameStats stats_{};
  bool sealed_{false};
};

// Walks an immutable Frame tree and checks every FrameLimits bound.
class FrameValidator {
 public:
  [[nodiscard]] static FrameStatus validate(const Frame& frame, FrameStats* stats = nullptr);
  [[nodiscard]] static FrameStatus validateValue(const FrameValue& root,
                                                 FrameStats* stats = nullptr);
};

}  // namespace reanimated_core
