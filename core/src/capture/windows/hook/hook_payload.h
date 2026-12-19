// The official signed OBS graphics-hook payload next to the core.
//
// No OBS file from the payload directory is launched or injected before its
// bytes match the SHA-256 pinned at build time, its Authenticode signature
// verifies, and the signer is the pinned OBS certificate. This is the runtime
// half of the gate in cmake/payload_verify.cmake; it protects other processes
// from a file that was swapped after installation. Shard's own offset helpers
// in the same directory are pinned by hash alone (hook_offsets.h).
#pragma once

#include "capture/windows/hook/hook_handle.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace shard::hook {

struct PayloadFile {
  std::string name;
  std::string sha256;           // lowercase hex
  std::string signerThumbprint; // uppercase hex SHA-1 of the signing certificate
  bool operator==(const PayloadFile&) const = default;
};

struct PayloadManifest {
  std::string obsVersion;
  std::string obsCommit;
  std::string signer; // certificate subject name
  std::vector<PayloadFile> files;

  const PayloadFile* find(std::string_view name) const;
  bool operator==(const PayloadManifest&) const = default;
};

// manifest.json; nullopt (and `error`) when it is malformed.
std::optional<PayloadManifest> parsePayloadManifest(const std::string& json, std::string& error);

// The manifest this binary was built with.
const PayloadManifest& pinnedManifest();

// What a failed check means for the next attempt.
enum class FileCheck {
  Ok,
  Unreadable, // missing or in use; may pass later
  Rejected,   // the wrong file
};

// Opens a file and compares its SHA-256 (lowercase hex). While the returned
// handle is open nobody can write, rename or delete the file, and programs can
// still start from it or load it: the result stays true for as long as the
// handle is held. Empty with the reason in `error` otherwise.
UniqueHandle openPinnedFile(const std::filesystem::path& path, const std::string& sha256, std::string& error,
                            FileCheck* check = nullptr);

// The same for a file of the signed payload, with its architecture and
// Authenticode signer.
UniqueHandle openPayloadFile(const std::filesystem::path& path, const PayloadFile& expected, const std::string& signer,
                             std::string& error, FileCheck* check = nullptr);

class HookPayload {
public:
  // Verifies the manifest and all four signed files. nullptr with the reason
  // in `error`.
  static std::shared_ptr<HookPayload> open(const std::filesystem::path& directory, std::string& error);

  // Absolute path with links resolved.
  const std::filesystem::path& directory() const { return directory_; }
  std::filesystem::path hookDll(bool is64Bit) const;
  std::filesystem::path injectHelper(bool is64Bit) const;

  // Checks a file right before it is used; hold the handle until it has been.
  // The whole file is read again every time: size and timestamps can be forged.
  UniqueHandle openVerified(const std::filesystem::path& file, std::string& error, FileCheck* check = nullptr) const;

private:
  explicit HookPayload(std::filesystem::path directory) : directory_(std::move(directory)) {}
  std::filesystem::path directory_;
};

} // namespace shard::hook
