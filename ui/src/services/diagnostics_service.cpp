#include "services/diagnostics_service.h"

#include "platform/environment.h"
#include "services/text.h"

namespace shard::ui::services {

DiagnosticsManager::DiagnosticsManager(DiagnosticsOptions options)
    : options_(std::move(options)), console_(joinPath(options_.userDataDir, "logs"), logs_, options_.executor),
      perf_(joinPath(options_.userDataDir, "logs"), logs_)
{
  forward_ = console_.lines.subscribe([this](const auto& lines) { consoleLines.emit(lines); });
}

void DiagnosticsManager::addSample(const contract::PerfSample& sample)
{
  perf_.add(sample);
  perfSample.emit(sample);
}

void DiagnosticsManager::flush()
{
  console_.log().flush();
  perf_.log().flush();
}

void DiagnosticsManager::save(platform::PickRequest request, std::function<void(const std::string&)> write, bool reveal,
                              Callback<std::string> done)
{
  const auto reply = [executor = options_.executor, done = std::move(done)](Result<std::string> result) {
    if (done)
      executor([done, result = std::move(result)] { done(result); });
  };
  request.kind = platform::PickRequest::Kind::SaveFile;
  if (request.folder.empty())
    request.folder = platform::desktopFolder();
  if (!options_.dialogs->post([shell = options_.shell, request = std::move(request), write = std::move(write), reveal, reply] {
        try {
          const auto path = shell->pick(request);
          if (path) {
            write(*path);
            if (reveal)
              shell->reveal(*path);
          }
          reply(Result<std::string>::success(path.value_or("")));
        } catch (const std::exception& e) {
          reply(Result<std::string>::failure(sanitizeUtf8(e.what())));
        }
      }))
    reply(Result<std::string>::success(""));
}

void DiagnosticsManager::exportConsole(Callback<std::string> done)
{
  platform::PickRequest request;
  request.title = "Export full developer console session";
  request.button = "Export log";
  request.folder = platform::documentsFolder();
  request.fileName = DevConsole::exportFileName();
  request.filters = {{"JSON Lines log", {"jsonl"}}};
  save(std::move(request), [this](const std::string& path) { console_.exportTo(path); }, false, std::move(done));
}

void DiagnosticsManager::exportBundle(Callback<std::string> done)
{
  options_.facts([this, weak = std::weak_ptr<int>(alive_), done = std::move(done)](DiagnosticsFacts facts) {
    if (!weak.lock())
      return;
    platform::PickRequest request;
    request.title = "Export diagnostics";
    request.button = "Export";
    request.fileName = diagnosticsFileName();
    request.filters = {{"ZIP archive", {"zip"}}};
    save(
        std::move(request),
        [this, facts = std::move(facts), clips = diagnosticsClips(options_.clips())](const std::string& path) mutable {
          facts.system = platform::readSystemInfo();
          const auto members = diagnosticsMembers(diagnosticsSystemInfo(facts), clips, console_.log(), perf_.log());
          std::string error;
          if (!writeFileAtomic(path, zipMembers(members, nowMs()), error))
            throw std::runtime_error("The file could not be written: " + error);
        },
        true, done);
  });
}

void DiagnosticsManager::copyPlaybackReport(const std::string&, const nlohmann::json& sample, StatusCallback done)
{
  const auto reply = [executor = options_.executor, done = std::move(done)](const Status& status) {
    if (done)
      executor([done, status] { done(status); });
  };
  if (!options_.dialogs->post([shell = options_.shell, version = options_.version, sample, reply] {
        try {
          shell->copyText(playbackReport(version, platform::readSystemInfo(), sample));
          reply(okStatus());
        } catch (const std::exception& e) {
          reply(Status::failure(sanitizeUtf8(e.what())));
        }
      }))
    reply(Status::failure("Shard is shutting down"));
}

} // namespace shard::ui::services
