#include "capture/linux/vkcapture_protocol.h"

#include <algorithm>
#include <cstring>

namespace shard::capture::vkcapture {

namespace {

constexpr uint8_t kHelloType = 10, kTextureType = 11;
constexpr size_t kExeLength = 48;
constexpr int64_t kAnswerTimeoutMs = 5000;

// VkColorSpaceKHR
constexpr uint32_t kExtendedSrgbLinear = 1000104002;
constexpr uint32_t kHdr10St2084 = 1000104008;

// The message is a packed struct in the byte order of the machine.
template <class T>
T read(std::span<const uint8_t, kMessageSize> bytes, size_t offset)
{
  T value;
  std::memcpy(&value, bytes.data() + offset, sizeof(value));
  return value;
}

bool sameName(const std::string& a, const std::string& b)
{
  const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
  return std::equal(a.begin(), a.end(), b.begin(), b.end(), [&](char x, char y) { return lower(x) == lower(y); });
}

Message parseTexture(std::span<const uint8_t, kMessageSize> bytes, size_t fileDescriptors)
{
  const size_t planes = bytes[1];
  const auto width = read<int32_t>(bytes, 2), height = read<int32_t>(bytes, 6);
  if (!planes || planes > gpu::kMaxDmaBufPlanes || planes != fileDescriptors || width < 1 || height < 1 ||
      width > 16384 || height > 16384)
    return {};
  Texture texture;
  auto& image = texture.image;
  image.width = static_cast<uint32_t>(width);
  image.height = static_cast<uint32_t>(height);
  image.format = read<uint32_t>(bytes, 10);
  image.modifier = read<uint64_t>(bytes, 46);
  image.planeCount = static_cast<int>(planes);
  for (size_t i = 0; i < planes; i++) {
    const auto stride = read<int32_t>(bytes, 14 + i * 4), offset = read<int32_t>(bytes, 30 + i * 4);
    if (stride < 0 || offset < 0)
      return {};
    image.planes[i].stride = static_cast<uint32_t>(stride);
    image.planes[i].offset = static_cast<uint32_t>(offset);
  }
  if (!gpu::drmBytesPerPixel(image.format))
    return {};
  texture.flipY = bytes[58] != 0;
  switch (read<uint32_t>(bytes, 59)) {
  case kExtendedSrgbLinear: texture.colorSpace = gpu::ColorSpace::Scrgb; break;
  case kHdr10St2084: texture.colorSpace = gpu::ColorSpace::Hdr10Pq; break;
  default: break;
  }
  return texture;
}

} // namespace

Message parseMessage(std::span<const uint8_t, kMessageSize> bytes, size_t fileDescriptors)
{
  if (bytes[0] == kTextureType)
    return parseTexture(bytes, fileDescriptors);
  if (bytes[0] != kHelloType || fileDescriptors)
    return {};
  const char* name = reinterpret_cast<const char*>(bytes.data()) + 1;
  Hello hello{std::string(name, std::find(name, name + kExeLength, '\0'))};
  if (hello.exe.empty())
    return {};
  return hello;
}

std::array<uint8_t, kControlSize> encodeControl(bool capturing, Transfer transfer, const DeviceUuid& device)
{
  std::array<uint8_t, kControlSize> out{};
  out[0] = capturing;
  out[1] = capturing && transfer == Transfer::NoModifiers;
  out[2] = capturing && (transfer == Transfer::Linear || transfer == Transfer::SystemMemory);
  out[3] = capturing && transfer == Transfer::SystemMemory;
  std::copy(device.begin(), device.end(), out.begin() + 4);
  return out;
}

void Exchange::start(int64_t nowMs)
{
  transfer_ = Transfer::Modifiers;
  waitingSinceMs_ = std::max<int64_t>(nowMs, 1);
}

bool Exchange::textureUnusable(int64_t nowMs)
{
  if (transfer_ == Transfer::SystemMemory)
    return false;
  transfer_ = static_cast<Transfer>(static_cast<int>(transfer_) + 1);
  waitingSinceMs_ = std::max<int64_t>(nowMs, 1);
  return true;
}

bool Exchange::timedOut(int64_t nowMs) const
{
  return waitingSinceMs_ && nowMs - waitingSinceMs_ > kAnswerTimeoutMs;
}

const Client* findClient(const std::vector<Client>& clients, uint32_t pid, const std::string& exe)
{
  const std::string name = exe.substr(0, kExeLength - 1);
  const Client *samePid = nullptr, *sameExe = nullptr;
  for (const auto& client : clients) {
    if (pid && client.pid == pid && (!samePid || client.id > samePid->id))
      samePid = &client;
    if (!name.empty() && sameName(client.exe, name) && (!sameExe || client.id > sameExe->id))
      sameExe = &client;
  }
  return samePid ? samePid : sameExe;
}

} // namespace shard::capture::vkcapture
