// Automatic cleanup coordinator, ported from app/src/main/storage.ts
// (synchronous core only). The timer, events and messages are in
// ui/src/services/storage_service.*.
#pragma once

#include "shard/contract/settings.h"
#include "shard/library/library.h"
#include "shard/policy/storage_policy.h"

#include <functional>
#include <optional>

namespace shard::library {

class StorageWatchdog {
public:
  using SettingsProvider = std::function<contract::StorageSettings()>;

  StorageWatchdog(Library& library, SettingsProvider savedSettings);

  void stop();

  // `draft` previews unsaved values; cleanup itself always uses saved ones.
  policy::StorageStatus status(const std::optional<contract::StorageSettings>& draft = std::nullopt);

  // Save/import/timer triggers share one pass, including its shutdown drain.
  int check();

  // User confirmation for a paused cleanup. `maxBytes` is the amount they saw;
  // if the library has since grown the overage, nothing is removed.
  int cleanUpNow(double maxBytes);

  // Incremented whenever a pass deletes clips.
  int deletedTotal() const { return deletedTotal_; }
  // True when the last pass stopped on a busy/locked candidate (status would
  // report "busy" instead of "cleaning").
  bool lastPassBusy() const { return lastPassBusy_; }

private:
  int runPass(std::optional<double> approvedBytes);

  Library& library_;
  SettingsProvider savedSettings_;
  bool stopped_ = false;
  int deletedTotal_ = 0;
  bool lastPassBusy_ = false;
};

} // namespace shard::library
