// The running processes from /proc, under the names the rest of Shard uses:
// Wine and Proton programs under their Windows name.
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace shard::platform {

struct ListedProcess {
  uint32_t pid = 0;
  uint32_t parentPid = 0;
  uint64_t startTicks = 0; // clock ticks since boot: tells a reused pid apart
  std::string exe;         // lowercase basename
};

// Keeps the names between snapshots, since reading them costs the most. Not
// thread-safe.
class ProcessList {
public:
  std::vector<ListedProcess> take();

private:
  struct Known {
    uint64_t startTicks = 0;
    std::string link;
    std::string exe;
    bool provisional = false;
  };
  std::unordered_map<uint32_t, Known> known_;
};

} // namespace shard::platform
