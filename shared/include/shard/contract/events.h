// Core event payload helpers (the `params` shapes of CoreEvent).
#pragma once

#include "shard/contract/rpc.h"

namespace shard::contract {

// clip.queued {request, requestedSec, depth}
// clip.saved / error carry the same request id; clip.dropped {request}.
nlohmann::json clipQueuedParams(uint64_t request, int requestedSec, size_t depth);
nlohmann::json clipSettledParams(uint64_t request);

// hotkey.pressed {id}
nlohmann::json hotkeyPressedParams(const std::string& id);

// game.changed {exe, name, pid, known, elevated}
nlohmann::json gameChangedParams(const std::string& exe, const std::optional<std::string>& name, int pid, bool known,
                                 std::optional<bool> elevated);

// ring.stats {secondsBuffered, mbUsed}
nlohmann::json ringStatsParams(double secondsBuffered, double mbUsed);

// capture.method {method, reason}
nlohmann::json captureMethodParams(const std::string& method, const std::string& reason);

// error {code, message[, request]}
nlohmann::json errorParams(const std::string& code, const std::string& message,
                           std::optional<uint64_t> request = std::nullopt);

// recording.state {active, path}
nlohmann::json recordingStateParams(bool active, const std::string& path);

} // namespace shard::contract
