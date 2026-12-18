#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "reanimated_core/CoreLimits.h"
#include "reanimated_core/StateMachines/MapperLifecycleMachine.h"
#include "reanimated_core/ThreadSafety.h"

namespace reanimated_core::reanimated {

struct MapperFaultRecord {
  uint64_t mapperId{0};
  uint64_t scopeId{0};
  std::string errorMessage{};
};

struct MapperStats {
  uint32_t activeMappers{0};
  uint32_t faultedMappers{0};
  uint64_t totalRuns{0};
  uint64_t totalFaults{0};
};

// Fault-isolated UI mapper registry backed by MapperLifecycleMachine (P1, P5, P6, #9524).
// Each mapper executes OUTSIDE any core lock inside a try/catch fault boundary:
// an uncaught exception transitions ONLY that mapper to Faulted while preserving
// previously staged view props and continuing all sibling mappers.
class MapperRegistry {
 public:
  using MapperFn = std::function<void()>;

  MapperRegistry() noexcept = default;
  MapperRegistry(const MapperRegistry&) = delete;
  MapperRegistry& operator=(const MapperRegistry&) = delete;

  // Registers a mapper (marked Dirty immediately). Returns 0 if at kMaxMappersPerFrame.
  [[nodiscard]] uint64_t registerMapper(uint64_t scopeId, int32_t priority, MapperFn fn)
      RW_EXCLUDES(mu_);
  bool markDirty(uint64_t mapperId) RW_EXCLUDES(mu_);
  void markAllDirty() RW_EXCLUDES(mu_);
  bool stopMapper(uint64_t mapperId) RW_EXCLUDES(mu_);
  size_t stopScope(uint64_t scopeId) RW_EXCLUDES(mu_);

  // Executes all Dirty mappers in priority order outside the lock.
  // Returns the number of mappers that completed cleanly (excluding faults).
  size_t runDirtyMappers() RW_EXCLUDES(mu_);

  [[nodiscard]] bool isFaulted(uint64_t mapperId) const RW_EXCLUDES(mu_);
  [[nodiscard]] std::vector<MapperFaultRecord> recentFaults() const RW_EXCLUDES(mu_);
  [[nodiscard]] MapperStats stats() const RW_EXCLUDES(mu_);

 private:
  struct MapperEntry {
    uint64_t id{0};
    uint64_t scopeId{0};
    int32_t priority{0};
    sm::MapperLifecycleMachine machine{};
    MapperFn fn{};
  };

  mutable RankedMutex mu_{LockRank::MapperRegistry};
  std::unordered_map<uint64_t, MapperEntry> mappers_ RW_GUARDED_BY(mu_);
  std::vector<MapperFaultRecord> faults_ RW_GUARDED_BY(mu_);
  uint64_t nextMapperId_ RW_GUARDED_BY(mu_){1};
  uint64_t totalRuns_ RW_GUARDED_BY(mu_){0};
  uint64_t totalFaults_ RW_GUARDED_BY(mu_){0};
};

} // namespace reanimated_core::reanimated
