// An XDG autostart entry, ~/.config/autostart/shard.desktop like earlier
// versions of Shard wrote it.
#include "platform/autostart.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace shard::ui::platform {

namespace {

namespace fs = std::filesystem;

fs::path entryFile(const Autostart& entry)
{
  if (!entry.location.empty())
    return fs::u8path(entry.location) / "shard.desktop";
  const char* config = std::getenv("XDG_CONFIG_HOME");
  const char* home = std::getenv("HOME");
  const fs::path base = config && *config ? fs::u8path(config) : fs::u8path(home ? home : ".") / ".config";
  return base / "autostart" / "shard.desktop";
}

// Desktop Entry quoting, then the escape every string value gets; % starts a
// field code.
std::string quote(const std::string& arg)
{
  std::string quoted = "\"";
  for (const char c : arg) {
    if (c == '"' || c == '`' || c == '$' || c == '\\')
      quoted += '\\';
    quoted += c;
  }
  quoted += '"';
  std::string out;
  for (const char c : quoted)
    out += c == '\\' ? std::string("\\\\") : c == '%' ? std::string("%%") : std::string(1, c);
  return out;
}

std::string contents(const Autostart& entry)
{
  // An AppImage starts through its image file, not the temporary mount the
  // program runs from.
  const char* image = std::getenv("APPIMAGE");
  std::string exec = quote(image && *image ? image : entry.program);
  for (const auto& arg : entry.args)
    exec += " " + quote(arg);
  return "[Desktop Entry]\nType=Application\nName=Shard\nExec=" + exec +
         "\nTerminal=false\nX-GNOME-Autostart-enabled=true\n";
}

std::string read(const fs::path& file)
{
  std::ifstream in(file, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  return in ? text.str() : std::string();
}

} // namespace

void setAutostart(const Autostart& entry, bool enabled, bool)
{
  const fs::path file = entryFile(entry);
  std::error_code ec;
  if (!enabled) {
    fs::remove(file, ec);
    if (ec)
      throw std::runtime_error(ec.message());
    return;
  }
  const std::string text = contents(entry);
  if (read(file) == text)
    return;
  fs::create_directories(file.parent_path(), ec);
  std::ofstream out(file, std::ios::binary | std::ios::trunc);
  out << text;
  if (!out)
    throw std::runtime_error("The autostart entry could not be written");
}

bool autostartEnabled(const Autostart& entry)
{
  const std::string text = read(entryFile(entry));
  return !text.empty() && text == contents(entry);
}

} // namespace shard::ui::platform
