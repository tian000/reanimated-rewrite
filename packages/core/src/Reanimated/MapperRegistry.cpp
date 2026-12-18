#include "reanimated_core/Reanimated/MapperRegistry.h"

#include <algorithm>
#include <exception>

#include "reanimated_core/Assert.h"

namespace reanimated_core::reanimated {

uint64_t MapperRegistry::registerMapper(uint64_t scopeId, int32_t priority, MapperFn fn) {
  RW_ASSERT(static_cast<bool>(fn));
  ScopedLock lock(mu_);
  if (mappers_.size() >= kMaxMappersPerFrame) {
    return 0;
  }
  const uint64_t id = nextMapperId_++;
  MapperEntry entry{};
  entry.id = id;
  entry.scopeId = scopeId;
  entry.priority = priority;
  entry.fn = std::move(fn);
  const bool dirtied = entry.machine.apply(sm::MapperEvent::MarkDirty);
  RW_ASSERT(dirtied);
  auto [it, inserted] = mappers_.emplace(id, std::move(entry));
  RW_ASSERT(inserted);
  (void)it;
  return id;
}

bool MapperRegistry::markDirty(uint64_t mapperId) {
  ScopedLock lock(mu_);
  auto it = mappers_.find(mapperId);
  if (it == mappers_.end()) {
    return false;
  }
  return it->second.machine.apply(sm::MapperEvent::MarkDirty);
}

void MapperRegistry::markAllDirty() {
  ScopedLock lock(mu_);
  for (auto& [id, entry] : mappers_) {
    (void)id;
    (void)entry.machine.apply(sm::MapperEvent::MarkDirty);
  }
}

bool MapperRegistry::stopMapper(uint64_t mapperId) {
  ScopedLock lock(mu_);
  auto it = mappers_.find(mapperId);
  if (it == mappers_.end()) {
    return false;
  }
  const bool stopped = it->second.machine.apply(sm::MapperEvent::Stop);
  if (stopped) {
    mappers_.erase(it);
  }
  return stopped;
}

size_t MapperRegistry::stopScope(uint64_t scopeId) {
  ScopedLock lock(mu_);
  size_t removed = 0;
  for (auto it = mappers_.begin(); it != mappers_.end();) {
    if (it->second.scopeId == scopeId && it->second.machine.apply(sm::MapperEvent::Stop)) {
      it = mappers_.erase(it);
      removed += 1;
    } else {
      ++it;
    }
  }
  return removed;
}

size_t MapperRegistry::runDirtyMappers() {
  struct PendingRun {
    uint64_t id{0};
    uint64_t scopeId{0};
    int32_t priority{0};
    MapperFn fn{};
  };

  std::vector<PendingRun> runnable;
  {
    ScopedLock lock(mu_);
    for (auto& [id, entry] : mappers_) {
      if (runnable.size() >= kMaxMappersPerFrame) {
        break;
      }
      if (entry.machine.state() == sm::MapperState::Dirty) {
        const bool started = entry.machine.apply(sm::MapperEvent::BeginRun);
        RW_ASSERT(started);
        runnable.push_back(PendingRun{id, entry.scopeId, entry.priority, entry.fn});
      }
    }
  }

  if (runnable.empty()) {
    return 0;
  }

  std::sort(runnable.begin(), runnable.end(), [](const PendingRun& a, const PendingRun& b) {
    if (a.priority != b.priority) {
      return a.priority < b.priority;
    }
    return a.id < b.id;
  });

  size_t succeeded = 0;
  for (const PendingRun& item : runnable) {
    // P5 + P6: run outside all core locks inside a per-mapper fault boundary.
    assertNoCoreLockHeldForJsi();
    bool faulted = false;
    std::string errorMsg;
    try {
      item.fn();
    } catch (const std::exception& ex) {
      faulted = true;
      errorMsg = ex.what();
    } catch (...) {
      faulted = true;
      errorMsg = "unknown mapper exception";
    }

    ScopedLock lock(mu_);
    totalRuns_ += 1;
    auto it = mappers_.find(item.id);
    if (it == mappers_.end()) {
      continue;
    }
    if (faulted) {
      const bool ok = it->second.machine.apply(sm::MapperEvent::RunFault);
      RW_ASSERT(ok);
      totalFaults_ += 1;
      if (faults_.size() < kMaxPendingEventsPerFrame) {
        faults_.push_back(MapperFaultRecord{item.id, item.scopeId, std::move(errorMsg)});
      }
    } else {
      const bool ok = it->second.machine.apply(sm::MapperEvent::RunSuccess);
      RW_ASSERT(ok);
      succeeded += 1;
    }
  }
  return succeeded;
}

bool MapperRegistry::isFaulted(uint64_t mapperId) const {
  ScopedLock lock(mu_);
  auto it = mappers_.find(mapperId);
  return it != mappers_.end() && it->second.machine.isFaulted();
}

std::vector<MapperFaultRecord> MapperRegistry::recentFaults() const {
  ScopedLock lock(mu_);
  return faults_;
}

MapperStats MapperRegistry::stats() const {
  ScopedLock lock(mu_);
  MapperStats out{};
  out.totalRuns = totalRuns_;
  out.totalFaults = totalFaults_;
  for (const auto& [id, entry] : mappers_) {
    (void)id;
    if (entry.machine.isFaulted()) {
      out.faultedMappers += 1;
    } else if (!entry.machine.isStopped()) {
      out.activeMappers += 1;
    }
  }
  return out;
}

} // namespace reanimated_core::reanimated
