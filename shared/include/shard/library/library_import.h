// Medal import file scanning and clip filename handling, ported from
// app/src/main/library-import.ts (plain filesystem/JSON work).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace shard::library {

struct ImportTreeScan {
  std::vector<std::string> files;
  int skipped = 0;
  std::vector<std::string> errors;
};

struct MedalImportMetadata {
  std::optional<std::string> game;
  int64_t createdAt = 0; // epoch ms
};

struct ImportSourceFingerprint {
  std::string path;
  int64_t size = 0;
  double mtimeMs = 0;
};

ImportSourceFingerprint sourceFingerprint(const std::string& file, int64_t size, double mtimeMs);

// Recursively lists regular .mp4 files under `root` (resolved real paths),
// skipping symbolic links and paths that escape the folder. Sorted.
ImportTreeScan scanMp4Tree(const std::string& root);

// Medal folder layout / MedalTV<Game><17-digit timestamp>.mp4 metadata.
MedalImportMetadata medalImportMetadata(const std::string& root, const std::string& file, double modifiedAtMs);

// Validates a user-entered clip basename (without trailing .mp4), throwing
// std::runtime_error with the user-facing messages from the old app.
std::string validateClipBasename(const std::string& input);

// Copies an MP4 to a unique "<name>.mp4" / "<name> (2).mp4" path in
// `destinationDirectory` without overwriting an existing file.
std::string copyMp4ToUniquePath(const std::string& source, const std::string& destinationDirectory);

} // namespace shard::library
