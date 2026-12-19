#include "app/pages/games/game_dialog.h"

#include "app/app.h"
#include "app/pages/games/game_list.h"
#include "services/text.h"
#include "widgets/dialog.h"
#include "widgets/dom.h"

#include <RmlUi/Core/DataModelHandle.h>
#include <RmlUi/Core/Elements/ElementFormControlInput.h>

#include <algorithm>
#include <map>
#include <memory>
#include <utility>

namespace shard::ui::app {

namespace {

using Kind = GameDialogOptions::Kind;

struct Program {
  Rml::String exe, title, icon;
  bool picked = false;
};

class GameDialog final : public DialogView {
public:
  explicit GameDialog(GameDialogOptions options) : options_(std::move(options)) {}
  ~GameDialog() override { *alive_ = false; }

  std::string source() const override { return "rml/games-dialog.rml"; }
  bool canLeave() override { return !saving_; }

  void bind() override
  {
    windows_ = services().system().platform() != "linux";
    named_ = options_.kind != Kind::Exclude;
    editing_ = options_.kind == Kind::Edit;
    saveText_ = options_.kind == Kind::Add ? "Add game" : editing_ ? "Save" : "Exclude";
    example_ = windows_ ? "game.exe" : "game";

    auto data = model("game_dialog");
    if (auto s = data.RegisterStruct<Program>()) {
      s.RegisterMember("exe", &Program::exe);
      s.RegisterMember("title", &Program::title);
      s.RegisterMember("icon", &Program::icon);
      s.RegisterMember("picked", &Program::picked);
    }
    data.RegisterArray<std::vector<Program>>();
    data.Bind("programs", &programs_);
    data.Bind("none", &none_);
    data.Bind("named", &named_);
    data.Bind("editing", &editing_);
    data.Bind("example", &example_);
    data.Bind("save_text", &saveText_);
    data.Bind("error", &error_);
    data.Bind("ready", &ready_);
    data.Bind("saving", &saving_);
    data.BindEventCallback("refresh", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { load(); });
    data.BindEventCallback("pick", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) {
      if (!a.empty())
        pick(a[0].Get<Rml::String>());
    });
    data.BindEventCallback("save", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { save(); });
    data.BindEventCallback("remove", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
      finish([this](services::StatusCallback done) { options_.remove(std::move(done)); });
    });
    handle_ = data.GetModelHandle();
  }

  void mounted() override
  {
    name_ = dynamic_cast<Rml::ElementFormControlInput*>(find("#game-name"));
    executables_ = dynamic_cast<Rml::ElementFormControlInput*>(find("#game-programs"));
    if (editing_) {
      name_->SetValue(options_.game.name);
      executables_->SetValue(joinPrograms(options_.game.executables));
    }
    on(name_, "change", [this](Rml::Event&) { typed(); });
    on(executables_, "change", [this](Rml::Event&) { typed(); });
    on("#program-search", "change", [this](Rml::Event& e) {
      search_ = services::lowerText(services::trimText(e.GetParameter<Rml::String>("value", "")));
      show();
    });
    if (editing_)
      name_->SetAttribute("autofocus", "");
    typed();
    load();
  }

private:
  std::vector<std::string> executables() const { return splitPrograms(executables_->GetValue()); }
  std::string name() const { return services::trimText(name_->GetValue()); }

  void load()
  {
    services().capture().listProcesses([this, alive = alive_](const services::Result<std::vector<services::ProcessInfo>>& result) {
      if (!*alive)
        return;
      failed_ = result ? "" : result.error();
      running_ = result ? result.value() : std::vector<services::ProcessInfo>{};
      loaded_ = true;
      // Nothing can be done with the ones that are on the list already.
      std::erase_if(running_, [this](const services::ProcessInfo& process) {
        const std::vector<std::string> exe = {process.exe};
        return named_ ? !programsTakenBy(exe, options_.games, options_.game.id).empty() : contains(options_.ignored, process.exe);
      });
      running_ = services::distinctPrograms(std::move(running_));
      show();

      std::vector<std::string> names;
      for (const services::ProcessInfo& process : running_)
        if (!icons_.contains(process.exe))
          names.push_back(process.exe);
      if (!names.empty())
        services().games().appIcons(std::move(names), [this, alive](const services::Result<std::map<std::string, std::string>>& icons) {
          if (!*alive || !icons)
            return;
          for (const auto& [exe, path] : icons.value())
            icons_[exe] = path;
          show();
        });
    });
  }

