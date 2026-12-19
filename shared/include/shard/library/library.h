// SQLite clip library, ported from the data layer of app/src/main/library.ts.
//
// Opens the same <userData>/library.db file and schema as the old app. The
// clips table and editor_waveforms table are created with identical column
// names/types and migrations only add columns forward, so an existing database
// loads without data loss.
//
// Reading files, thumbnails, folder watching and telling the UI belong to
// ui/src/services/library_service.*.
#pragma once

#include "shard/contract/rpc.h"
#include "shard/contract/settings.h"
#include "shard/library/library_import.h"
#include "shard/policy/storage_policy.h"

#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

struct sqlite3;

namespace shard::library {

class Library {
public:
  // Opens <userDataDir>/library.db (WAL) and runs forward-only migrations.
  explicit Library(const std::string& userDataDir);
  ~Library();

  Library(const Library&) = delete;
  Library& operator=(const Library&) = delete;

  const std::string& userDataDir() const { return userDataDir_; }
  const std::string& thumbsDir() const { return thumbsDir_; }

  std::vector<contract::ClipRecord> list();
  std::optional<contract::ClipRecord> get(const std::string& id);
  std::vector<policy::StorageClip> storageSnapshot();

  // Inserts a clip row. Duration, size and thumbnail come from the caller. `importedAt`
  // defaults to now, matching the old importMp4Async.
  contract::ClipRecord addClip(const contract::ClipRecord& record,
                               const std::optional<ImportSourceFingerprint>& fingerprint = std::nullopt,
                               const std::optional<contract::ClipLagInfo>& lag = std::nullopt,
                               std::optional<double> importedAt = std::nullopt);

  // Exclusive path lock for operations touching a clip file. Returns nullopt
  // when another operation already holds the path.
  std::optional<std::function<void()>> tryLockPath(const std::string& file);

  // Once unlink has been issued, do not report a successful favorite toggle
  // for a video already being removed. Toggles before this point re-plan it.
  void setProtected(const std::string& id, bool prot);

  // Deletes one clip record + file (ENOENT is fine). Throws when locked.
  bool deleteClip(const std::string& id);

  // Storage cleanup deletion: re-plans immediately before the unlink and only
  // proceeds when `id` is still the first planned removal. Returns false when
  // the plan no longer selects it; throws when the path is busy or unlink
  // fails (busy file stops the pass; callers do not substitute newer clips).
  bool deleteForStorage(const std::string& id, const contract::StorageSettings& settings, double now,
                        bool approved);

  // Renames the file and updates the row, rolling back on failure.
  contract::ClipRecord renameClip(const std::string& id, const std::string& name);

  // Removes records whose files are confirmed missing (ENOENT/ENOTDIR).
  // Access errors and busy paths keep metadata.
  void reconcile();

  // The clip an earlier import of the same source file created, if its file
  // still exists. Records of vanished files are removed on the way.
  std::optional<contract::ClipRecord> findSurvivingImport(const ImportSourceFingerprint& fingerprint);

  // Waveform cache rows (editor_waveforms), same schema as the old app.
  std::optional<std::vector<uint8_t>> waveformGet(const std::string& clipId, int streamIndex,
                                                  const std::string& cacheKey);
  void waveformPut(const std::string& clipId, int streamIndex, const std::string& cacheKey,
                   const std::vector<uint8_t>& peaks);

  void close();

private:
  void insertRecord(const contract::ClipRecord& record,
                    const std::optional<ImportSourceFingerprint>& fingerprint,
                    const std::optional<contract::ClipLagInfo>& lag, double importedAt);
  void updatePath(const std::string& id, const std::string& file);
  void tryUpdatePath(const std::string& id, const std::string& file);
  void removeRecord(const contract::ClipRecord& row);

  void exec(const std::string& sql);
  void migrate();

  std::string userDataDir_;
  std::string thumbsDir_;
  sqlite3* db_ = nullptr;
  std::set<std::string> busyPaths_;
  std::set<std::string> storageDeleting_;
  mutable std::recursive_mutex mutex_;
};

} // namespace shard::library
