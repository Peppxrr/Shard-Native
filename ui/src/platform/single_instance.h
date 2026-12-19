// One running app per user data folder. A second start hands its arguments to
// the first one and ends.
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace shard::ui::platform {

class SingleInstance {
public:
  using Handler = std::function<void(std::vector<std::string> args)>; // any thread

  virtual ~SingleInstance() = default; // gives the place to the next start

  // Null when another instance has the folder; it has the arguments then and
  // may come to the front. When the system refuses the check altogether, the
  // app runs: starting twice is better than not at all.
  static std::unique_ptr<SingleInstance> claim(const std::string& userDataDir, const std::vector<std::string>& args,
                                               Handler handler);
};

} // namespace shard::ui::platform
