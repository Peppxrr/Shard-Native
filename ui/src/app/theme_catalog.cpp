#include "app/theme_catalog.h"

#include "runtime/tasks.h"
#include "themes/theme_engine.h"

namespace shard::ui::app {

namespace {

using services::Status;
using shard::themes::ThemeValue;

settings::ThemeDrop toDrop(const themes::ThemeNote& note)
{
  settings::ThemeDrop drop;
  drop.where = note.file.empty() ? std::string() : note.line > 0 ? note.file + ":" + std::to_string(note.line) : note.file;
  drop.what = note.property.empty() ? note.selector : note.property + ": " + note.value;
  if (!note.property.empty() && !note.selector.empty())
    drop.what += " in " + note.selector;
  if (drop.what.empty())
    drop.what = note.file;
  drop.why = note.reason;
  return drop;
}

bool same(const ThemeValue& a, const ThemeValue& b)
{
  return a.kind == b.kind && a.stringValue == b.stringValue && a.numberValue == b.numberValue && a.boolValue == b.boolValue;
}

class EngineThemes final : public settings::ThemeCatalog {
public:
  explicit EngineThemes(themes::ThemeEngine& engine) : engine_(engine)
  {
    changed_ = engine_.changed.subscribe([this] {
      known_ = false;
      changed.emit();
    });
  }

  // Read when the page wants it: it looks into every theme.
  const std::vector<settings::ThemeEntry>& themes() const override
  {
    if (std::exchange(known_, true))
      return themes_;
    themes_.clear();
    const themes::ThemeDocument& active = engine_.active();
    for (const themes::ThemeEntry& theme : engine_.list()) {
      settings::ThemeEntry entry;
      entry.meta = theme.meta;
      entry.tokens = {theme.variables.begin(), theme.variables.end()};
      // Options and notes belong to the theme that is shown.
      if (theme.meta.id == active.meta.id) {
        entry.tokens = {engine_.variables().begin(), engine_.variables().end()};
        entry.options = active.options;
        entry.values = active.values;
        for (const themes::ThemeNote& note : engine_.notes())
          if (note.kind != themes::ThemeNote::Kind::Ignored) // nothing is missing without it
            entry.drops.push_back(toDrop(note));
      }
      themes_.push_back(std::move(entry));
    }
    return themes_;
  }

  std::string folder() const override { return engine_.folder(); }
  bool shown(const std::string& themeId) const override { return engine_.active().meta.id == themeId; }

  void reload(services::StatusCallback done) override
  {
    engine_.reload();
    answer(std::move(done), outcome());
  }

  void setOption(const std::string& themeId, const std::string& key, ThemeValue value, services::StatusCallback done) override
  {
    const themes::ThemeDocument& active = engine_.active();
    if (active.meta.id != themeId)
      return answer(std::move(done), Status::failure("This theme is not in use."));
    shard::themes::ThemeValues values = active.values;
    values[key] = value;
    const nlohmann::json json = themes::valuesToJson(values);
    // Numbers are moved into their range; anything else has to be kept as it is.
    const auto accepted = shard::themes::normalizeThemeValues({active.options.begin(), active.options.end()}, json);
    const auto found = accepted.find(key);
    if (found == accepted.end())
      return answer(std::move(done), Status::failure("This theme has no such option."));
    if (value.kind != ThemeValue::Kind::Number && !same(found->second, value))
      return answer(std::move(done), Status::failure("This theme does not accept that value."));
    engine_.setOptions(json);
    answer(std::move(done), outcome());
  }

  void resetOptions(const std::string& themeId, services::StatusCallback done) override
  {
    if (engine_.active().meta.id != themeId)
      return answer(std::move(done), Status::failure("This theme is not in use."));
    engine_.setOptions(nlohmann::json::object());
    answer(std::move(done), outcome());
  }

private:
  Status outcome() const { return engine_.error().empty() ? services::okStatus() : Status::failure(engine_.error()); }
  static void answer(services::StatusCallback done, Status status)
  {
    if (done)
      runtime::post([done = std::move(done), status = std::move(status)] { done(status); });
  }

  themes::ThemeEngine& engine_;
  mutable std::vector<settings::ThemeEntry> themes_;
  mutable bool known_ = false;
  services::Subscription changed_;
};

} // namespace

std::unique_ptr<settings::ThemeCatalog> themeCatalog(themes::ThemeEngine& engine) { return std::make_unique<EngineThemes>(engine); }

} // namespace shard::ui::app
