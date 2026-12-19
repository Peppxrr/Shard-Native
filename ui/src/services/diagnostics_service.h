// Developer console, performance samples and the diagnostics file.
#pragma once

#include "platform/shell.h"
#include "services/dev_console.h"
#include "services/diagnostics_bundle.h"
#include "services/perf_timeline.h"

namespace shard::ui::services {

struct DiagnosticsOptions {
  std::string userDataDir;
  Executor executor;
  platform::Shell* shell = nullptr;
  Worker* dialogs = nullptr; // file dialogs and writing the files
  // Collects what only the other services know. Called on the UI thread; the
  // answer may take a moment.
  std::function<void(std::function<void(DiagnosticsFacts)>)> facts;
  std::function<const std::vector<contract::ClipRecord>&()> clips;
  std::string version;
};

class DiagnosticsManager final : public DiagnosticsService {
public:
  explicit DiagnosticsManager(DiagnosticsOptions options);

  DevConsole& console() { return console_; }
  void addSample(const contract::PerfSample& sample);
  void flush(); // waits until the logs are written

  std::vector<contract::DevConsoleLine> consoleHistory() const override { return console_.history(); }
  void clearConsole() override { console_.clear(); }
  void addConsoleLine(const contract::DevConsoleLine& line) override
  {
    console_.feed(line.level, line.text, line.stream.value_or(""), line.severity.value_or(""));
  }
  void exportConsole(Callback<std::string> done) override;
  const std::vector<contract::PerfSample>& perfTimeline() const override { return perf_.samples(); }
  void exportBundle(Callback<std::string> done) override;
  void copyPlaybackReport(const std::string& clipId, const nlohmann::json& sample, StatusCallback done) override;

private:
  void save(platform::PickRequest request, std::function<void(const std::string& path)> write, bool reveal,
            Callback<std::string> done);

  DiagnosticsOptions options_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
  Worker logs_{"logs"};
  DevConsole console_;
  PerfTimeline perf_;
  Subscription forward_;
};

} // namespace shard::ui::services
