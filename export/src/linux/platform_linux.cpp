#include "../platform.h"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace shard::exporter {

void lowerPriority()
{
  // There is no process-wide GPU priority here.
  setpriority(PRIO_PROCESS, 0, 5);
}

bool renameNew(const std::filesystem::path& from, const std::filesystem::path& to)
{
  if (::syscall(SYS_renameat2, AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), RENAME_NOREPLACE) == 0)
    return true;
  if (errno != EINVAL && errno != ENOSYS)
    return false;
  // File systems without it: a hard link fails on an existing name as well.
  if (::link(from.c_str(), to.c_str()) == 0) {
    ::unlink(from.c_str());
    return true;
  }
  if (errno == EEXIST || ::access(to.c_str(), F_OK) == 0)
    return false;
  return ::rename(from.c_str(), to.c_str()) == 0;
}

void prepareStreams()
{
  ::setenv("SVT_LOG", "1", 0); // SVT-AV1 otherwise prints its settings
  // The app going away shows as a failed write, not as a signal.
  std::signal(SIGPIPE, SIG_IGN);
}

} // namespace shard::exporter
