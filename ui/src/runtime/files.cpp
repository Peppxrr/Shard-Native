#include "runtime/files.h"

#include <algorithm>
#include <cstring>
#include <fstream>

namespace shard::ui {

namespace fs = std::filesystem;

namespace {
struct OpenFile {
  std::string bytes;
  size_t position = 0;
};
} // namespace

fs::path Files::resolve(const std::string& path) const
{
  std::string clean = path;
  if (const size_t query = clean.find('?'); query != std::string::npos)
    clean.resize(query);
  const fs::path relative = fs::u8path(clean).lexically_normal();
  if (relative.empty() || relative.is_absolute() || relative.has_root_path() || *relative.begin() == "..")
    return {};
  std::error_code ec;
  // Documents are code: a theme changes how they look, not what is in them.
  const bool replaceable = relative.extension() != ".rml";
  for (const fs::path& overlay : overlays_)
    if (replaceable && fs::is_regular_file(overlay / relative, ec))
      return overlay / relative;
  return fs::is_regular_file(root_ / relative, ec) ? root_ / relative : fs::path();
}

bool Files::read(const std::string& path, std::string& out) const
{
  const fs::path file = resolve(path);
  if (file.empty())
    return false;
  std::ifstream in(file, std::ios::binary | std::ios::ate);
  const auto size = in ? static_cast<std::streamoff>(in.tellg()) : -1;
  if (size < 0)
    return false;
  out.resize(static_cast<size_t>(size));
  in.seekg(0);
  in.read(out.data(), size);
  return in.good() || size == 0;
}

Files::Changes Files::changes(fs::file_time_type& since) const
{
  Changes out;
  fs::file_time_type newest = since;
  auto scan = [&](const fs::path& root) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
      if (const auto time = it->last_write_time(ec); !ec && time > since && it->is_regular_file(ec)) {
        newest = std::max(newest, time);
        (it->path().extension() == ".rcss" ? out.styles : out.others) = true;
      }
  };
  scan(root_);
  for (const fs::path& overlay : overlays_)
    scan(overlay);
  since = newest;
  return out;
}

Rml::FileHandle Files::Open(const Rml::String& path)
{
  auto file = std::make_unique<OpenFile>();
  return read(path, file->bytes) ? reinterpret_cast<uintptr_t>(file.release()) : 0;
}

void Files::Close(Rml::FileHandle file)
{
  delete reinterpret_cast<OpenFile*>(file);
}

size_t Files::Read(void* buffer, size_t size, Rml::FileHandle handle)
{
  auto& file = *reinterpret_cast<OpenFile*>(handle);
  const size_t count = std::min(size, file.bytes.size() - file.position);
  std::memcpy(buffer, file.bytes.data() + file.position, count);
  file.position += count;
  return count;
}

bool Files::Seek(Rml::FileHandle handle, long offset, int origin)
{
  auto& file = *reinterpret_cast<OpenFile*>(handle);
  const long long base = origin == SEEK_CUR ? static_cast<long long>(file.position) : origin == SEEK_END ? static_cast<long long>(file.bytes.size()) : 0;
  const long long target = base + offset;
  if (target < 0 || target > static_cast<long long>(file.bytes.size()))
    return false;
  file.position = static_cast<size_t>(target);
  return true;
}

size_t Files::Tell(Rml::FileHandle file)
{
  return reinterpret_cast<OpenFile*>(file)->position;
}

size_t Files::Length(Rml::FileHandle file)
{
  return reinterpret_cast<OpenFile*>(file)->bytes.size();
}

} // namespace shard::ui
