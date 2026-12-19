// Core -> app event sink ("clip.saved", "capture.subject", ...). Names and
// parameter shapes are the shared contract (shard/contract/events.h).
#pragma once

#include <nlohmann/json.hpp>

namespace shard {

struct Events {
  // Called from arbitrary threads. Implementations must be thread-safe.
  using Sink = void (*)(void* ctx, const char* type, const nlohmann::json& params);
  void* sinkCtx = nullptr;
  Sink sink = nullptr;

  void emit(const char* type, const nlohmann::json& params = nlohmann::json::object()) const
  {
    if (sink)
      sink(sinkCtx, type, params);
  }
};

} // namespace shard
