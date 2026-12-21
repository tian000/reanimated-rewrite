#include "reanimated_core/Frame/Frame.h"

#include <algorithm>
#include <utility>

namespace reanimated_core {

namespace {

constexpr size_t kScalarNodeBytes = 16;

FrameStatus validateNode(const FrameValue& value, uint32_t depth, FrameStats& stats) {
  if (depth > kFrameMaxDepth) {
    return FrameStatus::DepthExceeded;
  }
  if (stats.nodeCount >= kFrameMaxNodes) {
    return FrameStatus::NodeLimitExceeded;
  }
  stats.nodeCount += 1;
  if (depth > stats.maxDepth) {
    stats.maxDepth = depth;
  }

  auto addBytes = [&](size_t bytes) -> FrameStatus {
    if (bytes > kFrameMaxBytes || stats.payloadBytes > kFrameMaxBytes - bytes) {
      return FrameStatus::SizeExceeded;
    }
    stats.payloadBytes += bytes;
    return FrameStatus::Ok;
  };

  switch (value.tag) {
    case FrameTag::Undefined:
    case FrameTag::Null:
    case FrameTag::True:
    case FrameTag::False:
    case FrameTag::Number:
      return addBytes(kScalarNodeBytes);

    case FrameTag::String: {
      const auto* text = std::get_if<std::string>(&value.payload);
      if (text == nullptr) {
        return FrameStatus::Malformed;
      }
      if (text->size() > kFrameMaxStringBytes) {
        return FrameStatus::StringTooLong;
      }
      stats.stringBytes += text->size();
      return addBytes(kScalarNodeBytes + text->size());
    }

    case FrameTag::Array:
    case FrameTag::Set: {
      const auto* holder = std::get_if<std::shared_ptr<const FrameArrayData>>(&value.payload);
      if (holder == nullptr || *holder == nullptr) {
        return FrameStatus::Malformed;
      }
      const auto& items = (*holder)->items;
      if (items.size() > kFrameMaxContainerEntries) {
        return FrameStatus::ContainerLimitExceeded;
      }
      stats.containerCount += 1;
      const FrameStatus sizeStatus = addBytes(kScalarNodeBytes);
      if (sizeStatus != FrameStatus::Ok) {
        return sizeStatus;
      }
      for (const FrameValue& item : items) {
        const FrameStatus childStatus = validateNode(item, depth + 1, stats);
        if (childStatus != FrameStatus::Ok) {
          return childStatus;
        }
      }
      return FrameStatus::Ok;
    }

    case FrameTag::Object: {
      const auto* holder = std::get_if<std::shared_ptr<const FrameObjectData>>(&value.payload);
      if (holder == nullptr || *holder == nullptr) {
        return FrameStatus::Malformed;
      }
      const auto& props = (*holder)->props;
      if (props.size() > kFrameMaxContainerEntries) {
        return FrameStatus::ContainerLimitExceeded;
      }
      stats.containerCount += 1;
      const FrameStatus sizeStatus = addBytes(kScalarNodeBytes);
      if (sizeStatus != FrameStatus::Ok) {
        return sizeStatus;
      }
      for (const FrameValue::Property& prop : props) {
        if (prop.key.size() > kFrameMaxStringBytes) {
          return FrameStatus::StringTooLong;
        }
        stats.stringBytes += prop.key.size();
        const FrameStatus keyStatus = addBytes(prop.key.size() + 8);
        if (keyStatus != FrameStatus::Ok) {
          return keyStatus;
        }
        const FrameStatus childStatus = validateNode(prop.value, depth + 1, stats);
        if (childStatus != FrameStatus::Ok) {
          return childStatus;
        }
      }
      return FrameStatus::Ok;
    }

    case FrameTag::Map: {
      const auto* holder = std::get_if<std::shared_ptr<const FrameMapData>>(&value.payload);
      if (holder == nullptr || *holder == nullptr) {
        return FrameStatus::Malformed;
      }
      const auto& entries = (*holder)->entries;
      if (entries.size() > kFrameMaxContainerEntries) {
        return FrameStatus::ContainerLimitExceeded;
      }
      stats.containerCount += 1;
      const FrameStatus sizeStatus = addBytes(kScalarNodeBytes);
      if (sizeStatus != FrameStatus::Ok) {
        return sizeStatus;
      }
      for (const FrameValue::MapEntry& entry : entries) {
        const FrameStatus keyStatus = validateNode(entry.key, depth + 1, stats);
        if (keyStatus != FrameStatus::Ok) {
          return keyStatus;
        }
        const FrameStatus valStatus = validateNode(entry.value, depth + 1, stats);
        if (valStatus != FrameStatus::Ok) {
          return valStatus;
        }
      }
      return FrameStatus::Ok;
    }

    case FrameTag::ArrayBuffer: {
      const auto* bytes = std::get_if<std::vector<uint8_t>>(&value.payload);
      if (bytes == nullptr) {
        return FrameStatus::Malformed;
      }
      if (bytes->size() > kFrameMaxBlobBytes) {
        return FrameStatus::BlobTooLong;
      }
      stats.blobBytes += bytes->size();
      return addBytes(kScalarNodeBytes + bytes->size());
    }

    case FrameTag::TypedArray: {
      const auto* typed = std::get_if<FrameValue::TypedArray>(&value.payload);
      if (typed == nullptr) {
        return FrameStatus::Malformed;
      }
      if (typed->bytes.size() > kFrameMaxBlobBytes) {
        return FrameStatus::BlobTooLong;
      }
      const uint32_t elemBytes = frameTypedArrayElementBytes(typed->kind);
      if (elemBytes == 0 || (typed->bytes.size() % elemBytes) != 0) {
        return FrameStatus::Malformed;
      }
      stats.blobBytes += typed->bytes.size();
      return addBytes(kScalarNodeBytes + typed->bytes.size());
    }

    case FrameTag::RegExp: {
      const auto* rx = std::get_if<FrameValue::RegExp>(&value.payload);
      if (rx == nullptr) {
        return FrameStatus::Malformed;
      }
      if (rx->pattern.size() > kFrameMaxStringBytes || rx->flags.size() > kFrameMaxStringBytes) {
        return FrameStatus::StringTooLong;
      }
      stats.stringBytes += rx->pattern.size() + rx->flags.size();
      return addBytes(kScalarNodeBytes + rx->pattern.size() + rx->flags.size());
    }

    case FrameTag::Error: {
      const auto* err = std::get_if<FrameValue::Error>(&value.payload);
      if (err == nullptr) {
        return FrameStatus::Malformed;
      }
      if (err->name.size() > kFrameMaxStringBytes || err->message.size() > kFrameMaxStringBytes ||
          err->stack.size() > kFrameMaxStringBytes) {
        return FrameStatus::StringTooLong;
      }
      stats.stringBytes += err->name.size() + err->message.size() + err->stack.size();
      return addBytes(kScalarNodeBytes + err->name.size() + err->message.size() +
                      err->stack.size());
    }

    case FrameTag::WorkletClosureRef: {
      if (!std::holds_alternative<FrameValue::WorkletClosureRef>(value.payload)) {
        return FrameStatus::Malformed;
      }
      stats.refCount += 1;
      return addBytes(kScalarNodeBytes);
    }

    case FrameTag::RemoteFunctionRef: {
      if (!std::holds_alternative<FrameValue::RemoteFunctionRef>(value.payload)) {
        return FrameStatus::Malformed;
      }
      stats.refCount += 1;
      return addBytes(kScalarNodeBytes);
    }

    case FrameTag::HandleRef: {
      if (!std::holds_alternative<FrameValue::HandleRef>(value.payload)) {
        return FrameStatus::Malformed;
      }
      stats.refCount += 1;
      return addBytes(kScalarNodeBytes);
    }
  }
  return FrameStatus::Malformed;
}

Frame makeScalarFrame(FrameValue value) noexcept {
  FrameStats stats;
  stats.nodeCount = 1;
  stats.payloadBytes = kScalarNodeBytes;
  return Frame(std::move(value), stats);
}

}  // namespace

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
  return "Unknown";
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
  return "Unknown";
}

