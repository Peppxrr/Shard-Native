#include "shard/library/library.h"

#include "shard/policy/storage_policy.h"
#include "shard/util/json.h"
#include "shard/util/paths.h"

#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <random>
#include <stdexcept>
#include <thread>

namespace shard::library {

namespace fs = std::filesystem;

namespace {

std::string sqliteError(sqlite3* db, const std::string& context)
{
  return context + ": " + (db ? sqlite3_errmsg(db) : "no database");
}

double nowMs()
{
  return static_cast<double>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}

std::string newUuid()
{
  std::random_device rd;
  std::mt19937_64 gen(rd());
  std::uniform_int_distribution<uint32_t> dist;
  uint32_t v[4];
  for (auto& word : v)
    word = dist(gen);
  v[0] = (v[0] & 0xfffff000u) | 0x00004000u;
  v[1] = (v[1] & 0x3fffffffu) | 0x80000000u;
  char buffer[40];
  std::snprintf(buffer, sizeof(buffer), "%08x-%04x-%04x-%04x-%04x%08x", v[0], v[1] >> 16, v[1] & 0xffff, v[2] >> 16,
                v[2] & 0xffff, v[3]);
  return buffer;
}

class Stmt {
public:
  Stmt(sqlite3* db, const char* sql) : db_(db)
  {
    if (sqlite3_prepare_v2(db, sql, -1, &stmt_, nullptr) != SQLITE_OK)
      throw std::runtime_error(sqliteError(db, "prepare failed"));
  }
  ~Stmt() { sqlite3_finalize(stmt_); }
  Stmt(const Stmt&) = delete;
  Stmt& operator=(const Stmt&) = delete;

  sqlite3_stmt* get() { return stmt_; }

