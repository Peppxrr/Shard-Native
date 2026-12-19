#include "platform/linux/text_file.h"

#include <fstream>
#include <iterator>
#include <string>

namespace shard::platform {

bool writeFileIfChanged(const std::filesystem::path& file, std::string_view text)
{
  {
    std::ifstream in(file, std::ios::binary);
    if (in && std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()) == text)
      return true;
  }
  std::error_code ec;
  std::filesystem::create_directories(file.parent_path(), ec);
  std::filesystem::path temp = file;
  temp += ".tmp";
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    out << text;
    out.flush();
    if (!out) {
      std::filesystem::remove(temp, ec);
      return false;
    }
  }
  std::filesystem::rename(temp, file, ec);
  if (!ec)
    return true;
  std::error_code ignored;
  std::filesystem::remove(temp, ignored);
  return false;
}

} // namespace shard::platform
