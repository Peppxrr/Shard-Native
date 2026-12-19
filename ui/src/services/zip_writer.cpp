#include "services/zip_writer.h"

#include <zlib.h>

#include <ctime>
#include <stdexcept>

namespace shard::ui::services {

namespace {

void put(std::string& out, uint32_t value, int bytes)
{
  for (int i = 0; i < bytes; ++i)
    out += static_cast<char>(value >> (8 * i));
}

std::string deflateRaw(std::string_view data)
{
  z_stream stream{};
  // Negative window bits: raw deflate without the zlib header.
  if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK)
    throw std::runtime_error("Compression is not available");
  std::string out(deflateBound(&stream, static_cast<uLong>(data.size())), '\0');
  stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data.data()));
  stream.avail_in = static_cast<uInt>(data.size());
  stream.next_out = reinterpret_cast<Bytef*>(out.data());
  stream.avail_out = static_cast<uInt>(out.size());
  const int result = deflate(&stream, Z_FINISH);
  out.resize(stream.total_out);
  deflateEnd(&stream);
  if (result != Z_STREAM_END)
    throw std::runtime_error("Compression failed");
  return out;
}

} // namespace

std::string zipMembers(const std::vector<ZipMember>& members, int64_t epochMs)
{
  const std::time_t seconds = static_cast<std::time_t>(epochMs / 1000);
  std::tm local{};
#ifdef _WIN32
  localtime_s(&local, &seconds);
#else
  localtime_r(&seconds, &local);
#endif
  const uint32_t time = static_cast<uint32_t>(local.tm_hour << 11 | local.tm_min << 5 | local.tm_sec / 2);
  const uint32_t date =
      static_cast<uint32_t>(std::max(80, local.tm_year) - 80) << 9 | static_cast<uint32_t>((local.tm_mon + 1) << 5 | local.tm_mday);

  std::string out, directory;
  for (const auto& member : members) {
    const std::string packed = deflateRaw(member.data);
    const uint32_t checksum = static_cast<uint32_t>(
        crc32(0, reinterpret_cast<const Bytef*>(member.data.data()), static_cast<uInt>(member.data.size())));
    const uint32_t offset = static_cast<uint32_t>(out.size());
    // The fields both headers share.
    std::string common;
    put(common, 20, 2);     // version needed
    put(common, 0x0800, 2); // UTF-8 names
    put(common, 8, 2);      // deflate
    put(common, time, 2);
    put(common, date, 2);
    put(common, checksum, 4);
    put(common, static_cast<uint32_t>(packed.size()), 4);
    put(common, static_cast<uint32_t>(member.data.size()), 4);
    put(common, static_cast<uint32_t>(member.name.size()), 2);
    put(common, 0, 2); // extra field

    put(out, 0x04034b50, 4);
    out += common + member.name + packed;

    put(directory, 0x02014b50, 4);
    put(directory, 20, 2); // made by
    directory += common;
    put(directory, 0, 2); // comment
    put(directory, 0, 2); // disk
    put(directory, 0, 2); // internal attributes
    put(directory, 0, 4); // external attributes
    put(directory, offset, 4);
    directory += member.name;
  }
  const uint32_t directoryOffset = static_cast<uint32_t>(out.size());
  out += directory;
  put(out, 0x06054b50, 4);
  put(out, 0, 4); // disks
  put(out, static_cast<uint32_t>(members.size()), 2);
  put(out, static_cast<uint32_t>(members.size()), 2);
  put(out, static_cast<uint32_t>(directory.size()), 4);
  put(out, directoryOffset, 4);
  put(out, 0, 2);
  return out;
}

} // namespace shard::ui::services
