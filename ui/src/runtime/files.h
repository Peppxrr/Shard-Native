// Where RML, RCSS, fonts and images come from. Every path is relative to the
// asset root ("rcss/base.rcss"). Overlay folders are searched first, so a theme
// replaces a file by having one with the same path.
#pragma once

#include <RmlUi/Core/FileInterface.h>

#include <filesystem>
#include <string>
#include <vector>

namespace shard::ui {

class Files final : public Rml::FileInterface {
public:
  void setRoot(std::filesystem::path root) { root_ = std::move(root); }
  // Highest priority first.
  void setOverlays(std::vector<std::filesystem::path> overlays) { overlays_ = std::move(overlays); }

  // Empty if there is no such file. Absolute paths and ".." never resolve:
  // theme files must not reach outside their folder.
  std::filesystem::path resolve(const std::string& path) const;
  bool read(const std::string& path, std::string& out) const;
  // For reloading during development: what was saved below all roots after
  // `since`, which moves to the newest change.
  struct Changes {
    bool styles = false, others = false;
  };
  Changes changes(std::filesystem::file_time_type& since) const;

  Rml::FileHandle Open(const Rml::String& path) override;
  void Close(Rml::FileHandle file) override;
  size_t Read(void* buffer, size_t size, Rml::FileHandle file) override;
  bool Seek(Rml::FileHandle file, long offset, int origin) override;
  size_t Tell(Rml::FileHandle file) override;
  size_t Length(Rml::FileHandle file) override;
  bool LoadFile(const Rml::String& path, Rml::String& out) override { return read(path, out); }

private:
  std::filesystem::path root_;
  std::vector<std::filesystem::path> overlays_;
};

} // namespace shard::ui
