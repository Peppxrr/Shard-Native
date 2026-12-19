#include "shard/policy/storage_policy.h"

#include <algorithm>
#include <cmath>

namespace shard::policy {

double largeVideoBytes(const contract::StorageSettings& settings)
{
  return std::isfinite(settings.limitGb) && settings.limitGb > 0 ? settings.limitGb * kGib * kReviewFraction : 0.0;
}

bool isAutoManagedClip(const contract::ClipRecord& clip, const contract::StorageSettings& settings)
{
  return clip.protectedClip == 0 &&
         (clip.source == "clip" || (clip.source == "edited" && settings.deleteEdited)) &&
         std::isfinite(clip.sizeBytes) && clip.sizeBytes >= 0 && clip.sizeBytes < largeVideoBytes(settings);
}

StoragePlan planStorageCleanup(const std::vector<StorageClip>& clips, const contract::StorageSettings& settings,
                               double now, bool approved)
{
  const double limitBytes =
      settings.autoCleanup && std::isfinite(settings.limitGb) && settings.limitGb > 0 ? settings.limitGb * kGib : 0.0;
  std::vector<const StorageClip*> managed;
  double managedBytes = 0;
  double totalBytes = 0;
  for (const auto& clip : clips) {
    if (isAutoManagedClip(clip, settings)) {
      managed.push_back(&clip);
      managedBytes += clip.sizeBytes;
    }
    totalBytes += std::max(0.0, clip.sizeBytes);
  }
  StorageStatus status;
  status.totalBytes = totalBytes;
  status.managedBytes = managedBytes;
  status.keptBytes = totalBytes - managedBytes;
  status.limitBytes = limitBytes;
  status.reason = limitBytes ? "within-target" : "disabled";
  StoragePlan plan{status, {}};
  if (!limitBytes || managedBytes <= limitBytes)
    return plan;

  // Arrival and capture time both gate removal: imports keep old capture times.
  const auto settled = [now](const StorageClip& clip) {
    return std::isfinite(clip.importedAt) && clip.importedAt <= now - kDayMs && clip.createdAt <= now - kDayMs;
  };
  std::vector<const StorageClip*> candidates;
  for (const auto* clip : managed)
    if (settled(*clip))
      candidates.push_back(clip);
  std::sort(candidates.begin(), candidates.end(), [](const StorageClip* a, const StorageClip* b) {
    if (a->createdAt != b->createdAt)
      return a->createdAt < b->createdAt;
    return a->id < b->id;
  });
  const int keepNewest = static_cast<int>(managed.size()) - kMinRetainedClips;
  if (keepNewest <= 0)
    candidates.clear();
  else if (static_cast<int>(candidates.size()) > keepNewest)
    candidates.resize(static_cast<size_t>(keepNewest));

  double remaining = managedBytes;
  for (const auto* clip : candidates) {
    if (remaining <= limitBytes)
      break;
    plan.ids.push_back(clip->id);
    remaining -= clip->sizeBytes;
  }
  plan.status.reclaimBytes = managedBytes - remaining;
  plan.status.reclaimCount = static_cast<int>(plan.ids.size());
  if (plan.ids.empty()) {
    bool anyUnsettled = false;
    for (const auto* clip : managed)
      if (!settled(*clip))
        anyUnsettled = true;
    plan.status.reason = anyUnsettled ? "recent" : "minimum";
    return plan;
  }
  // Ordinary growth is cleared as it arrives. A large overage means the target
  // or library changed sharply, so nothing is removed without confirmation.
  if (!approved && managedBytes - limitBytes > limitBytes * kReviewFraction) {
    plan.status.reason = "needs-review";
    plan.ids.clear();
    return plan;
  }
  plan.status.reason = "cleaning";
  return plan;
}

} // namespace shard::policy
