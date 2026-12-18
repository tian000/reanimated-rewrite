#include "reanimated_core/Frame/Frame.h"

#include <cstring>
#include <utility>

#include "reanimated_core/CoreLimits.h"

namespace reanimated_core {

namespace {

constexpr uint8_t kFrameMagic[3] = {'R', 'W', 'F'};

// Little-endian helpers: the wire format is defined as little-endian so a frame
// written on one platform decodes identically on another.
void appendU32(std::vector<uint8_t>& out, uint32_t value) {
  out.push_back(static_cast<uint8_t>(value & 0xFFu));
  out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));
  out.push_back(static_cast<uint8_t>((value >> 16) & 0xFFu));
  out.push_back(static_cast<uint8_t>((value >> 24) & 0xFFu));
}

void appendU64(std::vector<uint8_t>& out, uint64_t value) {
  for (uint32_t shift = 0; shift < 64; shift += 8) {
    out.push_back(static_cast<uint8_t>((value >> shift) & 0xFFu));
  }
}

void storeU32(uint8_t* dst, uint32_t value) noexcept {
  dst[0] = static_cast<uint8_t>(value & 0xFFu);
  dst[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
  dst[2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
  dst[3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
}

[[nodiscard]] uint32_t loadU32(const uint8_t* src) noexcept {
  return static_cast<uint32_t>(src[0]) | (static_cast<uint32_t>(src[1]) << 8) |
         (static_cast<uint32_t>(src[2]) << 16) | (static_cast<uint32_t>(src[3]) << 24);
}

[[nodiscard]] uint64_t loadU64(const uint8_t* src) noexcept {
  uint64_t value = 0;
  for (uint32_t index = 0; index < 8; ++index) {
    value |= static_cast<uint64_t>(src[index]) << (8u * index);
  }
  return value;
}

[[nodiscard]] bool isValidTag(uint8_t raw) noexcept {
  return raw < kFrameTagCount;
}

// Pair of helpers used by both the writer's `noteValueStart` and the validator:
// a Map carries two values per entry.
[[nodiscard]] uint32_t wireValueCount(FrameTag tag, uint32_t declaredCount) noexcept {
  return (tag == FrameTag::Map) ? declaredCount * 2u : declaredCount;
}

} // namespace

const char* frameTagName(FrameTag tag) noexcept {
  switch (tag) {
    case FrameTag::Undefined:
      return "Undefined";
    case FrameTag::Null:
      return "Null";
    case FrameTag::True:
      return "True";
    case FrameTag::False:
      return "False";
    case FrameTag::Number:
      return "Number";
    case FrameTag::String:
      return "String";
    case FrameTag::Array:
      return "Array";
    case FrameTag::Object:
      return "Object";
    case FrameTag::ArrayBuffer:
      return "ArrayBuffer";
    case FrameTag::TypedArray:
      return "TypedArray";
    case FrameTag::Map:
      return "Map";
    case FrameTag::Set:
      return "Set";
    case FrameTag::RegExp:
      return "RegExp";
    case FrameTag::Error:
      return "Error";
    case FrameTag::WorkletClosureRef:
      return "WorkletClosureRef";
    case FrameTag::RemoteFunctionRef:
      return "RemoteFunctionRef";
    case FrameTag::HandleRef:
      return "HandleRef";
  }
  RW_UNREACHABLE();
}

const char* frameStatusName(FrameStatus status) noexcept {
  switch (status) {
    case FrameStatus::Ok:
      return "Ok";
    case FrameStatus::DepthExceeded:
      return "DepthExceeded";
    case FrameStatus::Cycle:
      return "Cycle";
    case FrameStatus::SizeExceeded:
      return "SizeExceeded";
    case FrameStatus::NodeLimitExceeded:
      return "NodeLimitExceeded";
    case FrameStatus::ContainerLimitExceeded:
      return "ContainerLimitExceeded";
    case FrameStatus::StringTooLong:
      return "StringTooLong";
    case FrameStatus::BlobTooLong:
      return "BlobTooLong";
    case FrameStatus::Unbalanced:
      return "Unbalanced";
    case FrameStatus::Malformed:
      return "Malformed";
    case FrameStatus::Truncated:
      return "Truncated";
    case FrameStatus::TrailingBytes:
      return "TrailingBytes";
  }
  RW_UNREACHABLE();
}

uint32_t frameTypedArrayElementBytes(FrameTypedArrayKind kind) noexcept {
  switch (kind) {
    case FrameTypedArrayKind::Int8:
    case FrameTypedArrayKind::Uint8:
    case FrameTypedArrayKind::Uint8Clamped:
      return 1;
    case FrameTypedArrayKind::Int16:
    case FrameTypedArrayKind::Uint16:
      return 2;
    case FrameTypedArrayKind::Int32:
    case FrameTypedArrayKind::Uint32:
    case FrameTypedArrayKind::Float32:
      return 4;
    case FrameTypedArrayKind::Float64:
      return 8;
    case FrameTypedArrayKind::DataView:
      return 1;
  }
  RW_UNREACHABLE();
}

// --- Frame ------------------------------------------------------------------

Frame::Frame(std::vector<uint8_t> bytes, const FrameStats& stats)
    : bytes_(std::move(bytes)), stats_(stats) {
  // Paired assertion: a Frame is always a well-formed header + payload.
  RW_ASSERT(bytes_.size() >= kFrameHeaderBytes);
  RW_ASSERT(bytes_[0] == kFrameMagic[0]);
  RW_ASSERT(bytes_[1] == kFrameMagic[1]);
  RW_ASSERT(bytes_[2] == kFrameMagic[2]);
  RW_ASSERT(bytes_[3] == kFrameVersion);
  RW_ASSERT(loadU32(bytes_.data() + 4) == stats_.nodeCount);
  RW_ASSERT(stats_.payloadBytes == bytes_.size() - kFrameHeaderBytes);
  RW_ASSERT(bytes_.size() <= kFrameMaxBytes);
}

// --- FrameWriter ------------------------------------------------------------

FrameWriter::FrameWriter(size_t reserveBytes) {
  const size_t reserve = (reserveBytes == 0) ? kFrameInitialBytes : reserveBytes;
  bytes_.reserve(reserve < kFrameMaxBytes ? reserve : kFrameMaxBytes);
  reset();
}

void FrameWriter::reset() noexcept {
  bytes_.clear();
  bytes_.push_back(kFrameMagic[0]);
  bytes_.push_back(kFrameMagic[1]);
  bytes_.push_back(kFrameMagic[2]);
  bytes_.push_back(static_cast<uint8_t>(kFrameVersion));
  appendU32(bytes_, 0); // node count, patched in finish()
  appendU32(bytes_, 0); // reserved flags
  RW_ASSERT(bytes_.size() == kFrameHeaderBytes);
  stats_ = FrameStats{};
  status_ = FrameStatus::Ok;
  depth_ = 0;
  rootWritten_ = false;
  cycles_ = 0;
  for (uint32_t index = 0; index < kFrameMaxDepth; ++index) {
    stack_[index] = WriterFrame{};
  }
}

bool FrameWriter::fail(FrameStatus reason) noexcept {
  // First failure wins: later writes never mask the root cause.
  if (status_ == FrameStatus::Ok) {
    status_ = reason;
  }
  return false;
}

bool FrameWriter::ensureCapacity(size_t extraBytes) {
  RW_ASSERT(extraBytes <= kFrameMaxBytes);
  if (bytes_.size() + extraBytes > kFrameMaxBytes) {
    return fail(FrameStatus::SizeExceeded);
  }
  return true;
}

bool FrameWriter::identityOnPath(uint64_t identity) const noexcept {
  for (uint32_t index = 0; index < depth_; ++index) {
    if (stack_[index].identity == identity) {
      return true;
    }
  }
  return false;
}

bool FrameWriter::noteValueStart() {
  RW_ASSERT(depth_ <= kFrameMaxDepth);
  if (stats_.nodeCount >= kFrameMaxNodes) {
    return fail(FrameStatus::NodeLimitExceeded);
  }
  if (depth_ == 0) {
    if (rootWritten_) {
      return fail(FrameStatus::Unbalanced);
    }
    rootWritten_ = true;
    stats_.nodeCount += 1;
    return true;
  }
  WriterFrame& top = stack_[depth_ - 1];
  if (top.writtenCount >= top.declaredCount) {
    return fail(FrameStatus::Unbalanced);
  }
  if (top.tag == FrameTag::Object) {
    if (!top.expectsName) {
      return fail(FrameStatus::Unbalanced);
    }
    top.expectsName = false;
  }
  top.writtenCount += 1;
  stats_.nodeCount += 1;
  return true;
}

bool FrameWriter::writeUndefined() {
  if (status_ != FrameStatus::Ok || !noteValueStart()) {
    return false;
  }
  bytes_.push_back(static_cast<uint8_t>(FrameTag::Undefined));
  return true;
}

bool FrameWriter::writeNull() {
  if (status_ != FrameStatus::Ok || !noteValueStart()) {
    return false;
  }
  bytes_.push_back(static_cast<uint8_t>(FrameTag::Null));
  return true;
}

bool FrameWriter::writeBool(bool value) {
  if (status_ != FrameStatus::Ok || !noteValueStart()) {
    return false;
  }
  bytes_.push_back(static_cast<uint8_t>(value ? FrameTag::True : FrameTag::False));
  return true;
}

bool FrameWriter::writeNumber(double value) {
  if (status_ != FrameStatus::Ok || !noteValueStart() || !ensureCapacity(1 + 8)) {
    return false;
  }
  bytes_.push_back(static_cast<uint8_t>(FrameTag::Number));
  uint64_t bits = 0;
  static_assert(sizeof(bits) == sizeof(value));
  std::memcpy(&bits, &value, sizeof(bits));
  appendU64(bytes_, bits);
  return true;
}

bool FrameWriter::writeString(std::string_view utf8) {
  if (status_ != FrameStatus::Ok || !noteValueStart()) {
    return false;
  }
  if (utf8.size() > kFrameMaxStringBytes) {
    return fail(FrameStatus::StringTooLong);
  }
  if (!ensureCapacity(1 + 4 + utf8.size())) {
    return false;
  }
  bytes_.push_back(static_cast<uint8_t>(FrameTag::String));
  appendU32(bytes_, static_cast<uint32_t>(utf8.size()));
  bytes_.insert(bytes_.end(), utf8.begin(), utf8.end());
  stats_.stringBytes += utf8.size();
  return true;
}

bool FrameWriter::beginContainer(FrameTag tag, uint64_t identity, uint32_t wireCount,
                                uint32_t valueQuota) {
  if (status_ != FrameStatus::Ok || !noteValueStart()) {
    return false;
  }
  if (depth_ >= kFrameMaxDepth) {
    return fail(FrameStatus::DepthExceeded);
  }
  if (wireCount > kFrameMaxContainerEntries) {
    return fail(FrameStatus::ContainerLimitExceeded);
  }
  if (identity != 0 && identityOnPath(identity)) {
    cycles_ += 1;
    return fail(FrameStatus::Cycle);
  }
  if (!ensureCapacity(1 + 4)) {
    return false;
  }
  bytes_.push_back(static_cast<uint8_t>(tag));
  appendU32(bytes_, wireCount);

  WriterFrame& frame = stack_[depth_];
  frame.tag = tag;
  frame.declaredCount = valueQuota;
  frame.writtenCount = 0;
  frame.identity = identity;
  frame.expectsName = false;
  depth_ += 1;
  stats_.containerCount += 1;
  if (depth_ > stats_.maxDepth) {
    stats_.maxDepth = depth_;
  }
  return true;
}

bool FrameWriter::beginArray(uint64_t identity, uint32_t count) {
  return beginContainer(FrameTag::Array, identity, count, count);
}

bool FrameWriter::beginSet(uint64_t identity, uint32_t count) {
  return beginContainer(FrameTag::Set, identity, count, count);
}

bool FrameWriter::beginObject(uint64_t identity, uint32_t count) {
  return beginContainer(FrameTag::Object, identity, count, count);
}

bool FrameWriter::beginMap(uint64_t identity, uint32_t entryCount) {
  // A Map carries 2 values per entry: the wire count is the entry count, the
  // value quota is twice that.
  return beginContainer(FrameTag::Map, identity, entryCount, entryCount * 2u);
}

bool FrameWriter::writePropertyName(std::string_view utf8) {
  if (status_ != FrameStatus::Ok) {
    return false;
  }
  if (depth_ == 0) {
    return fail(FrameStatus::Unbalanced);
  }
  WriterFrame& top = stack_[depth_ - 1];
  if (top.tag != FrameTag::Object || top.expectsName) {
    return fail(FrameStatus::Unbalanced);
  }
  if (top.writtenCount >= top.declaredCount) {
    return fail(FrameStatus::Unbalanced);
  }
  if (utf8.size() > kFrameMaxStringBytes) {
    return fail(FrameStatus::StringTooLong);
  }
  if (!ensureCapacity(4 + utf8.size())) {
    return false;
  }
  appendU32(bytes_, static_cast<uint32_t>(utf8.size()));
  bytes_.insert(bytes_.end(), utf8.begin(), utf8.end());
  top.expectsName = true;
  stats_.stringBytes += utf8.size();
  return true;
}

bool FrameWriter::writeArrayBuffer(uint64_t identity, std::string_view bytes) {
  if (status_ != FrameStatus::Ok || !noteValueStart()) {
    return false;
  }
  if (bytes.size() > kFrameMaxBlobBytes) {
    return fail(FrameStatus::BlobTooLong);
  }
  if (identity != 0 && identityOnPath(identity)) {
    cycles_ += 1;
    return fail(FrameStatus::Cycle);
  }
  if (!ensureCapacity(1 + 4 + bytes.size())) {
    return false;
  }
  bytes_.push_back(static_cast<uint8_t>(FrameTag::ArrayBuffer));
  appendU32(bytes_, static_cast<uint32_t>(bytes.size()));
  bytes_.insert(bytes_.end(), bytes.begin(), bytes.end());
  stats_.blobBytes += bytes.size();
  return true;
}

bool FrameWriter::writeTypedArray(FrameTypedArrayKind kind, uint64_t identity,
                                 std::string_view bytes) {
  if (status_ != FrameStatus::Ok || !noteValueStart()) {
    return false;
  }
  const uint32_t elementBytes = frameTypedArrayElementBytes(kind);
  RW_ASSERT(elementBytes > 0);
  if (bytes.size() > kFrameMaxBlobBytes) {
    return fail(FrameStatus::BlobTooLong);
  }
  // Paired assertion: a typed array payload is a whole number of elements.
  RW_ASSERT(bytes.size() % elementBytes == 0);
  if (identity != 0 && identityOnPath(identity)) {
    cycles_ += 1;
    return fail(FrameStatus::Cycle);
  }
  if (!ensureCapacity(1 + 1 + 4 + bytes.size())) {
    return false;
  }
  bytes_.push_back(static_cast<uint8_t>(FrameTag::TypedArray));
  bytes_.push_back(static_cast<uint8_t>(kind));
  appendU32(bytes_, static_cast<uint32_t>(bytes.size()));
  bytes_.insert(bytes_.end(), bytes.begin(), bytes.end());
  stats_.blobBytes += bytes.size();
  return true;
}

bool FrameWriter::writeRegExp(std::string_view pattern, std::string_view flags) {
  if (status_ != FrameStatus::Ok || !noteValueStart()) {
    return false;
  }
  if (pattern.size() > kFrameMaxStringBytes || flags.size() > kFrameMaxStringBytes) {
    return fail(FrameStatus::StringTooLong);
  }
  if (!ensureCapacity(1 + 8 + pattern.size() + flags.size())) {
    return false;
  }
  bytes_.push_back(static_cast<uint8_t>(FrameTag::RegExp));
  appendU32(bytes_, static_cast<uint32_t>(pattern.size()));
  bytes_.insert(bytes_.end(), pattern.begin(), pattern.end());
  appendU32(bytes_, static_cast<uint32_t>(flags.size()));
  bytes_.insert(bytes_.end(), flags.begin(), flags.end());
  stats_.stringBytes += pattern.size() + flags.size();
  return true;
}

bool FrameWriter::writeError(std::string_view name, std::string_view message,
                            std::string_view stack) {
  if (status_ != FrameStatus::Ok || !noteValueStart()) {
    return false;
  }
  const size_t total = name.size() + message.size() + stack.size();
  if (name.size() > kFrameMaxStringBytes || message.size() > kFrameMaxStringBytes ||
      stack.size() > kFrameMaxStringBytes || total > kFrameMaxBlobBytes) {
    return fail(FrameStatus::StringTooLong);
  }
  if (!ensureCapacity(1 + 12 + total)) {
    return false;
  }
  bytes_.push_back(static_cast<uint8_t>(FrameTag::Error));
  appendU32(bytes_, static_cast<uint32_t>(name.size()));
  bytes_.insert(bytes_.end(), name.begin(), name.end());
  appendU32(bytes_, static_cast<uint32_t>(message.size()));
  bytes_.insert(bytes_.end(), message.begin(), message.end());
  appendU32(bytes_, static_cast<uint32_t>(stack.size()));
  bytes_.insert(bytes_.end(), stack.begin(), stack.end());
  stats_.stringBytes += total;
  return true;
}

bool FrameWriter::writeWorkletClosureRef(uint64_t workletHash, uint64_t scopeId) {
  if (status_ != FrameStatus::Ok || !noteValueStart() || !ensureCapacity(1 + 16)) {
    return false;
  }
  bytes_.push_back(static_cast<uint8_t>(FrameTag::WorkletClosureRef));
  appendU64(bytes_, workletHash);
  appendU64(bytes_, scopeId);
  stats_.refCount += 1;
  return true;
}

bool FrameWriter::writeRemoteFunctionRef(uint64_t remoteId, uint32_t flags) {
  if (status_ != FrameStatus::Ok || !noteValueStart() || !ensureCapacity(1 + 12)) {
    return false;
  }
  bytes_.push_back(static_cast<uint8_t>(FrameTag::RemoteFunctionRef));
  appendU64(bytes_, remoteId);
  appendU32(bytes_, flags);
  stats_.refCount += 1;
  return true;
}

bool FrameWriter::writeHandleRef(uint32_t slot, uint32_t generation, uint8_t handleKind) {
  if (status_ != FrameStatus::Ok || !noteValueStart() || !ensureCapacity(1 + 9)) {
    return false;
  }
  bytes_.push_back(static_cast<uint8_t>(FrameTag::HandleRef));
  appendU32(bytes_, slot);
  appendU32(bytes_, generation);
  bytes_.push_back(handleKind);
  stats_.refCount += 1;
  return true;
}

bool FrameWriter::endContainer() {
  if (status_ != FrameStatus::Ok) {
    return false;
  }
  if (depth_ == 0) {
    return fail(FrameStatus::Unbalanced);
  }
  const WriterFrame& top = stack_[depth_ - 1];
  // Paired assertion: every declared entry was written exactly once.
  if (top.writtenCount != top.declaredCount || top.expectsName) {
    return fail(FrameStatus::Unbalanced);
  }
  depth_ -= 1;
  stack_[depth_] = WriterFrame{};
  return true;
}

std::optional<Frame> FrameWriter::finish() {
  if (status_ != FrameStatus::Ok) {
    return std::nullopt;
  }
  if (depth_ != 0 || !rootWritten_) {
    (void)fail(FrameStatus::Unbalanced);
    return std::nullopt;
  }
  RW_ASSERT(bytes_.size() >= kFrameHeaderBytes);
  storeU32(bytes_.data() + 4, stats_.nodeCount);
  stats_.payloadBytes = bytes_.size() - kFrameHeaderBytes;
  std::vector<uint8_t> copy(bytes_);
  return Frame(std::move(copy), stats_);
}

// --- FrameReader ------------------------------------------------------------

FrameReader::FrameReader(const Frame& frame) noexcept
    : data_(frame.data()), size_(frame.size()) {
  if (size_ < kFrameHeaderBytes) {
    (void)fail(FrameStatus::Truncated);
    return;
  }
  if (data_[0] != kFrameMagic[0] || data_[1] != kFrameMagic[1] || data_[2] != kFrameMagic[2]) {
    (void)fail(FrameStatus::Malformed);
    return;
  }
  if (data_[3] != kFrameVersion) {
    (void)fail(FrameStatus::Malformed);
    return;
  }
  offset_ = kFrameHeaderBytes;
}

bool FrameReader::fail(FrameStatus reason) noexcept {
  if (status_ == FrameStatus::Ok) {
    status_ = reason;
  }
  return false;
}

bool FrameReader::readByte(uint8_t& value) {
  if (status_ != FrameStatus::Ok) {
    return false;
  }
  if (offset_ >= size_) {
    return fail(FrameStatus::Truncated);
  }
  value = data_[offset_];
  offset_ += 1;
  return true;
}

bool FrameReader::readU32(uint32_t& value) {
  if (status_ != FrameStatus::Ok) {
    return false;
  }
  if (offset_ + 4 > size_) {
    return fail(FrameStatus::Truncated);
  }
  value = loadU32(data_ + offset_);
  offset_ += 4;
  return true;
}

bool FrameReader::readU64(uint64_t& value) {
  if (status_ != FrameStatus::Ok) {
    return false;
  }
  if (offset_ + 8 > size_) {
    return fail(FrameStatus::Truncated);
  }
  value = loadU64(data_ + offset_);
  offset_ += 8;
  return true;
}

bool FrameReader::readLengthPrefixed(size_t maxBytes, std::string_view& value) {
  uint32_t length = 0;
  if (!readU32(length)) {
    return false;
  }
  if (length > maxBytes) {
    return fail(FrameStatus::Malformed);
  }
  if (offset_ + length > size_) {
    return fail(FrameStatus::Truncated);
  }
  value = std::string_view(reinterpret_cast<const char*>(data_ + offset_), length);
  offset_ += length;
  return true;
}

bool FrameReader::next(FrameTag& tag) {
  uint8_t raw = 0;
  if (!readByte(raw)) {
    return false;
  }
  if (!isValidTag(raw)) {
    return fail(FrameStatus::Malformed);
  }
  if (nodes_ >= kFrameMaxNodes) {
    return fail(FrameStatus::NodeLimitExceeded);
  }
  nodes_ += 1;
  tag = static_cast<FrameTag>(raw);
  return true;
}

bool FrameReader::readNumber(double& value) {
  uint64_t bits = 0;
  if (!readU64(bits)) {
    return false;
  }
  static_assert(sizeof(bits) == sizeof(value));
  std::memcpy(&value, &bits, sizeof(value));
  return true;
}

bool FrameReader::readString(std::string_view& value) {
  return readLengthPrefixed(kFrameMaxStringBytes, value);
}

bool FrameReader::readContainerCount(uint32_t& count) {
  uint32_t wireCount = 0;
  if (!readU32(wireCount)) {
    return false;
  }
  if (wireCount > kFrameMaxContainerEntries) {
    return fail(FrameStatus::ContainerLimitExceeded);
  }
  if (depth_ >= kFrameMaxDepth) {
    return fail(FrameStatus::DepthExceeded);
  }
  depth_ += 1;
  count = wireCount;
  return true;
}

bool FrameReader::readPropertyName(std::string_view& key) {
  return readLengthPrefixed(kFrameMaxStringBytes, key);
}

bool FrameReader::endContainer() {
  if (status_ != FrameStatus::Ok) {
    return false;
  }
  if (depth_ == 0) {
    return fail(FrameStatus::Unbalanced);
  }
  depth_ -= 1;
  return true;
}

bool FrameReader::readBlob(std::string_view& bytes) {
  return readLengthPrefixed(kFrameMaxBlobBytes, bytes);
}

bool FrameReader::readTypedArray(FrameTypedArrayKind& kind, std::string_view& bytes) {
  uint8_t rawKind = 0;
  if (!readByte(rawKind)) {
    return false;
  }
  if (rawKind >= kFrameTypedArrayKindCount) {
    return fail(FrameStatus::Malformed);
  }
  kind = static_cast<FrameTypedArrayKind>(rawKind);
  if (!readLengthPrefixed(kFrameMaxBlobBytes, bytes)) {
    return false;
  }
  // Paired assertion: the payload is a whole number of elements.
  if (bytes.size() % frameTypedArrayElementBytes(kind) != 0) {
    return fail(FrameStatus::Malformed);
  }
  return true;
}

bool FrameReader::readRegExp(std::string_view& pattern, std::string_view& flags) {
  return readLengthPrefixed(kFrameMaxStringBytes, pattern) &&
         readLengthPrefixed(kFrameMaxStringBytes, flags);
}

bool FrameReader::readError(std::string_view& name, std::string_view& message,
                            std::string_view& stack) {
  return readLengthPrefixed(kFrameMaxStringBytes, name) &&
         readLengthPrefixed(kFrameMaxStringBytes, message) &&
         readLengthPrefixed(kFrameMaxStringBytes, stack);
}

bool FrameReader::readWorkletClosureRef(uint64_t& workletHash, uint64_t& scopeId) {
  return readU64(workletHash) && readU64(scopeId);
}

bool FrameReader::readRemoteFunctionRef(uint64_t& remoteId, uint32_t& flags) {
  return readU64(remoteId) && readU32(flags);
}

bool FrameReader::readHandleRef(uint32_t& slot, uint32_t& generation, uint8_t& handleKind) {
  return readU32(slot) && readU32(generation) && readByte(handleKind);
}

// --- FrameValidator ---------------------------------------------------------

namespace {

// Bytes a leaf value contributes to FrameStats, measured exactly as the writer
// measures them (paired accounting on both sides).
struct LeafUsage {
  size_t stringBytes{0};
  size_t blobBytes{0};
  uint32_t refs{0};
};

[[nodiscard]] bool isContainerTag(FrameTag tag) noexcept {
  return tag == FrameTag::Array || tag == FrameTag::Object || tag == FrameTag::Map ||
         tag == FrameTag::Set;
}

// Consumes the payload of one non-container value.
bool consumeLeaf(FrameReader& reader, FrameTag tag, LeafUsage& usage) {
  switch (tag) {
    case FrameTag::Undefined:
    case FrameTag::Null:
    case FrameTag::True:
    case FrameTag::False:
      return true;
    case FrameTag::Number: {
      double ignored = 0.0;
      return reader.readNumber(ignored);
    }
    case FrameTag::String: {
      std::string_view value;
      if (!reader.readString(value)) {
        return false;
      }
      usage.stringBytes += value.size();
      return true;
    }
    case FrameTag::ArrayBuffer: {
      std::string_view bytes;
      if (!reader.readBlob(bytes)) {
        return false;
      }
      usage.blobBytes += bytes.size();
      return true;
    }
    case FrameTag::TypedArray: {
      FrameTypedArrayKind kind = FrameTypedArrayKind::Uint8;
      std::string_view bytes;
      if (!reader.readTypedArray(kind, bytes)) {
        return false;
      }
      usage.blobBytes += bytes.size();
      return true;
    }
    case FrameTag::RegExp: {
      std::string_view pattern;
      std::string_view flags;
      if (!reader.readRegExp(pattern, flags)) {
        return false;
      }
      usage.stringBytes += pattern.size() + flags.size();
      return true;
    }
    case FrameTag::Error: {
      std::string_view name;
      std::string_view message;
      std::string_view stack;
      if (!reader.readError(name, message, stack)) {
        return false;
      }
      usage.stringBytes += name.size() + message.size() + stack.size();
      return true;
    }
    case FrameTag::WorkletClosureRef: {
      uint64_t hash = 0;
      uint64_t scope = 0;
      if (!reader.readWorkletClosureRef(hash, scope)) {
        return false;
      }
      usage.refs += 1;
      return true;
    }
    case FrameTag::RemoteFunctionRef: {
      uint64_t remoteId = 0;
      uint32_t flags = 0;
      if (!reader.readRemoteFunctionRef(remoteId, flags)) {
        return false;
      }
      usage.refs += 1;
      return true;
    }
    case FrameTag::HandleRef: {
      uint32_t slot = 0;
      uint32_t generation = 0;
      uint8_t kind = 0;
      if (!reader.readHandleRef(slot, generation, kind)) {
        return false;
      }
      usage.refs += 1;
      return true;
    }
    case FrameTag::Array:
    case FrameTag::Object:
    case FrameTag::Map:
    case FrameTag::Set:
      return false;
  }
  RW_UNREACHABLE();
}

struct ValidateLevel {
  FrameTag tag{FrameTag::Array};
  uint32_t remaining{0};
};

} // namespace

FrameStatus FrameValidator::validate(const Frame& frame, FrameStats* stats) {
  if (frame.size() < kFrameHeaderBytes) {
    return FrameStatus::Truncated;
  }
  FrameReader reader(frame);
  if (reader.status() != FrameStatus::Ok) {
    return reader.status();
  }

  FrameStats computed;
  computed.payloadBytes = frame.size() - kFrameHeaderBytes;
  ValidateLevel levels[kFrameMaxDepth];
  uint32_t depth = 0;

  // Iterative walk (no recursion): close finished containers, read an object's
  // property name, consume one value, repeat. Bounded by an explicit step cap.
  for (uint32_t step = 0; step < kFrameMaxWalkSteps; ++step) {
    if (depth == 0 && reader.atEnd()) {
      break;
    }
    if (depth == 0) {
      // A second root value can only mean trailing garbage.
      if (computed.nodeCount != 0) {
        return FrameStatus::TrailingBytes;
      }
    } else if (levels[depth - 1].remaining == 0) {
      if (!reader.endContainer()) {
        return reader.status();
      }
      depth -= 1;
      continue;
    }

    if (depth > 0) {
      if (levels[depth - 1].tag == FrameTag::Object) {
        std::string_view key;
        if (!reader.readPropertyName(key)) {
          return reader.status();
        }
        computed.stringBytes += key.size();
      }
      // The slot is consumed before the value is read, so a nested container
      // cannot decrement its own level by accident.
      levels[depth - 1].remaining -= 1;
    }

    FrameTag tag = FrameTag::Undefined;
    if (!reader.next(tag)) {
      return reader.status();
    }
    if (isContainerTag(tag)) {
      uint32_t count = 0;
      if (!reader.readContainerCount(count)) {
        return reader.status();
      }
      if (depth >= kFrameMaxDepth) {
        return FrameStatus::DepthExceeded;
      }
      levels[depth].tag = tag;
      levels[depth].remaining = wireValueCount(tag, count);
      depth += 1;
      computed.containerCount += 1;
      if (depth > computed.maxDepth) {
        computed.maxDepth = depth;
      }
      computed.nodeCount += 1;
      continue;
    }
    LeafUsage usage;
    if (!consumeLeaf(reader, tag, usage)) {
      return reader.status();
    }
    computed.nodeCount += 1;
    computed.stringBytes += usage.stringBytes;
    computed.blobBytes += usage.blobBytes;
    computed.refCount += usage.refs;
  }

  if (reader.status() != FrameStatus::Ok) {
    return reader.status();
  }
  if (depth != 0) {
    return FrameStatus::Unbalanced;
  }
  if (!reader.atEnd()) {
    return FrameStatus::TrailingBytes;
  }
  if (computed.nodeCount == 0) {
    return FrameStatus::Malformed;
  }
  // Paired assertion: the header node count matches the walked node count.
  if (loadU32(frame.data() + 4) != computed.nodeCount) {
    return FrameStatus::Malformed;
  }
  if (stats != nullptr) {
    *stats = computed;
  }
  return FrameStatus::Ok;
}

} // namespace reanimated_core