  void bindText(int index, const std::string& value)
  {
    if (sqlite3_bind_text(stmt_, index, value.c_str(), static_cast<int>(value.size()), SQLITE_TRANSIENT) != SQLITE_OK)
      throw std::runtime_error(sqliteError(db_, "bind text failed"));
  }
  void bindInt64(int index, int64_t value)
  {
    if (sqlite3_bind_int64(stmt_, index, value) != SQLITE_OK)
      throw std::runtime_error(sqliteError(db_, "bind int failed"));
  }
  void bindDouble(int index, double value)
  {
    if (sqlite3_bind_double(stmt_, index, value) != SQLITE_OK)
      throw std::runtime_error(sqliteError(db_, "bind double failed"));
  }
  void bindNull(int index)
  {
    if (sqlite3_bind_null(stmt_, index) != SQLITE_OK)
      throw std::runtime_error(sqliteError(db_, "bind null failed"));
  }
  void bindBlob(int index, const std::vector<uint8_t>& bytes)
  {
    if (bytes.empty()) {
      if (sqlite3_bind_zeroblob(stmt_, index, 0) != SQLITE_OK)
        throw std::runtime_error(sqliteError(db_, "bind blob failed"));
      return;
    }
    if (sqlite3_bind_blob(stmt_, index, bytes.data(), static_cast<int>(bytes.size()), SQLITE_TRANSIENT) != SQLITE_OK)
      throw std::runtime_error(sqliteError(db_, "bind blob failed"));
  }
  bool step()
  {
    const int rc = sqlite3_step(stmt_);
    if (rc == SQLITE_ROW)
      return true;
    if (rc == SQLITE_DONE)
      return false;
    throw std::runtime_error(sqliteError(db_, "step failed"));
  }

private:
  sqlite3* db_ = nullptr;
  sqlite3_stmt* stmt_ = nullptr;
};

const char* kSelectColumns =
    "id, path, thumb, game, created_at, duration_ms, size_bytes, width, height, fps, protected, source, "
    "import_source_path, lag_json, imported_at";

contract::ClipRecord readClipRow(sqlite3_stmt* stmt, double* importedAtOut = nullptr)
{
  contract::ClipRecord r;
  auto text = [&](int col) -> std::string {
    const unsigned char* value = sqlite3_column_text(stmt, col);
    return value ? reinterpret_cast<const char*>(value) : std::string();
  };
  r.id = text(0);
  r.path = text(1);
  r.thumb = text(2);
  if (sqlite3_column_type(stmt, 3) != SQLITE_NULL)
    r.game = text(3);
  r.createdAt = static_cast<double>(sqlite3_column_int64(stmt, 4));
  r.durationMs = static_cast<double>(sqlite3_column_int64(stmt, 5));
  r.sizeBytes = static_cast<double>(sqlite3_column_int64(stmt, 6));
  if (sqlite3_column_type(stmt, 7) != SQLITE_NULL)
    r.width = sqlite3_column_int(stmt, 7);
  if (sqlite3_column_type(stmt, 8) != SQLITE_NULL)
    r.height = sqlite3_column_int(stmt, 8);
  if (sqlite3_column_type(stmt, 9) != SQLITE_NULL)
    r.fps = sqlite3_column_double(stmt, 9);
  r.protectedClip = sqlite3_column_int(stmt, 10);
  const std::string source = text(11);
  r.source = source.empty() ? "clip" : source;
  const std::string importPath = text(12);
  if (!importPath.empty())
    r.importedFrom = "medal";
  const std::string lagJson = text(13);
  if (!lagJson.empty()) {
    try {
      const auto lag = nlohmann::json::parse(lagJson);
      if (lag.is_object() && lag.contains("segments") && lag["segments"].is_array())
        r.lag = contract::clipLagInfoFromJson(lag);
    } catch (...) {
    }
  }
  if (importedAtOut)
    *importedAtOut = static_cast<double>(sqlite3_column_int64(stmt, 14));
  return r;
}

bool isMissingFile(const std::string& file)
{
  std::error_code ec;
  const fs::file_status status = fs::status(file, ec);
  if (!ec)
    return false;
  return ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory;
}

bool removeFileIgnoringMissing(const std::string& file)
{
  if (file.empty())
    return true;
  std::error_code ec;
  const fs::file_status status = fs::status(file, ec);
  if (ec) {
    if (isMissingFile(file))
      return true;
    throw std::runtime_error("Cannot inspect " + file + ": " + ec.message());
  }
  if (fs::remove(file, ec) || !ec)
    return true;
  if (isMissingFile(file))
    return true;
  throw std::runtime_error("Cannot remove " + file + ": " + ec.message());
}

void retryFileOperation(const std::function<void()>& operation)
{
  for (int attempt = 0;; ++attempt) {
    try {
      operation();
      return;
    } catch (const std::exception&) {
      if (attempt >= 3)
        throw;
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  }
}

} // namespace

Library::Library(const std::string& userDataDir)
    : userDataDir_(userDataDir), thumbsDir_((fs::path(userDataDir) / "thumbs").string())
{
  std::error_code ec;
  fs::create_directories(userDataDir_, ec);
  const std::string dbPath = (fs::path(userDataDir_) / "library.db").string();
  if (sqlite3_open_v2(dbPath.c_str(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
                      nullptr) != SQLITE_OK) {
    const std::string message = sqliteError(db_, "cannot open library database");
    if (db_) {
      sqlite3_close(db_);
      db_ = nullptr;
    }
    throw std::runtime_error(message);
  }
  try {
    exec("PRAGMA journal_mode = WAL;");
    migrate();
  } catch (...) {
    sqlite3_close(db_);
    db_ = nullptr;
    throw;
  }
}

Library::~Library()
{
  close();
}

void Library::close()
{
  if (db_) {
    sqlite3_close(db_);
    db_ = nullptr;
  }
}

void Library::exec(const std::string& sql)
{
  char* error = nullptr;
  if (sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &error) != SQLITE_OK) {
    const std::string message = error ? error : "sqlite error";
    sqlite3_free(error);
    throw std::runtime_error(message);
  }
}

void Library::migrate()
{
  exec(R"(
    CREATE TABLE IF NOT EXISTS clips(
      id TEXT PRIMARY KEY,
      path TEXT NOT NULL,
      thumb TEXT,
      game TEXT,
      created_at INTEGER NOT NULL,
      duration_ms INTEGER NOT NULL,
      size_bytes INTEGER NOT NULL,
      width INTEGER, height INTEGER, fps REAL,
      protected INTEGER DEFAULT 0,
      source TEXT NOT NULL DEFAULT 'clip'
    );
  )");

  std::set<std::string> columns;
  {
    Stmt stmt(db_, "PRAGMA table_info(clips)");
    while (stmt.step()) {
      const unsigned char* name = sqlite3_column_text(stmt.get(), 1);
      if (name)
        columns.insert(reinterpret_cast<const char*>(name));
    }
  }
  if (!columns.count("import_source_path"))
    exec("ALTER TABLE clips ADD COLUMN import_source_path TEXT");
  if (!columns.count("import_source_size"))
    exec("ALTER TABLE clips ADD COLUMN import_source_size INTEGER");
  if (!columns.count("import_source_mtime"))
    exec("ALTER TABLE clips ADD COLUMN import_source_mtime REAL");
  if (!columns.count("lag_json"))
    exec("ALTER TABLE clips ADD COLUMN lag_json TEXT");
  if (!columns.count("imported_at")) {
    const int64_t now = static_cast<int64_t>(nowMs());
    exec("BEGIN IMMEDIATE");
    try {
      // Commit column + backfill together so interrupted upgrades stay safe.
      exec("ALTER TABLE clips ADD COLUMN imported_at INTEGER NOT NULL DEFAULT 0");
      Stmt update(db_, "UPDATE clips SET imported_at = ?");
      update.bindInt64(1, now);
      update.step();
      exec("COMMIT");
    } catch (...) {
      try {
        exec("ROLLBACK");
      } catch (...) {
      }
      throw;
    }
  }

  exec(R"(
    CREATE TABLE IF NOT EXISTS editor_waveforms (
      clip_id TEXT NOT NULL, stream_index INTEGER NOT NULL,
      cache_key TEXT NOT NULL, peaks BLOB NOT NULL,
      PRIMARY KEY (clip_id, stream_index)
    );
    CREATE TRIGGER IF NOT EXISTS delete_editor_waveforms AFTER DELETE ON clips BEGIN
      DELETE FROM editor_waveforms WHERE clip_id = OLD.id;
    END;
    CREATE INDEX IF NOT EXISTS idx_clips_import_source ON clips(import_source_path, import_source_size, import_source_mtime);
  )");
}

std::vector<contract::ClipRecord> Library::list()
{
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  std::vector<contract::ClipRecord> result;
  const std::string sql = std::string("SELECT ") + kSelectColumns + " FROM clips ORDER BY created_at DESC";
  Stmt stmt(db_, sql.c_str());
  while (stmt.step())
    result.push_back(readClipRow(stmt.get()));
  return result;
}

std::optional<contract::ClipRecord> Library::get(const std::string& id)
{
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  const std::string sql = std::string("SELECT ") + kSelectColumns + " FROM clips WHERE id = ?";
  Stmt stmt(db_, sql.c_str());
  stmt.bindText(1, id);
  if (!stmt.step())
    return std::nullopt;
  return readClipRow(stmt.get());
}

std::vector<policy::StorageClip> Library::storageSnapshot()
{
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  std::vector<policy::StorageClip> result;
  const std::string sql = std::string("SELECT ") + kSelectColumns + " FROM clips";
  Stmt stmt(db_, sql.c_str());
  while (stmt.step()) {
    policy::StorageClip clip;
    double importedAt = 0;
    static_cast<contract::ClipRecord&>(clip) = readClipRow(stmt.get(), &importedAt);
    clip.importedAt = importedAt;
    result.push_back(std::move(clip));
  }
  return result;
}

contract::ClipRecord Library::addClip(const contract::ClipRecord& input,
                                       const std::optional<ImportSourceFingerprint>& fingerprint,
                                       const std::optional<contract::ClipLagInfo>& lag,
                                       std::optional<double> importedAt)
{
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  contract::ClipRecord record = input;
  if (record.id.empty())
    record.id = newUuid();
  insertRecord(record, fingerprint, lag, importedAt.value_or(nowMs()));
  auto stored = get(record.id);
  if (!stored)
    throw std::runtime_error("inserted clip could not be loaded");
  return *stored;
}

void Library::insertRecord(const contract::ClipRecord& rec, const std::optional<ImportSourceFingerprint>& fingerprint,
                           const std::optional<contract::ClipLagInfo>& lag, double importedAt)
{
  Stmt stmt(db_,
            "INSERT INTO clips (id, path, thumb, game, created_at, duration_ms, size_bytes, width, height, fps, protected, "
            "source, import_source_path, import_source_size, import_source_mtime, imported_at, lag_json) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
  stmt.bindText(1, rec.id);
  stmt.bindText(2, rec.path);
  stmt.bindText(3, rec.thumb);
  if (rec.game)
    stmt.bindText(4, *rec.game);
  else
    stmt.bindNull(4);
  stmt.bindInt64(5, static_cast<int64_t>(rec.createdAt));
  stmt.bindInt64(6, static_cast<int64_t>(rec.durationMs));
  stmt.bindInt64(7, static_cast<int64_t>(rec.sizeBytes));
  if (rec.width)
    stmt.bindInt64(8, *rec.width);
  else
    stmt.bindNull(8);
  if (rec.height)
    stmt.bindInt64(9, *rec.height);
  else
    stmt.bindNull(9);
  if (rec.fps)
    stmt.bindDouble(10, *rec.fps);
  else
    stmt.bindNull(10);
  stmt.bindInt64(11, rec.protectedClip);
  stmt.bindText(12, rec.source);
  if (fingerprint) {
    stmt.bindText(13, fingerprint->path);
    stmt.bindInt64(14, fingerprint->size);
    stmt.bindDouble(15, fingerprint->mtimeMs);
  } else {
    stmt.bindNull(13);
    stmt.bindNull(14);
    stmt.bindNull(15);
  }
  stmt.bindInt64(16, static_cast<int64_t>(importedAt));
  if (lag)
    stmt.bindText(17, contract::toJson(*lag).dump());
  else
    stmt.bindNull(17);
  stmt.step();
}

std::optional<std::function<void()>> Library::tryLockPath(const std::string& file)
{
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  const std::string key = util::pathKey(file);
  if (busyPaths_.count(key))
    return std::nullopt;
  busyPaths_.insert(key);
  auto released = std::make_shared<bool>(false);
  return std::function<void()>([this, key, released]() {
    if (*released)
      return;
    *released = true;
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    busyPaths_.erase(key);
  });
}

void Library::setProtected(const std::string& id, bool prot)
{
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  if (prot && storageDeleting_.count(id))
    throw std::runtime_error("This clip is already being removed by cleanup");
  Stmt stmt(db_, "UPDATE clips SET protected = ? WHERE id = ?");
  stmt.bindInt64(1, prot ? 1 : 0);
  stmt.bindText(2, id);
  stmt.step();
}

bool Library::deleteClip(const std::string& id)
{
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  auto row = get(id);
  if (!row)
    return false;
  auto release = tryLockPath(row->path);
  if (!release)
    throw std::runtime_error("This clip is being used by another operation");
  try {
    removeFileIgnoringMissing(row->path);
    removeRecord(*row);
    (*release)();
    return true;
  } catch (...) {
    (*release)();
    throw;
  }
}

bool Library::deleteForStorage(const std::string& id, const contract::StorageSettings& settings, double now,
                               bool approved)
{
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  auto row = get(id);
  if (!row)
    return false;
  auto release = tryLockPath(row->path);
  if (!release)
    throw std::runtime_error("This clip is being used by another operation");
  bool deleting = false;
  try {
    // Re-plan immediately before each unlink. New arrivals, favorites, manual
    // deletions and concurrent imports may invalidate the original batch.
    const auto plan = policy::planStorageCleanup(storageSnapshot(), settings, now, approved);
    if (plan.ids.empty() || plan.ids.front() != id) {
      (*release)();
      return false;
    }
    storageDeleting_.insert(id);
    deleting = true;
    removeFileIgnoringMissing(row->path);
    removeRecord(*row);
    storageDeleting_.erase(id);
    (*release)();
    return true;
  } catch (...) {
    if (deleting)
      storageDeleting_.erase(id);
    (*release)();
    throw;
  }
}

void Library::removeRecord(const contract::ClipRecord& row)
{
  {
    Stmt stmt(db_, "DELETE FROM clips WHERE id = ?");
    stmt.bindText(1, row.id);
    stmt.step();
  }
  if (!row.thumb.empty()) {
    std::error_code ec;
    fs::remove(row.thumb, ec);
  }
}

void Library::updatePath(const std::string& id, const std::string& file)
{
  exec("BEGIN IMMEDIATE");
  try {
    Stmt stmt(db_, "UPDATE clips SET path = ? WHERE id = ?");
    stmt.bindText(1, file);
    stmt.bindText(2, id);
    stmt.step();
    if (sqlite3_changes(db_) != 1)
      throw std::runtime_error("The clip record changed during rename");
    exec("COMMIT");
  } catch (...) {
    try {
      exec("ROLLBACK");
    } catch (...) {
    }
    throw;
  }
}

void Library::tryUpdatePath(const std::string& id, const std::string& file)
{
  try {
    updatePath(id, file);
  } catch (...) {
  }
}

contract::ClipRecord Library::renameClip(const std::string& id, const std::string& name)
{
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  auto current = get(id);
  if (!current)
    throw std::runtime_error("The clip is no longer in the library");
  const std::string baseName = validateClipBasename(name);
  const std::string oldPath = current->path;
  const std::string newPath = (fs::path(oldPath).parent_path() / (baseName + ".mp4")).string();
  if (oldPath == newPath)
    return *current;
  auto release = tryLockPath(oldPath);
  if (!release)
    throw std::runtime_error("This clip is being used by another operation");
  const bool caseOnly = util::pathKey(oldPath) == util::pathKey(newPath);
  std::optional<std::function<void()>> lockNew;
  if (!caseOnly) {
    lockNew = tryLockPath(newPath);
    if (!lockNew) {
      (*release)();
      throw std::runtime_error("The destination filename is being changed");
    }
  }
  auto releaseAll = [&]() {
    if (lockNew)
      (*lockNew)();
    (*release)();
  };

  std::string filePath = oldPath;
  try {
    std::error_code ec;
    if (caseOnly) {
      const std::string caseTemp =
          (fs::path(oldPath).parent_path() / ("." + newUuid() + ".rename.mp4")).string();
      retryFileOperation([&]() { fs::rename(oldPath, caseTemp); });
      filePath = caseTemp;
      try {
        retryFileOperation([&]() { fs::rename(caseTemp, newPath); });
        filePath = newPath;
      } catch (const std::exception& renameError) {
        try {
          retryFileOperation([&]() { fs::rename(caseTemp, oldPath); });
          filePath = oldPath;
        } catch (const std::exception& restoreError) {
          tryUpdatePath(id, caseTemp);
          throw std::runtime_error("Rename failed; the clip is preserved at " + caseTemp + ". " + restoreError.what());
        }
        throw std::runtime_error(renameError.what());
      }
    } else {
      // link() gives an exclusive destination even where rename() replaces it.
      std::error_code linkEc;
      fs::create_hard_link(oldPath, newPath, linkEc);
      if (linkEc) {
        if (fs::exists(newPath)) {
          releaseAll();
          throw std::runtime_error("A clip with that filename already exists");
        }
        std::error_code copyEc;
        fs::copy_file(oldPath, newPath, fs::copy_options::none, copyEc);
        if (copyEc) {
          releaseAll();
          if (fs::exists(newPath) || copyEc == std::errc::file_exists)
            throw std::runtime_error("A clip with that filename already exists");
          throw std::runtime_error(copyEc.message());
        }
      }
      try {
        retryFileOperation([&]() { fs::remove(oldPath); });
      } catch (const std::exception& unlinkError) {
        if (!isMissingFile(oldPath)) {
          std::error_code rmEc;
          fs::remove(newPath, rmEc);
          releaseAll();
          throw;
        }
        filePath = newPath;
        tryUpdatePath(id, newPath);
        releaseAll();
        throw std::runtime_error("The old filename could not be removed; the clip is preserved at " + newPath + ". " +
                                 unlinkError.what());
      }
      filePath = newPath;
    }

    try {
      updatePath(id, newPath);
    } catch (const std::exception& databaseError) {
      if (caseOnly) {
        const std::string rollbackTemp =
            (fs::path(oldPath).parent_path() / ("." + newUuid() + ".rollback.mp4")).string();
        try {
          retryFileOperation([&]() { fs::rename(newPath, rollbackTemp); });
          filePath = rollbackTemp;
          retryFileOperation([&]() { fs::rename(rollbackTemp, oldPath); });
          filePath = oldPath;
        } catch (const std::exception& restoreError) {
          tryUpdatePath(id, filePath);
          releaseAll();
          throw std::runtime_error("Library update failed; the clip is preserved at " + filePath + ". " + restoreError.what());
        }
      } else {
        bool restored = false;
        std::error_code linkEc;
        fs::create_hard_link(newPath, oldPath, linkEc);
        if (!linkEc) {
          restored = true;
        } else if (!fs::exists(oldPath)) {
          std::error_code copyEc;
          fs::copy_file(newPath, oldPath, fs::copy_options::none, copyEc);
          if (!copyEc)
            restored = true;
        }
        if (restored) {
          filePath = oldPath;
          std::error_code rmEc;
          fs::remove(newPath, rmEc);
        } else {
          tryUpdatePath(id, newPath);
          releaseAll();
          throw std::runtime_error("Library update failed; the clip is preserved at " + newPath + ". " + databaseError.what());
        }
      }
      releaseAll();
      throw std::runtime_error(databaseError.what());
    }
    auto updated = get(id);
    if (!updated) {
      releaseAll();
      throw std::runtime_error("The renamed clip could not be loaded");
    }
    releaseAll();
    return *updated;
  } catch (...) {
    // Releasing twice is harmless; a path left locked would block the clip
    // until the app restarts.
    releaseAll();
    throw;
  }
}

std::optional<contract::ClipRecord> Library::findSurvivingImport(const ImportSourceFingerprint& fingerprint)
{
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  const std::string sql = std::string("SELECT ") + kSelectColumns +
                          " FROM clips WHERE import_source_path = ? AND import_source_size = ? AND "
                          "import_source_mtime = ? ORDER BY created_at DESC";
  Stmt stmt(db_, sql.c_str());
  stmt.bindText(1, fingerprint.path);
  stmt.bindInt64(2, fingerprint.size);
  stmt.bindDouble(3, fingerprint.mtimeMs);
  while (stmt.step()) {
    const auto record = readClipRow(stmt.get());
    if (busyPaths_.count(util::pathKey(record.path)))
      return record;
    std::error_code ec;
    const fs::file_status status = fs::status(record.path, ec);
    if (!ec && fs::is_regular_file(status))
      return record;
    const bool missing = ec && (ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory);
    if (!missing)
      continue;
    if (busyPaths_.count(util::pathKey(record.path)))
      return record;
    removeRecord(record);
  }
  return std::nullopt;
}

void Library::reconcile()
{
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  for (const auto& row : list()) {
    if (busyPaths_.count(util::pathKey(row.path)) || !isMissingFile(row.path))
      continue;
    auto release = tryLockPath(row.path);
    if (!release)
      continue;
    try {
      auto again = get(row.id);
      if (again && again->path == row.path && isMissingFile(row.path))
        removeRecord(row);
    } catch (...) {
      (*release)();
      throw;
    }
    (*release)();
  }
}

std::optional<std::vector<uint8_t>> Library::waveformGet(const std::string& clipId, int streamIndex,
                                                         const std::string& cacheKey)
{
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  {
    Stmt stmt(db_, "SELECT cache_key, peaks FROM editor_waveforms WHERE clip_id = ? AND stream_index = ?");
    stmt.bindText(1, clipId);
    stmt.bindInt64(2, streamIndex);
    if (!stmt.step())
      return std::nullopt;
    const unsigned char* keyText = sqlite3_column_text(stmt.get(), 0);
    // Keys contain a NUL between the path and the rest.
    const std::string storedKey =
        keyText ? std::string(reinterpret_cast<const char*>(keyText), static_cast<size_t>(sqlite3_column_bytes(stmt.get(), 0)))
                : std::string();
    if (storedKey == cacheKey) {
      const void* blob = sqlite3_column_blob(stmt.get(), 1);
      const int bytes = sqlite3_column_bytes(stmt.get(), 1);
      std::vector<uint8_t> out;
      if (blob && bytes > 0)
        out.assign(static_cast<const uint8_t*>(blob), static_cast<const uint8_t*>(blob) + bytes);
      return out;
    }
  }
  Stmt del(db_, "DELETE FROM editor_waveforms WHERE clip_id = ? AND stream_index = ?");
  del.bindText(1, clipId);
  del.bindInt64(2, streamIndex);
  del.step();
  return std::nullopt;
}

void Library::waveformPut(const std::string& clipId, int streamIndex, const std::string& cacheKey,
                          const std::vector<uint8_t>& peaks)
{
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  // Atomic SQLite write; an in-flight decode cannot resurrect a deleted clip.
  Stmt stmt(db_,
            "INSERT OR REPLACE INTO editor_waveforms (clip_id, stream_index, cache_key, peaks) "
            "SELECT ?, ?, ?, ? WHERE EXISTS (SELECT 1 FROM clips WHERE id = ?)");
  stmt.bindText(1, clipId);
  stmt.bindInt64(2, streamIndex);
  stmt.bindText(3, cacheKey);
  stmt.bindBlob(4, peaks);
  stmt.bindText(5, clipId);
  stmt.step();
}

} // namespace shard::library
