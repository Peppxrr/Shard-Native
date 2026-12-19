// Gets the files a theme uses ready for RmlUi: checks them, turns drawings into
// pictures and puts everything into one folder the app reads from. A theme can
// only add files there, not replace anything of the app but icons.
#pragma once

#include "themes/remote/remote_files.h"
#include "themes/theme_store.h"
#include "themes/translator.h"

#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace shard::ui::themes {

// Addresses of files below the Themes folder.
std::string localAddress(const std::string& path);                        // "shard-theme://local/My%20theme/a.svg"
std::optional<std::string> localPath(const std::string& address); // and back

class ThemeFiles final : public ThemeAssets {
public:
  // `stage` is created when the first file goes into it and deleted with this
  // object. Without `remote`, files from the web are refused. `failed` says why
  // an address could not be downloaded.
  ThemeFiles(const ThemeStore* store, const RemoteFiles* remote, const std::map<std::string, std::string>& failed, std::filesystem::path stage, float scale);
  ~ThemeFiles() override;
  ThemeFiles(const ThemeFiles&) = delete;
  ThemeFiles& operator=(const ThemeFiles&) = delete;

  std::string sheet(const std::string& address) override;
  std::string picture(const std::string& address, PictureSize size) override;
  void icon(const std::string& file, const std::string& address) override;
  std::string fontFace(const std::string& address, const std::string& family, const std::string& style, const std::string& weight) override;
  std::string family(const std::vector<std::string>& names) override;

  const std::filesystem::path& stage() const { return stage_; }
  // Everything from the web the theme asked for.
  const std::set<std::pair<std::string, RemoteKind>>& remote() const { return remoteUsed_; }
  // Icon names with their drawings. Emptied by forgetIcons().
  const std::map<std::string, std::string>& icons() const { return icons_; }
  // Icons that keep their own colours instead of taking the colour of the text.
  std::set<std::string> coloredIcons() const;
  void forgetIcons() { icons_.clear(); }
  // Something was refused because too much was used before it. Changing options
  // can add up to that; new files start from nothing.
  bool exhausted() const { return exhausted_; }

private:
  std::string read(const std::string& address, RemoteKind kind);
  std::string store(const std::string& name, const std::string& bytes);
  std::string iconDrawing(const std::string& address);
  [[noreturn]] void exhaust(const char* reason);
  void countPixels(uint64_t pixels);
  std::vector<uint8_t> draw(const std::string& svg, PictureSize size);

  const ThemeStore* store_;
  const RemoteFiles* remote_;
  const std::map<std::string, std::string>& failed_;
  std::filesystem::path stage_;
  float scale_;
  uint64_t pixelsLeft_ = 64 * 1000 * 1000; // for all pictures of the theme
  double timeLeft_ = 1000;                 // milliseconds for all its drawings
  std::set<std::pair<std::string, RemoteKind>> remoteUsed_;
  bool exhausted_ = false;
  std::map<std::string, std::string> icons_;
  std::map<std::string, std::string> drawings_; // address -> SVG of an icon, checked
  std::set<std::string> fonts_;                 // addresses
  size_t fontBytes_ = 0;
  int lookups_ = 32; // for installed fonts; on Linux, each of them starts a program
  std::map<std::string, std::string> pictures_; // address and size -> path
};

} // namespace shard::ui::themes
