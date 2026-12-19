#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

namespace shard::update {

class Sha256 {
public:
  Sha256();
  void update(const void* data, size_t size);
  // Lower-case hexadecimal. The object must not be used afterwards.
  std::string finish();

private:
  void block(const uint8_t* data);

  std::array<uint32_t, 8> state_;
  std::array<uint8_t, 64> buffer_{};
  size_t buffered_ = 0;
  uint64_t total_ = 0;
};

// Empty when the file cannot be read completely.
std::string sha256File(const std::filesystem::path& file);

} // namespace shard::update