  void show()
  {
    const std::vector<std::string> picked = executables();
    programs_.clear();
    for (const services::ProcessInfo& process : running_) {
      if (!search_.empty() && process.exe.find(search_) == std::string::npos && services::lowerText(process.title).find(search_) == std::string::npos)
        continue;
      const auto icon = icons_.find(process.exe);
      programs_.push_back({process.exe, process.title.empty() ? process.exe : process.title, icon == icons_.end() ? "" : icon->second,
                           contains(picked, process.exe)});
    }
    none_ = !failed_.empty() ? failed_ : !programs_.empty() ? "" : !loaded_ ? "Loading programs" : running_.empty() ? "No other programs are running." : "No programs match.";
    handle_.DirtyAllVariables();
  }

  // Adds the program to the field, or takes it out again.
  void pick(const std::string& exe)
  {
    std::vector<std::string> list = executables();
    const bool add = std::erase(list, exe) == 0;
    if (add)
      list.push_back(exe);
    if (options_.kind == Kind::Add && (name().empty() || name() == suggested_)) {
      const auto process = std::find_if(running_.begin(), running_.end(), [&](const auto& p) { return !list.empty() && p.exe == list.front(); });
      suggested_ = process == running_.end() ? "" : suggestedName(*process);
      name_->SetValue(suggested_);
    }
    executables_->SetValue(joinPrograms(list));
    // Enter goes on from there after a click. With the keyboard the next
    // program may follow.
    if (const Rml::Element* focus = runtime().context().GetFocusElement(); !focus || !focus->IsPseudoClassSet("focus-visible"))
      (named_ ? name_ : executables_)->Focus();
    typed();
  }

  void typed()
  {
    error_.clear();
    ready_ = !executables().empty() && (!named_ || !name().empty());
    show();
  }

  void save()
  {
    if (!ready_ || saving_)
      return;
    const services::UserGame game{named_ ? name() : "", executables(), options_.game.installPaths, options_.game.emulator};
    error_ = programsProblem(game.executables, windows_);
    if (error_.empty() && named_)
      if (const std::string other = programsTakenBy(game.executables, options_.games, options_.game.id); !other.empty())
        error_ = other + " already uses this program.";
    if (!error_.empty()) {
      handle_.DirtyAllVariables();
      return;
    }
    finish([this, game](services::StatusCallback done) { options_.save(game, std::move(done)); });
  }

  void finish(const std::function<void(services::StatusCallback)>& work)
  {
    setSaving(true);
    work([this, alive = alive_](const services::Status& status) {
      if (!*alive)
        return;
      setSaving(false);
      if (status) {
        close();
        return;
      }
      error_ = status.error();
      handle_.DirtyAllVariables();
    });
  }

  void setSaving(bool saving)
  {
    saving_ = saving;
    dom::flag(name_, "disabled", saving);
    dom::flag(executables_, "disabled", saving);
    handle_.DirtyAllVariables();
  }

  GameDialogOptions options_;
  bool windows_ = true;
  std::vector<services::ProcessInfo> running_;
  std::map<std::string, std::string> icons_;
  std::string search_, failed_, suggested_;
  bool loaded_ = false;

  Rml::DataModelHandle handle_;
  std::vector<Program> programs_;
  Rml::String none_, example_, saveText_, error_;
  bool named_ = true, editing_ = false, ready_ = false, saving_ = false;

  Rml::ElementFormControlInput *name_ = nullptr, *executables_ = nullptr;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace

LayerId openGameDialog(GameDialogOptions options)
{
  const char* title = options.kind == Kind::Add ? "Add a game" : options.kind == Kind::Edit ? "Edit game" : "Exclude an app";
  const char* subtitle = options.kind == Kind::Exclude ? "Shard never treats it as a game." : "";
  Rml::Element* owner = options.owner;
  return openDialog({.title = title, .subtitle = subtitle, .owner = owner, .modal = options.kind == Kind::Exclude ? "exclude-app" : "game"},
                    std::make_unique<GameDialog>(std::move(options)));
}

} // namespace shard::ui::app
