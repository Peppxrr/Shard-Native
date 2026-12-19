#include "runtime/fonts.h"
#include "runtime/mapped_file.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cstdio>
#include <initializer_list>
#include <memory>
#include <string>

namespace shard::ui {

Rml::Span<const Rml::byte> mapFileForever(const std::filesystem::path& path)
{
  Rml::Span<const Rml::byte> out;
  const int file = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (file < 0)
    return out;
  struct stat info = {};
  if (::fstat(file, &info) == 0 && info.st_size > 0) {
    void* view = ::mmap(nullptr, static_cast<size_t>(info.st_size), PROT_READ, MAP_PRIVATE, file, 0);
    if (view != MAP_FAILED)
      out = {static_cast<const Rml::byte*>(view), static_cast<size_t>(info.st_size)};
  }
  ::close(file);
  return out;
}

namespace {

// fontconfig knows the user's preferences and where each distribution keeps
// its fonts. Its command line tool spares a library dependency.
std::vector<SystemFont> match(std::initializer_list<const char*> patterns)
{
  std::vector<SystemFont> fonts;
  for (const char* pattern : patterns) {
    const std::string command = std::string("fc-match -f '%{file}\\n%{index}' ") + pattern + " 2>/dev/null";
    const std::unique_ptr<FILE, int (*)(FILE*)> pipe(::popen(command.c_str(), "r"), &::pclose);
    if (!pipe)
      continue;
    std::string text;
    std::array<char, 512> buffer;
    while (std::fgets(buffer.data(), static_cast<int>(buffer.size()), pipe.get()))
      text += buffer.data();
    const size_t line = text.find('\n');
    if (line == std::string::npos)
      continue;
    SystemFont font{text.substr(0, line), std::atoi(text.c_str() + line + 1) & 0xffff};
    bool known = false;
    for (const SystemFont& f : fonts)
      known = known || (f.path == font.path && f.face == font.face);
    if (!known)
      fonts.push_back(std::move(font));
  }
  return fonts;
}

} // namespace

std::vector<SystemFont> systemMonoFonts()
{
  return match({"monospace"});
}

std::vector<SystemFont> systemFallbackFonts()
{
  return match({"sans-serif:lang=ru", "sans-serif:lang=zh-cn", "sans-serif:lang=ja", "sans-serif:lang=ko", "sans-serif:lang=th", "sans-serif:lang=und-zsye"});
}

} // namespace shard::ui
