#pragma once

// Immutable flat contiguous binary Frame codec (P2, P3, P4).
//
// A Frame is the only representation a value takes when it crosses a runtime
// boundary: one contiguous little-endian byte stream that is immutable once
// published. Encoding appends into a single reusable buffer (no per-node heap
// allocation, one allocation per published frame); decoding is a bounded pull
// walk with no recursion and no allocation at all.
//
// This header is JSI-free on purpose: the `reanimated_core` static library never
// includes <jsi/jsi.h>. The jsi::Value <-> Frame bridge lives in
// Frame/JsiFrameBridge.h, which is header-only and only included by JSI-aware
// targets (host gates, iOS, Android).
//
// Every bound is checked on both sides (paired assertions, P2): the writer
// refuses to emit an out-of-bounds frame and the reader/validator refuses to
// accept one.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "reanimated_core/Assert.h"
#include "reanimated_core/Frame/FrameLimits.h"

namespace reanimated_core {

// Wire tag of one value. The numeric value is the on-wire byte: never renumber.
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

// Why an encode/decode stopped. `Ok` is the only success value.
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

// Element type of a TypedArray payload. Never renumber: it is the wire byte.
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

// Counters computed while encoding and re-derived by the validator on decode.
struct FrameStats {
  uint32_t nodeCount{0};
  uint32_t maxDepth{0};
  uint32_t containerCount{0};
  uint32_t refCount{0};
  size_t stringBytes{0};
  size_t blobBytes{0};
  size_t payloadBytes{0};
};

// An immutable encoded frame. Only const access is exposed; construction goes
// through FrameWriter so the header is always well formed.
class Frame {
 public:
  Frame() = default;
  Frame(std::vector<uint8_t> bytes, const FrameStats& stats);

  Frame(const Frame&) = default;
  Frame(Frame&&) noexcept = default;
  Frame& operator=(const Frame&) = default;
  Frame& operator=(Frame&&) noexcept = default;
  ~Frame() = default;

  [[nodiscard]] const uint8_t* data() const noexcept { return bytes_.data(); }
  [[nodiscard]] size_t size() const noexcept { return bytes_.size(); }
  [[nodiscard]] bool empty() const noexcept { return bytes_.empty(); }
  [[nodiscard]] const FrameStats& stats() const noexcept { return stats_; }
  [[nodiscard]] std::string_view bytes() const noexcept {
    return std::string_view(reinterpret_cast<const char*>(bytes_.data()), bytes_.size());
  }

 private:
  std::vector<uint8_t> bytes_;
  FrameStats stats_{};
};

// Append-only encoder into one contiguous buffer.
//
// Usage:
//   FrameWriter writer;
//   writer.beginObject(identity, 2);
//   writer.writePropertyName("x"); writer.writeNumber(1.0);
//   writer.writePropertyName("y"); writer.beginArray(0, 1); writer.writeNull(); writer.endContainer();
//   writer.endContainer();
//   std::optional<Frame> frame = writer.finish();
//
// `identity` is an opaque native identity of a container (a HostObject pointer,
// an ArrayBuffer data pointer, a worklet hash ...). Passing a non-zero identity
// enables cycle detection for that container; passing 0 disables it and leaves
// the depth bound as the only guard. A repeated identity on the current encode
// path is reported as FrameStatus::Cycle instead of recursing.
class FrameWriter {
 public:
  explicit FrameWriter(size_t reserveBytes = kFrameInitialBytes);
  FrameWriter(const FrameWriter&) = delete;
  FrameWriter& operator=(const FrameWriter&) = delete;
  ~FrameWriter() = default;

  // Reuse the buffer across frames (desktop/large-data-tick-churn): keeps the
  // capacity and resets every counter.
  void reset() noexcept;

  [[nodiscard]] bool writeUndefined();
  [[nodiscard]] bool writeNull();
  [[nodiscard]] bool writeBool(bool value);
  [[nodiscard]] bool writeNumber(double value);
  [[nodiscard]] bool writeString(std::string_view utf8);

  [[nodiscard]] bool beginArray(uint64_t identity, uint32_t count);
  [[nodiscard]] bool beginObject(uint64_t identity, uint32_t count);
  [[nodiscard]] bool beginMap(uint64_t identity, uint32_t entryCount);
  [[nodiscard]] bool beginSet(uint64_t identity, uint32_t count);

  // Only valid inside an Object, exactly once before each of its values.
  [[nodiscard]] bool writePropertyName(std::string_view utf8);

  [[nodiscard]] bool writeArrayBuffer(uint64_t identity, std::string_view bytes);
  [[nodiscard]] bool writeTypedArray(FrameTypedArrayKind kind, uint64_t identity,
                                     std::string_view bytes);
  [[nodiscard]] bool writeRegExp(std::string_view pattern, std::string_view flags);
  [[nodiscard]] bool writeError(std::string_view name, std::string_view message,
                                std::string_view stack);

