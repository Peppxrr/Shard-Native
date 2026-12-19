#include "themes/theme_engine.h"

#include "services/text.h"
#include "themes/builtin_themes.h"
#include "themes/css/color.h"
#include "themes/layout.h"

#include <algorithm>
#include <fstream>
#include <random>

namespace shard::ui::themes {

namespace fs = std::filesystem;

namespace {

constexpr size_t kMaxRemoteFiles = 64;
constexpr const char* kTrialFile = "trying";
constexpr int kTrialFrames = 3;
constexpr double kSaveDelay = 0.4; // dragging a slider changes a value many times
// For the variables of one theme in the list, and of all of them. Ordinary ones
// need less than a hundredth of it.
constexpr size_t kListedWork = 10'000'000, kListWork = 60'000'000;

const char* builtinSheet(const std::string& id)
{
  for (const BuiltinTheme& theme : kBuiltinThemes)
    if (id == theme.id)
      return theme.rcss;
  return nullptr;
}

ThemeDocument builtinDocument(const std::string& id)
{
  ThemeDocument document;
  document.meta = shard::themes::parseThemeMeta(builtinSheet(id), id, "builtin");
  return document;
}

std::map<std::string, std::string> rootAttributes(const ThemeDocument& document)
{
  std::map<std::string, std::string> attributes;
  for (const auto& [key, option] : document.options) {
    const auto value = document.values.find(key);
    if (value == document.values.end())
      continue;
    if (option.type == "boolean")
      attributes["data-theme-" + key] = value->second.boolValue ? "true" : "false";
    else if (option.type == "select")
      attributes["data-theme-" + key] = value->second.stringValue;
  }
  return attributes;
}

// For a look at a theme's variables, without preparing its files.
class SheetsOnly final : public ThemeAssets {
public:
  explicit SheetsOnly(ThemeFiles& files) : files_(files) {}
  std::string sheet(const std::string& address) override { return files_.sheet(address); }
  std::string picture(const std::string&, PictureSize) override { return "none"; }
  void icon(const std::string&, const std::string&) override {}
  std::string fontFace(const std::string&, const std::string&, const std::string&, const std::string&) override { return "Inter"; }
  std::string family(const std::vector<std::string>&) override { return "Inter"; }

private:
  ThemeFiles& files_;
};

} // namespace

ThemeEngine::ThemeEngine(Runtime& runtime, ThemeEngineOptions options) : runtime_(runtime), options_(std::move(options))
{
  if (options_.cacheDir.empty()) {
    temporary_ = true;
    std::random_device random;
    options_.cacheDir = fs::temp_directory_path() / ("shard-themes-" + std::to_string(random()) + std::to_string(random()));
  }
  std::error_code ec;
  fs::remove_all(options_.cacheDir / "stage", ec); // left behind by a crash
  if (options_.transport)
    remote_ = std::make_shared<RemoteFiles>(options_.cacheDir / "web", std::move(options_.transport), [] { return services::nowMs(); });
  if (!options_.themesDir.empty()) {
    store_ = std::make_unique<ThemeStore>(options_.themesDir, options_.appVersion);
    fs::create_directories(options_.themesDir, ec);
    watcher_ = TreeWatcher::watch(options_.themesDir, [this, alive = std::weak_ptr(alive_)] {
      shard::ui::runtime::post([this, alive] {
        if (!alive.lock())
          return;
        // Something may be copied there at any time. That is no reason to try a
        // theme again that ended the app.
        if (!safe_)
          return reload();
        listed_ = false;
        changed.emit();
      });
    });
  }
  active_ = builtinDocument("default");
  if (std::ifstream trial(options_.cacheDir / kTrialFile); trial) {
    Trial found;
    std::string sheet;
    std::getline(trial, found.theme);
    std::getline(trial, sheet);
    trial.close();
    found.theme = shard::themes::sanitizeThemeId(found.theme);
    found.customSheet = !sheet.empty();
    crashed_ = std::move(found);
    end();
  }
}

ThemeEngine::~ThemeEngine()
{
  watcher_.reset();
  if (saving_) {
    shard::ui::runtime::cancelTimer(saving_);
    saveOptions();
  }
  files_.reset();
  end();
  if (temporary_) {
    std::error_code ec;
    fs::remove_all(options_.cacheDir, ec);
  }
}

std::string ThemeEngine::folder() const
{
  std::error_code ec;
  fs::create_directories(options_.themesDir, ec);
  return services::fromPath(options_.themesDir);
}

// --- reading -----------------------------------------------------------------

ThemeDocument ThemeEngine::read(const std::string& id) const
{
  if (builtinSheet(id))
    return builtinDocument(id);
  if (store_)
    if (auto document = store_->read(id))
      return std::move(*document);
  throw std::runtime_error("The theme \"" + id + "\" is no longer installed.");
}

const std::vector<ThemeEntry>& ThemeEngine::list()
{
  if (listed_)
    return list_;
  listed_ = true;
  list_.clear();
  std::vector<ThemeDocument> documents;
  for (const BuiltinTheme& theme : kBuiltinThemes)
    documents.push_back(builtinDocument(theme.id));
  if (store_)
    for (ThemeDocument& document : store_->list())
      documents.push_back(std::move(document));
  const std::map<std::string, std::string> none;
  ThemeFiles files(store_.get(), nullptr, none, options_.cacheDir / "stage" / "list", 1);
  SheetsOnly assets(files);
  size_t left = kListWork;
  for (ThemeDocument& document : documents) {
    ThemeEntry entry;
    if (!document.meta.error)
      try {
        css::Work work(std::min(left, kListedWork));
        const size_t most = work.left();
        TranslatorInput input = sources(document, false);
        input.work = &work;
        input.variablesOnly = true;
        entry.variables = translateTheme(input, assets).variables;
        left -= most - work.left();
      } catch (const std::exception& error) {
        document.meta.error = error.what();
      }
    entry.meta = std::move(document.meta);
    list_.push_back(std::move(entry));
  }
  return list_;
}

TranslatorInput ThemeEngine::sources(const ThemeDocument& document, bool withCustomSheet) const
{
  TranslatorInput input;
  for (const char* path : {"rcss/tokens.rcss", "rcss/editor.rcss"}) {
    std::string sheet;
    runtime_.files().read(path, sheet);
    input.base += sheet;
  }
  input.attributes = rootAttributes(document);
  input.attributes["data-theme"] = document.meta.id;
  input.attributes["data-shard-theme-api"] = std::to_string(shard::themes::kThemeApiVersion);
  input.accepts = acceptsProperty;

  if (const char* builtin = builtinSheet(document.meta.id))
    input.sources.push_back({document.meta.id, "", builtin, true});
  for (const SheetFile& sheet : document.sheets)
    input.sources.push_back({sheet.path, localAddress(sheet.path), sheet.text, sheet.native});
  // Values are checked before they become CSS. After the theme's own sheets, so
  // that it can have fallbacks for them.
  if (!document.options.empty())
    input.sources.push_back({"", "", shard::themes::themeOptionCss({document.options.begin(), document.options.end()}, valuesToJson(document.values)), false});
  if (withCustomSheet && store_)
    if (const auto custom = store_->customSheet())
      input.sources.push_back({custom->path, localAddress(custom->path), store_->readText(custom->path), custom->native});
  return input;
}

Translation ThemeEngine::translate(const ThemeDocument& document, ThemeAssets& files, bool withCustomSheet) const
{
  Translation translation = translateTheme(sources(document, withCustomSheet), files);
  // present() tries again without it, which may be all it takes.
  if (!translation.complete && withCustomSheet && store_ && store_->customSheet())
    throw std::runtime_error("Together with this theme it takes too long to work out.");
  return translation;
}

std::string ThemeEngine::shell(const ThemeDocument& document, ThemeFiles& files, std::vector<ThemeNote>& notes) const
{
  const std::string path = document.folder + "/layout.rml";
  if (document.folder.empty() || !store_->exists(path))
    return {};
  try {
    std::string own;
    runtime_.files().read("rml/shell.rml", own);
    return composeShell(own, store_->readText(path), [&](const std::string& address) {
      const bool complete = address.find(':') != std::string::npos || address.starts_with("//");
      return files.picture(complete ? address : localAddress(joinThemePath(document.folder, address)), {});
    });
  } catch (const std::exception& error) {
    notes.push_back({ThemeNote::Kind::Dropped, path, 0, "", "", "", error.what()});
    return {};
  }
}

// --- surviving a theme -------------------------------------------------------

void ThemeEngine::begin(const Trial& trial)
{
  if (temporary_)
    return;
  std::error_code ec;
  fs::create_directories(options_.cacheDir, ec);
  std::string error; // without the file it is as it was before there was one
  services::writeFileAtomic(services::fromPath(options_.cacheDir / kTrialFile), trial.theme + (trial.customSheet ? "\ncustom.css\n" : "\n"), error);
}

void ThemeEngine::end()
{
  frames_.reset();
  std::error_code ec;
  fs::remove(options_.cacheDir / kTrialFile, ec);
}

// Fonts, pictures and the layout are only worked out when a frame is drawn. That
// can be much later, if the app starts without a window, and in between the PC may
// be turned off. So it is written down again when the first frame is due.
void ThemeEngine::watchFrames(Trial trial)
{
  frames_ = runtime_.onFrame([this, trial = std::move(trial), drawn = 0]() mutable {
    if (drawn == 0)
      begin(trial);
    if (drawn++ < kTrialFrames)
      return true;
    // Not here: this function is part of what goes away.
    shard::ui::runtime::post([this, alive = std::weak_ptr(alive_), frames = std::weak_ptr(frames_)] {
      if (alive.lock() && !frames.expired())
        end();
    });
    return false;
  });
}

// For a theme the app did not survive. Says why another one is shown.
bool ThemeEngine::refuse(const std::string& id)
{
  if (!crashed_)
    return false;
  const Trial trial = *std::exchange(crashed_, std::nullopt);
  std::string name = trial.theme;
  try {
    name = read(trial.theme).meta.name;
  } catch (const std::exception&) {
    // The folder's name will do.
  }
  const std::string what = trial.customSheet ? "\"" + name + "\" with your custom.css" : "\"" + name + "\"";
  error_ = "Shard closed unexpectedly while it showed the theme " + what + ".";
  // Another theme was being tried when it happened. The saved one is fine.
  if (trial.theme != id && !trial.customSheet)
    return false;
  error_ += std::string(" Default is shown ") + (trial.customSheet ? "without custom.css " : "") + "until you select \"Reload themes\" in Settings.";
  return true;
}

// --- showing -----------------------------------------------------------------

std::unique_ptr<ThemeFiles> ThemeEngine::newFiles()
{
  return std::make_unique<ThemeFiles>(store_.get(), remote_.get(), asked_, options_.cacheDir / "stage" / std::to_string(++revision_), runtime_.scale());
}

void ThemeEngine::present(const ThemeDocument& document, bool sameFiles)
{
  const auto attempt = [&](bool withCustomSheet) {
    const Trial trial{document.meta.id, withCustomSheet};
    if (!withCustomSheet && builtinSheet(trial.theme))
      return apply(document, sameFiles, false);
    begin(trial);
    try {
      apply(document, sameFiles, withCustomSheet);
    } catch (...) {
      end();
      throw;
    }
    end();
    watchFrames(trial);
  };
  std::string problem;
  if (store_ && store_->customSheet()) {
    try {
      return attempt(true);
    } catch (const std::exception& error) {
      problem = error.what();
    }
  }
  attempt(false); // throws if it was the theme after all
  if (problem.empty())
    return;
  const std::string file = store_->customSheet() ? store_->customSheet()->path : "custom.css";
  error_ = "Your " + file + " was left out: " + problem;
  notes_.push_back({ThemeNote::Kind::Dropped, file, 0, "", "", "", problem});
}

void ThemeEngine::apply(ThemeDocument document, bool sameFiles, bool withCustomSheet)
{
  // New files get a new folder, because the app remembers pictures by path.
  // Changing an option keeps it, or every thumbnail would be loaded again.
  std::unique_ptr<ThemeFiles> fresh;
  Translation translation;
  Theme theme;
  if (sameFiles && files_) {
    const auto icons = files_->icons();
    files_->forgetIcons();
    translation = translate(document, *files_, withCustomSheet);
    theme.shell = shell(document, *files_, translation.notes);
    sameFiles = files_->icons() == icons && !files_->exhausted();
  }
  if (!sameFiles || !files_) {
    fresh = newFiles();
    translation = translate(document, *fresh, withCustomSheet);
    theme.shell = shell(document, *fresh, translation.notes);
  }
  const ThemeFiles& files = fresh ? *fresh : *files_;

  theme.name = document.meta.id;
  theme.rcss = std::move(translation.rcss);
  theme.attributes = rootAttributes(document);
  theme.overlays = {files.stage()};
  theme.coloredIcons = files.coloredIcons();
  if (const auto background = css::parseColor(translation.variables["--bg-0"])) {
    const auto byte = [](double v) { return static_cast<Rml::byte>(v * 255 + 0.5); };
    theme.background = {byte(background->r), byte(background->g), byte(background->b), 255};
  }
  runtime_.setTheme(std::move(theme));
  if (fresh)
    files_ = std::move(fresh); // the old folder goes away here
  active_ = std::move(document);
  notes_ = std::move(translation.notes);
  variables_ = std::move(translation.variables);
}

bool ThemeEngine::show(const std::string& wanted, bool fallback)
{
  const std::string id = shard::themes::sanitizeThemeId(wanted);
  wanted_ = id;
  unsaved_ = false;
  error_.clear();
  safe_ = false;
  if (saving_) {
    shard::ui::runtime::cancelTimer(std::exchange(saving_, 0));
    saveOptions();
  }
  const auto asked = std::exchange(asked_, {});
  if (fallback && refuse(id)) {
    safe_ = true;
    apply(builtinDocument("default"), false, false);
    changed.emit();
    return false;
  }
  const std::string before = std::exchange(error_, "");
  try {
    present(read(id), false);
    if (error_.empty())
      error_ = before;
  } catch (const std::exception& error) {
    asked_ = asked;
    // Uses no file of the user, so nothing in there can keep the app from
    // starting.
    if (fallback)
      apply(builtinDocument("default"), false, false);
    error_ = error.what();
    changed.emit();
    return false;
  }
  download_.cancel();
  loading_ = false;
  budget_ = {};
  download();
  changed.emit();
  return true;
}

bool ThemeEngine::select(const std::string& id)
{
  unsaved_ = !show(id);
  if (!unsaved_ && options_.save)
    options_.save(active_.meta.id);
  return !unsaved_;
}

void ThemeEngine::reload()
{
  listed_ = false;
  // A theme that was broken may be fine now.
  const bool chosen = unsaved_;
  const std::string id = wanted_;
  if (chosen)
    select(id);
  else
    show(id);
}

// --- options -----------------------------------------------------------------

void ThemeEngine::setOptions(const nlohmann::json& values)
{
  if (active_.options.empty())
    return;
  ThemeDocument document = active_;
  document.values = shard::themes::normalizeThemeValues({document.options.begin(), document.options.end()}, values);
  error_.clear();
  try {
    present(document, true);
  } catch (const std::exception& error) {
    error_ = error.what();
    changed.emit();
    return;
  }
  if (saving_)
    shard::ui::runtime::cancelTimer(saving_);
  saving_ = shard::ui::runtime::after(kSaveDelay, [this] {
    saving_ = 0;
    saveOptions();
  });
  download();
  changed.emit();
}

void ThemeEngine::saveOptions()
{
  try {
    store_->saveValues(active_, valuesToJson(active_.values));
  } catch (const std::exception& error) {
    error_ = std::string("Could not save theme options: ") + error.what();
    changed.emit();
  }
}

// --- files from the web ------------------------------------------------------

void ThemeEngine::download()
{
  if (!remote_ || loading_)
    return; // the one in progress looks again when it is done
  struct File {
    std::string url;
    RemoteKind kind;
    std::string error;
    bool changed = false;
  };
  std::vector<File> wanted;
  for (const auto& [url, kind] : files_->remote())
    if (!asked_.count(url)) {
      asked_[url] = asked_.size() >= kMaxRemoteFiles ? "The theme uses too many files from the web." : "";
      if (asked_[url].empty())
        wanted.push_back({url, kind, {}, false});
    }
  if (wanted.empty())
    return;
  loading_ = true;
  struct Result {
    std::vector<File> files;
    RemoteBudget budget;
  };
  download_ = shard::ui::runtime::background<Result>(
      [remote = remote_, result = Result{wanted, budget_}](const std::atomic<bool>& cancelled) mutable {
        for (File& file : result.files) {
          try {
            if (cancelled.load(std::memory_order_relaxed))
              break;
            const auto before = remote->cached(file.url, file.kind);
            const std::string now = remote->fetch(file.url, file.kind, result.budget, cancelled);
            file.changed = !before || *before != now;
          } catch (const std::exception& error) {
            file.error = error.what();
          }
        }
        remote->trim();
        return std::move(result);
      },
      [this](Result result) {
        loading_ = false;
        budget_ = result.budget;
        bool again = false;
        for (const File& file : result.files) {
          asked_[file.url] = file.error;
          again = again || file.changed || !file.error.empty();
        }
        if (again) {
          try {
            present(ThemeDocument(active_), false);
          } catch (const std::exception& error) {
            error_ = error.what();
          }
        }
        download(); // a style sheet may lead to more, or an option was changed
        changed.emit();
      });
}

} // namespace shard::ui::themes
