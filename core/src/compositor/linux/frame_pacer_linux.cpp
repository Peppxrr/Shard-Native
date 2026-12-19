#include "compositor/frame_pacer.h"

#include "media/clock.h"

#include <poll.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

namespace shard {

namespace {

class PacerLinux final : public FramePacer {
public:
  PacerLinux() : wake_(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK))
  {
    pthread_setname_np(pthread_self(), "shard render");
    // The kernel may delay timers of ordinary threads by 50 microseconds to
    // save wake-ups.
    prctl(PR_SET_TIMERSLACK, 1UL, 0UL, 0UL, 0UL);
    // Priorities are per thread on Linux. Only users whose limits allow it
    // (RLIMIT_NICE) may raise one; everybody else keeps the normal priority.
    setpriority(PRIO_PROCESS, 0, -10);
  }

  ~PacerLinux() override
  {
    if (wake_ >= 0)
      close(wake_);
  }

  void sleepUntil(int64_t us) override
  {
    const int64_t wait = us - mediaNowUs();
    if (wait <= 0)
      return;
    timespec timeout = {};
    timeout.tv_sec = static_cast<time_t>(wait / 1'000'000);
    timeout.tv_nsec = static_cast<long>(wait % 1'000'000 * 1000);
    pollfd event = {wake_, POLLIN, 0};
    if (ppoll(&event, 1, &timeout, nullptr) > 0) {
      uint64_t count = 0;
      [[maybe_unused]] const ssize_t read = ::read(wake_, &count, sizeof(count));
    }
  }

  void wake() override
  {
    const uint64_t one = 1;
    [[maybe_unused]] const ssize_t written = ::write(wake_, &one, sizeof(one));
  }

private:
  const int wake_;
};

} // namespace

std::unique_ptr<FramePacer> FramePacer::create() { return std::make_unique<PacerLinux>(); }

} // namespace shard