  [[nodiscard]] bool writeWorkletClosureRef(uint64_t workletHash, uint64_t scopeId);
  [[nodiscard]] bool writeRemoteFunctionRef(uint64_t remoteId, uint32_t flags);
  [[nodiscard]] bool writeHandleRef(uint32_t slot, uint32_t generation, uint8_t handleKind);

  // Closes the innermost container, asserting its declared entry count was
  // written exactly once.
  [[nodiscard]] bool endContainer();

  // Publishes the frame (one allocation). Returns nullopt when the writer is in
  // an error state or the frame is structurally incomplete.
  [[nodiscard]] std::optional<Frame> finish();

  [[nodiscard]] FrameStatus status() const noexcept { return status_; }
  [[nodiscard]] uint32_t nodeCount() const noexcept { return stats_.nodeCount; }
  [[nodiscard]] uint32_t depth() const noexcept { return depth_; }
  [[nodiscard]] size_t bytesWritten() const noexcept { return bytes_.size(); }
  [[nodiscard]] uint64_t cycleDetections() const noexcept { return cycles_; }

 private:
  struct WriterFrame {
    FrameTag tag{FrameTag::Array};
    uint32_t declaredCount{0};
    uint32_t writtenCount{0};
    uint64_t identity{0};
    bool expectsName{false};
  };

  [[nodiscard]] bool fail(FrameStatus reason) noexcept;
  [[nodiscard]] bool ensureCapacity(size_t extraBytes);
  [[nodiscard]] bool noteValueStart();
  [[nodiscard]] bool beginContainer(FrameTag tag, uint64_t identity, uint32_t wireCount,
                                    uint32_t valueQuota);
  [[nodiscard]] bool identityOnPath(uint64_t identity) const noexcept;

  std::vector<uint8_t> bytes_;
  WriterFrame stack_[kFrameMaxDepth];
  FrameStats stats_{};
  FrameStatus status_{FrameStatus::Ok};
  uint32_t depth_{0};
  bool rootWritten_{false};
  uint64_t cycles_{0};
};

// Bounded pull decoder over one immutable Frame. Every read validates bounds and
// the nesting depth; `status()` reports the first violation.
class FrameReader {
 public:
  explicit FrameReader(const Frame& frame) noexcept;

  FrameReader(const FrameReader&) = delete;
  FrameReader& operator=(const FrameReader&) = delete;
  ~FrameReader() = default;

  // Consumes the tag byte of the next value.
  [[nodiscard]] bool next(FrameTag& tag);

  [[nodiscard]] bool readNumber(double& value);
  [[nodiscard]] bool readString(std::string_view& value);

  // Container entry count (Map returns its entry count; the wire carries
  // 2 * entryCount values).
  [[nodiscard]] bool readContainerCount(uint32_t& count);
  [[nodiscard]] bool readPropertyName(std::string_view& key);
  [[nodiscard]] bool endContainer();

  [[nodiscard]] bool readBlob(std::string_view& bytes);
  [[nodiscard]] bool readTypedArray(FrameTypedArrayKind& kind, std::string_view& bytes);
  [[nodiscard]] bool readRegExp(std::string_view& pattern, std::string_view& flags);
  [[nodiscard]] bool readError(std::string_view& name, std::string_view& message,
                              std::string_view& stack);
  [[nodiscard]] bool readWorkletClosureRef(uint64_t& workletHash, uint64_t& scopeId);
  [[nodiscard]] bool readRemoteFunctionRef(uint64_t& remoteId, uint32_t& flags);
  [[nodiscard]] bool readHandleRef(uint32_t& slot, uint32_t& generation, uint8_t& handleKind);

  [[nodiscard]] bool atEnd() const noexcept { return offset_ >= size_; }
  [[nodiscard]] size_t offset() const noexcept { return offset_; }
  [[nodiscard]] uint32_t depth() const noexcept { return depth_; }
  [[nodiscard]] uint32_t nodeCount() const noexcept { return nodes_; }
  [[nodiscard]] FrameStatus status() const noexcept { return status_; }

 private:
  [[nodiscard]] bool fail(FrameStatus reason) noexcept;
  [[nodiscard]] bool readByte(uint8_t& value);
  [[nodiscard]] bool readU32(uint32_t& value);
  [[nodiscard]] bool readU64(uint64_t& value);
  [[nodiscard]] bool readLengthPrefixed(size_t maxBytes, std::string_view& value);

  const uint8_t* data_{nullptr};
  size_t size_{0};
  size_t offset_{0};
  uint32_t depth_{0};
  uint32_t nodes_{0};
  FrameStatus status_{FrameStatus::Ok};
};

// Full structural validation: header, bounds, nesting, declared entry counts,
// no trailing bytes. Re-derives FrameStats so the encode side and the decode
// side are paired assertions over the same invariants.
class FrameValidator {
 public:
  // Returns FrameStatus::Ok and leaves `stats` (when given) populated.
  [[nodiscard]] static FrameStatus validate(const Frame& frame, FrameStats* stats = nullptr);
};

} // namespace reanimated_core