uint32_t frameTypedArrayElementBytes(FrameTypedArrayKind kind) noexcept {
  switch (kind) {
    case FrameTypedArrayKind::Int8:
    case FrameTypedArrayKind::Uint8:
    case FrameTypedArrayKind::Uint8Clamped:
    case FrameTypedArrayKind::DataView:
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
  }
  return 0;
}

Frame::Frame(FrameValue root, const FrameStats& stats) noexcept
    : root_(std::move(root)), stats_(stats), sealed_(true) {
  RW_ASSERT(stats_.nodeCount > 0);
  RW_ASSERT(stats_.payloadBytes > 0);
}

std::optional<Frame> Frame::create(FrameValue root, FrameStatus* statusOut) {
  FrameStats stats;
  const FrameStatus status = FrameValidator::validateValue(root, &stats);
  if (statusOut != nullptr) {
    *statusOut = status;
  }
  if (status != FrameStatus::Ok) {
    return std::nullopt;
  }
  return Frame(std::move(root), stats);
}

Frame Frame::fromUndefined() noexcept { return makeScalarFrame(FrameValue::makeUndefined()); }
Frame Frame::fromNull() noexcept { return makeScalarFrame(FrameValue::makeNull()); }
Frame Frame::fromBool(bool value) noexcept { return makeScalarFrame(FrameValue::makeBool(value)); }
Frame Frame::fromNumber(double value) noexcept {
  return makeScalarFrame(FrameValue::makeNumber(value));
}

std::optional<Frame> Frame::fromString(std::string utf8) {
  if (utf8.size() > kFrameMaxStringBytes) {
    return std::nullopt;
  }
  FrameStats stats;
  stats.nodeCount = 1;
  stats.stringBytes = utf8.size();
  stats.payloadBytes = kScalarNodeBytes + utf8.size();
  if (stats.payloadBytes > kFrameMaxBytes) {
    return std::nullopt;
  }
  return Frame(FrameValue::makeString(std::move(utf8)), stats);
}

FrameStatus FrameValidator::validateValue(const FrameValue& root, FrameStats* stats) {
  FrameStats computed;
  const FrameStatus status = validateNode(root, 0, computed);
  if (status == FrameStatus::Ok && stats != nullptr) {
    *stats = computed;
  }
  return status;
}

FrameStatus FrameValidator::validate(const Frame& frame, FrameStats* stats) {
  if (frame.empty()) {
    return FrameStatus::Truncated;
  }
  return validateValue(frame.root(), stats);
}

}  // namespace reanimated_core
