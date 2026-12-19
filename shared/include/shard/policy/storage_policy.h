// Automatic storage cleanup policy, ported from
// app/src/shared/storage-policy.ts. Pure selection logic: no filesystem access.
#pragma once

#include "shard/contract/rpc.h"
#include "shard/contract/settings.h"

#include <string>
#include <vector>

namespace shard::policy {

inline constexpr double kDayMs = 24.0 * 60.0 * 60.0 * 1000.0;
inline constexpr int kMinRetainedClips = 5;
// Fraction of the target that bounds unattended cleanup. Videos at least this
// large are kept separately, and an overage larger than this pauses cleanup
// until the user confirms it.
inline constexpr double kReviewFraction = 0.25;
inline constexpr double kGib = 1024.0 * 1024.0 * 1024.0;

struct StorageClip : contract::ClipRecord {
  double importedAt = 0;
};

struct StorageStatus {
  double totalBytes = 0;
  double managedBytes = 0;
  double keptBytes = 0;
  double limitBytes = 0;
  double reclaimBytes = 0;
  int reclaimCount = 0;
  // disabled | within-target | cleaning | recent | minimum | needs-review | busy
  std::string reason = "disabled";
};

struct StoragePlan {
  StorageStatus status;
  std::vector<std::string> ids;
};

// Videos at least this large never count toward the target and are never
// removed automatically.
double largeVideoBytes(const contract::StorageSettings& settings);

// Recordings, favorites, large videos, and (unless opted in) editor exports
// have a manual lifecycle.
bool isAutoManagedClip(const contract::ClipRecord& clip, const contract::StorageSettings& settings);

// Oldest-first plan to bring managed clips back under the target. `approved`
// is the user's explicit confirmation for an overage above the review bound.
StoragePlan planStorageCleanup(const std::vector<StorageClip>& clips,
                               const contract::StorageSettings& settings, double now,
                               bool approved = false);

} // namespace shard::policy
