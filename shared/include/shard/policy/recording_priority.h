// Recording priority effective state, ported from
// app/src/shared/recording-priority.ts (pure parts).
#pragma once

#include "shard/contract/rpc.h"

#include <optional>
#include <string>

namespace shard::policy {

using RecordingPriorityState = std::string; // loading|unsupported|busy|off|active|inactive
using RecordingPriorityProblem = std::string; // "" (none) or problem id

struct RecordingPriorityEffect {
  RecordingPriorityState state = "loading";
  std::optional<RecordingPriorityProblem> problem;
};

RecordingPriorityEffect recordingPriorityEffect(const std::optional<contract::RecordingPriorityStatus>& status);
std::string recordingPriorityProblemText(const std::string& problem);
bool recordingPriorityLimitedByHags(const std::optional<contract::RecordingPriorityStatus>& status);
inline constexpr const char* kHagsPriorityText =
    "Hardware-accelerated GPU scheduling is on, so Windows gives Shard the same GPU priority with or without this "
    "setting. To let Recording priority raise it further, turn off Hardware-accelerated GPU scheduling in Windows "
    "graphics settings and restart your PC.";

// Flat diagnostics record answering "is Recording priority working, and if
// not, why", next to the capture facts it affects.
nlohmann::json recordingPriorityDiagnostics(const contract::RecordingPriorityStatus& status,
                                            const std::string& launchMode,
                                            const std::optional<contract::PerfSession>& session,
                                            const std::optional<contract::PerfSample>& latest);

} // namespace shard::policy
