#include "shard/export/protocol.h"

#include "shard/util/json.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace shard::exporter {

using nlohmann::json;

namespace {

// Text from drivers and file names is not always valid UTF-8.
std::string dump(const json& value) { return value.dump(-1, ' ', false, json::error_handler_t::replace); }

json parse(const std::string& text)
{
  json value = json::parse(text, nullptr, false);
  if (!value.is_object())
    throw std::runtime_error("The export message is not a JSON object");
  return value;
}

double number(const json& value, const char* key)
{
  double result = 0;
  if (!util::jsonNumber(value, key, result) || !std::isfinite(result))
    throw std::runtime_error(std::string("The export job has no valid \"") + key + "\"");
  return result;
}

const json& list(const json& value, const char* key)
{
  if (!value.is_object() || !value.contains(key) || !value[key].is_array())
    throw std::runtime_error(std::string("The export job has no \"") + key + "\" list");
  return value[key];
}

json segmentsToJson(const std::vector<media::Segment>& segments)
{
  json result = json::array();
  for (const media::Segment& segment : segments)
    result.push_back({{"timelineStart", segment.timelineStart},
                      {"sourceStart", segment.sourceStart},
                      {"sourceEnd", segment.sourceEnd}});
  return result;
}

std::vector<media::Segment> segmentsFromJson(const json& values)
{
  std::vector<media::Segment> result;
  for (const json& value : values)
    result.push_back({number(value, "timelineStart"), number(value, "sourceStart"), number(value, "sourceEnd")});
  return result;
}

} // namespace

std::string toJson(const ExportJob& job)
{
  json tracks = json::array();
  for (const media::AudioTrackPlan& track : job.plan.audio)
    tracks.push_back({{"streamIndex", track.streamIndex},
                      {"name", track.name},
                      {"included", track.included},
                      {"muted", track.muted},
                      {"volume", track.volume},
                      {"clips", segmentsToJson(track.segments)}});
  return dump({{"type", "export"},
               {"protocol", kProtocolVersion},
               {"id", job.id},
               {"input", job.input},
               {"outputDir", job.outputDir},
               {"project", {{"videoClips", segmentsToJson(job.plan.video)}, {"audioTracks", std::move(tracks)}}},
               {"settings",
                {{"targetMb", job.settings.targetMb},
                 {"encoder", job.settings.encoder},
                 {"resolution", job.settings.resolution}}},
               {"method", job.method}});
}

ExportJob jobFromJson(const std::string& text)
{
  const json value = parse(text);
  if (util::jsonStringOr(value, "type", "") != "export")
    throw std::runtime_error("The message is not an export job");
  if (const int version = util::jsonIntOr(value, "protocol", 0); version != kProtocolVersion)
    throw std::runtime_error("The export job uses protocol " + std::to_string(version) + ", this worker speaks " +
                             std::to_string(kProtocolVersion));
  ExportJob job;
  job.id = util::jsonStringOr(value, "id", "");
  // It becomes part of a file name.
  if (job.id.empty() || job.id.size() > 64 || !std::all_of(job.id.begin(), job.id.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_';
      }))
    throw std::runtime_error("The export job has no valid \"id\"");
  job.input = util::jsonStringOr(value, "input", "");
  job.outputDir = util::jsonStringOr(value, "outputDir", "");
  if (job.input.empty() || job.outputDir.empty())
    throw std::runtime_error("The export job needs \"input\" and \"outputDir\"");
  if (!value.contains("project"))
    throw std::runtime_error("The export job has no \"project\"");
  const json& project = value["project"];
  job.plan.video = segmentsFromJson(list(project, "videoClips"));
  for (const json& entry : list(project, "audioTracks")) {
    media::AudioTrackPlan track;
    track.streamIndex = static_cast<int>(number(entry, "streamIndex"));
    track.name = util::jsonStringOr(entry, "name", "");
    track.included = util::jsonBoolOr(entry, "included", true);
    track.muted = util::jsonBoolOr(entry, "muted", false);
    track.volume = util::jsonNumberOr(entry, "volume", 1);
    track.segments = segmentsFromJson(list(entry, "clips"));
    job.plan.audio.push_back(std::move(track));
  }
  if (value.contains("settings")) {
    const json& settings = value["settings"];
    job.settings.targetMb = util::jsonNumberOr(settings, "targetMb", job.settings.targetMb);
    job.settings.encoder = util::jsonStringOr(settings, "encoder", job.settings.encoder);
    job.settings.resolution = util::jsonStringOr(settings, "resolution", job.settings.resolution);
  }
  job.method = util::jsonStringOr(value, "method", "auto");
  return job;
}

