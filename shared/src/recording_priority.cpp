#include "shard/policy/recording_priority.h"

namespace shard::policy {

RecordingPriorityEffect recordingPriorityEffect(const std::optional<contract::RecordingPriorityStatus>& status)
{
  if (!status)
    return {"loading", std::nullopt};
  if (!status->supported)
    return {"unsupported", std::nullopt};
  if (status->busy)
    return {"busy", std::nullopt};
  if (!status->enabled)
    return {"off", std::nullopt};
  if (status->coreElevated && status->gpuPriority == "set")
    return {"active", std::nullopt};

  const bool reported = status->gpuVendor.has_value();
  std::optional<RecordingPriorityProblem> problem;
  if (status->coreElevated) {
    if (status->gpuPriority == "failed")
      problem = "gpu_priority_failed";
    else if (status->gpuVendor && *status->gpuVendor == "intel")
      problem = "gpu_priority_unsupported";
    else
      problem = "gpu_priority_unknown";
  } else {
    if (!status->installed)
      problem = "not_installed";
    else if (!status->current)
      problem = "task_stale";
    else if (reported)
      problem = "core_not_elevated";
    else
      problem = std::nullopt;
  }
  return {"inactive", problem};
}

std::string recordingPriorityProblemText(const std::string& problem)
{
  if (problem == "not_installed")
    return "Recording priority isn't set up for this Windows account, so Shard is recording normally.";
  if (problem == "task_stale")
    return "Recording priority needs to be set up again, so Shard is recording normally.";
  if (problem == "core_not_elevated")
    return "The capture core started without administrator rights, so Shard is recording normally.";
  if (problem == "gpu_priority_failed")
    return "Windows or your graphics driver didn't apply GPU priority, so recording runs at normal priority.";
  if (problem == "gpu_priority_unsupported")
    return "Intel graphics don't support the GPU priority Shard uses, so recording runs at normal priority.";
  if (problem == "gpu_priority_unknown")
    return "Your graphics driver didn't report GPU priority, so recording may run at normal priority.";
  return "";
}

bool recordingPriorityLimitedByHags(const std::optional<contract::RecordingPriorityStatus>& status)
{
  return status && status->supported && status->hags.has_value() && *status->hags &&
         status->gpuVendor.has_value() && *status->gpuVendor != "intel";
}

nlohmann::json recordingPriorityDiagnostics(const contract::RecordingPriorityStatus& status,
                                            const std::string& launchMode,
                                            const std::optional<contract::PerfSession>& session,
                                            const std::optional<contract::PerfSample>& latest)
{
  const auto effect = recordingPriorityEffect(status);
  const contract::PerfEncoderPath* encoder = nullptr;
  if (session) {
    if (session->replayEncoder)
      encoder = &*session->replayEncoder;
    else if (session->recordingEncoder)
      encoder = &*session->recordingEncoder;
  }
  nlohmann::json out;
  out["setting"] = status.enabled ? "enabled" : "disabled";
  out["effective"] = effect.state;
  out["problem"] = effect.problem ? nlohmann::json(*effect.problem) : nlohmann::json(nullptr);
  out["problemText"] = effect.problem ? nlohmann::json(recordingPriorityProblemText(*effect.problem)) : nlohmann::json(nullptr);
  out["lastMessage"] = status.message ? nlohmann::json(*status.message) : nlohmann::json(nullptr);
  out["task"] = {{"installed", status.installed}, {"current", status.current}};
  out["launchMode"] = launchMode;
  out["coreElevated"] = session ? nlohmann::json(session->elevated) : nlohmann::json(nullptr);
  out["gpuPriority"] = session ? nlohmann::json(session->gpuPriority) : nlohmann::json("unknown");
  out["gpuVendor"] = session ? nlohmann::json(session->adapterVendor) : nlohmann::json(nullptr);
  out["hags"] = session && session->hags ? nlohmann::json(*session->hags) : nlohmann::json(nullptr);
  out["limitedByHags"] = recordingPriorityLimitedByHags(status);
  out["processPriority"] = session ? nlohmann::json(session->processPriority) : nlohmann::json(nullptr);
  out["captureMethod"] = session ? nlohmann::json(session->capture.method) : nlohmann::json(nullptr);
  out["encoder"] = encoder ? nlohmann::json(encoder->encoder) : nlohmann::json(nullptr);
  out["zeroCopy"] = encoder ? nlohmann::json(encoder->zeroCopy) : nlohmann::json(nullptr);
  if (latest && latest->gpu.available) {
    out["gpu3dPct"] = latest->gpu.engine3d ? nlohmann::json(*latest->gpu.engine3d) : nlohmann::json(nullptr);
    out["videoEncodePct"] = latest->gpu.videoEncode ? nlohmann::json(*latest->gpu.videoEncode) : nlohmann::json(nullptr);
  } else {
    out["gpu3dPct"] = nullptr;
    out["videoEncodePct"] = nullptr;
  }
  out["backlogMs"] = latest ? nlohmann::json(latest->backlogMs) : nlohmann::json(nullptr);
  out["lagCause"] = latest ? nlohmann::json(latest->cause) : nlohmann::json(nullptr);
  return out;
}

} // namespace shard::policy
