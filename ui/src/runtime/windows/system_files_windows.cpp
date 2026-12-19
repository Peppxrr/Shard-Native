#include "runtime/fonts.h"
#include "runtime/mapped_file.h"

#include <windows.h>

namespace shard::ui {

Rml::Span<const Rml::byte> mapFileForever(const std::filesystem::path& path)
{
  Rml::Span<const Rml::byte> out;
  const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
  if (file == INVALID_HANDLE_VALUE)
    return out;
  LARGE_INTEGER size = {};
  if (GetFileSizeEx(file, &size) && size.QuadPart > 0) {
    if (const HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr)) {
      if (const void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0))
        out = {static_cast<const Rml::byte*>(view), static_cast<size_t>(size.QuadPart)};
      CloseHandle(mapping); // the view keeps it open
    }
  }
  CloseHandle(file);
  return out;
}

namespace {

std::vector<SystemFont> inFontFolder(std::vector<SystemFont> fonts)
{
  wchar_t windows[MAX_PATH] = {};
  GetWindowsDirectoryW(windows, MAX_PATH);
  const std::filesystem::path folder = std::filesystem::path(windows) / L"Fonts";
  for (SystemFont& font : fonts)
    font.path = folder / font.path;
  std::error_code ec;
  std::erase_if(fonts, [&](const SystemFont& f) { return !std::filesystem::exists(f.path, ec); });
  return fonts;
}

} // namespace

std::vector<SystemFont> systemMonoFonts()
{
  // Cascadia Mono comes with Windows 11, Consolas with every Windows.
  return inFontFolder({{L"CascadiaMono.ttf", 0}, {L"consola.ttf", 0}});
}

std::vector<SystemFont> systemFallbackFonts()
{
  // Chinese, Japanese and Korean share code points but not letter shapes.
  std::vector<SystemFont> east = {{L"msyh.ttc", 1}, {L"YuGothR.ttc", 1}, {L"malgun.ttf", 0}, {L"msjh.ttc", 1}};
  const LANGID language = GetUserDefaultUILanguage();
  const size_t first = PRIMARYLANGID(language) == LANG_JAPANESE ? 1
                       : PRIMARYLANGID(language) == LANG_KOREAN ? 2
                       : language == MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_TRADITIONAL) ||
                               language == MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_HONGKONG)
                           ? 3
                           : 0;
  std::swap(east[0], east[first]);

  std::vector<SystemFont> fonts = {{L"segoeui.ttf", 0}};
  fonts.insert(fonts.end(), east.begin(), east.end());
  for (const wchar_t* name : {L"LeelawUI.ttf", L"seguiemj.ttf", L"seguisym.ttf"})
    fonts.push_back({name, 0});
  return inFontFolder(std::move(fonts));
}

} // namespace shard::ui