std::string toJson(const ExportUpdate& update)
{
  json value{{"type", "progress"},
             {"phase", update.phase},
             {"percent", update.percent},
             {"elapsedSec", update.elapsedSec},
             {"totalSec", update.totalSec},
             {"attempt", update.attempt}};
  if (update.etaSec)
    value["etaSec"] = *update.etaSec;
  return dump(value);
}

std::string toJson(const ExportOutcome& outcome)
{
  json value{{"type", "done"},
             {"ok", outcome.ok},
             {"attempts", outcome.attempts},
             {"tookSec", outcome.tookSec},
             {"fallbacks", outcome.fallbacks}};
  if (outcome.ok) {
    value["path"] = outcome.path;
    value["sizeMb"] = outcome.sizeMb;
    value["overTarget"] = outcome.overTarget;
    value["method"] = outcome.method;
    value["encoder"] = outcome.encoder;
    value["width"] = outcome.width;
    value["height"] = outcome.height;
  } else {
    value["cancelled"] = outcome.cancelled;
    value["error"] = outcome.error;
  }
  return dump(value);
}

std::string toJson(const std::vector<ExportEncoderInfo>& encoders)
{
  json entries = json::array();
  for (const ExportEncoderInfo& encoder : encoders)
    entries.push_back({{"id", encoder.id},
                       {"label", encoder.label},
                       {"codec", encoder.codec},
                       {"vendor", encoder.vendor},
                       {"hardware", encoder.hardware},
                       {"preferred", encoder.preferred}});
  return dump({{"type", "encoders"}, {"encoders", std::move(entries)}});
}

WorkerMessage messageFromJson(const std::string& line)
{
  const json value = parse(line);
  WorkerMessage message;
  const std::string type = util::jsonStringOr(value, "type", "");
  if (type == "progress") {
    message.type = WorkerMessage::Type::Update;
    ExportUpdate& update = message.update;
    update.phase = util::jsonStringOr(value, "phase", "");
    update.percent = std::clamp(util::jsonNumberOr(value, "percent", 0), 0.0, 100.0);
    update.elapsedSec = util::jsonNumberOr(value, "elapsedSec", 0);
    update.totalSec = util::jsonNumberOr(value, "totalSec", 0);
    update.attempt = util::jsonIntOr(value, "attempt", 1);
    if (double eta = 0; util::jsonNumber(value, "etaSec", eta))
      update.etaSec = eta;
  } else if (type == "done") {
    message.type = WorkerMessage::Type::Outcome;
    ExportOutcome& outcome = message.outcome;
    outcome.ok = util::jsonBoolOr(value, "ok", false);
    outcome.cancelled = util::jsonBoolOr(value, "cancelled", false);
    outcome.error = util::jsonStringOr(value, "error", "");
    outcome.path = util::jsonStringOr(value, "path", "");
    outcome.sizeMb = util::jsonNumberOr(value, "sizeMb", 0);
    outcome.overTarget = util::jsonBoolOr(value, "overTarget", false);
    outcome.method = util::jsonStringOr(value, "method", "");
    outcome.encoder = util::jsonStringOr(value, "encoder", "");
    outcome.width = util::jsonIntOr(value, "width", 0);
    outcome.height = util::jsonIntOr(value, "height", 0);
    outcome.attempts = util::jsonIntOr(value, "attempts", 0);
    outcome.tookSec = util::jsonNumberOr(value, "tookSec", 0);
    if (value.contains("fallbacks") && value["fallbacks"].is_array()) {
      for (const json& entry : value["fallbacks"]) {
        if (entry.is_string())
          outcome.fallbacks.push_back(entry.get<std::string>());
      }
    }
  } else if (type == "encoders") {
    message.type = WorkerMessage::Type::Encoders;
    for (const json& entry : list(value, "encoders")) {
      ExportEncoderInfo encoder;
      encoder.id = util::jsonStringOr(entry, "id", "");
      encoder.label = util::jsonStringOr(entry, "label", encoder.id);
      encoder.codec = util::jsonStringOr(entry, "codec", "");
      encoder.vendor = util::jsonStringOr(entry, "vendor", "");
      encoder.hardware = util::jsonBoolOr(entry, "hardware", false);
      encoder.preferred = util::jsonBoolOr(entry, "preferred", false);
      message.encoders.push_back(std::move(encoder));
    }
  }
  return message;
}

std::string temporaryName(const std::string& jobId) { return ".shard-export-" + jobId + ".partial"; }

} // namespace shard::exporter
