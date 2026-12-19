// What the Settings page uses where nobody provides something else: no updates,
// and the encoders shard-export reports.
#include "app/pages/settings/sources.h"

#include "app/app.h"
#include "platform/environment.h"
#include "runtime/tasks.h"
#include "services/text.h"
#include "shard/export/protocol.h"

#include <filesystem>

namespace shard::ui::app::settings {

namespace {

class NoUpdates final : public UpdateSource {
public:
  NoUpdates() { state_.currentVersion = app::services().system().version(); }
  const contract::UpdateState& state() const override { return state_; }
  void perform(update::UpdateAction) override {}
  void dismiss() override {}

private:
  contract::UpdateState state_;
};

std::string exportWorker()
{
  namespace fs = std::filesystem;
  const fs::path program = services::toPath(platform::executablePath());
  const fs::path name = fs::path("shard-export").replace_extension(program.extension());
  // Next to this program, or where a build from source puts it.
  for (const fs::path& path : {program.parent_path() / name, program.parent_path().parent_path() / "export" / name}) {
    std::error_code error;
    if (fs::is_regular_file(path, error))
      return services::fromPath(path);
  }
  return {};
}

// Asking takes the worker up to a few seconds, and the answer stays the same
// while Shard runs.
ExportEncoders workerEncoders()
{
  struct Cache {
    runtime::Job job;
    bool asked = false;
    std::optional<std::vector<services::VideoEncoderInfo>> found;
    std::vector<services::Callback<std::vector<services::VideoEncoderInfo>>> waiting;
  };
  using Result = services::Result<std::vector<services::VideoEncoderInfo>>;
  return [cache = std::make_shared<Cache>()](auto done) {
    if (cache->found)
      return runtime::post([done = std::move(done), cache] { done(Result::success(*cache->found)); });
    cache->waiting.push_back(std::move(done));
    if (std::exchange(cache->asked, true))
      return;
    struct Answer {
      std::vector<exporter::ExportEncoderInfo> encoders;
      std::string error;
      bool ok = false;
    };
    auto answer = std::make_shared<Answer>();
    cache->job = runtime::background(
        [answer](const std::atomic<bool>&) {
          const std::string worker = exportWorker();
          if (worker.empty())
            answer->error = "The export program is missing.";
          else
            answer->ok = exporter::ExportClient::listEncoders(worker, answer->encoders, answer->error);
        },
        [answer, weak = std::weak_ptr(cache)] {
          const auto cache = weak.lock();
          if (!cache)
            return;
          cache->asked = false; // a failure is tried again next time
          if (answer->ok) {
            cache->found.emplace();
            for (const auto& e : answer->encoders)
              cache->found->push_back({e.id, e.label, e.codec, e.vendor, e.hardware});
          }
          for (const auto& callback : std::exchange(cache->waiting, {}))
            callback(cache->found ? Result::success(*cache->found) : Result::failure(answer->error));
        });
  };
}

Sources g_sources;

} // namespace

void provide(std::unique_ptr<ThemeCatalog> themes) { g_sources.themes = std::move(themes); }
void provide(std::unique_ptr<UpdateSource> updates) { g_sources.updates = std::move(updates); }
void provide(ExportEncoders encoders) { g_sources.exportEncoders = std::move(encoders); }

Sources& sources()
{
  // The services exist once a page opens, which is later than registration.
  if (!g_sources.updates)
    g_sources.updates = std::make_unique<NoUpdates>();
  return g_sources;
}

void fillSources(bool samples, const std::string& scenario)
{
  Sources fallback = samples ? sampleSources(scenario) : Sources{};
  if (!samples)
    fallback.exportEncoders = workerEncoders();
  if (!g_sources.themes)
    g_sources.themes = std::move(fallback.themes);
  if (!g_sources.updates)
    g_sources.updates = std::move(fallback.updates);
  if (!g_sources.exportEncoders)
    g_sources.exportEncoders = std::move(fallback.exportEncoders);
}

void releaseSources() { g_sources = {}; }

std::vector<ThemeEntry> builtInThemes()
{
  const auto theme = [](const char* id, const char* name, const char* description, std::map<std::string, std::string> tokens) {
    ThemeEntry entry;
    entry.meta.id = id;
    entry.meta.name = name;
    entry.meta.description = description;
    entry.meta.kind = "builtin";
    entry.tokens = std::move(tokens);
    return entry;
  };
  return {
      theme("default", "Default", "Charcoal with blue",
            {{"--bg-0", "#0f1011"}, {"--bg-1", "#151617"}, {"--bg-2", "#1c1d1f"}, {"--bg-3", "#25272a"}, {"--stroke", "#242628"},
             {"--fg", "#ecedee"}, {"--fg-3", "#8b9097"}, {"--accent", "#3a6fe8"}, {"--accent-ink", "#ffffff"}}),
      theme("oled", "OLED", "Pure black surfaces",
            {{"--bg-0", "#000000"}, {"--bg-1", "#040404"}, {"--bg-2", "#090909"}, {"--bg-3", "#101010"}, {"--stroke", "#1a1a1a"},
             {"--fg", "#f0f2f8"}, {"--fg-3", "#7a8195"}, {"--accent", "#5b9dff"}, {"--accent-ink", "#000000"}}),
      theme("midnight", "Midnight", "Deep navy with cool highlights",
            {{"--bg-0", "#050a14"}, {"--bg-1", "#0a1020"}, {"--bg-2", "#0f1930"}, {"--bg-3", "#16213f"}, {"--stroke", "#1a2640"},
             {"--fg", "#e6edff"}, {"--fg-3", "#7585ac"}, {"--accent", "#4f8cff"}, {"--accent-ink", "#060a14"}}),
  };
}

} // namespace shard::ui::app::settings
