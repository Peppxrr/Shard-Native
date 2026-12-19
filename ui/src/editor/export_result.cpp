#include "editor/export_result.h"

#include "app/app.h"
#include "services/library_query.h"
#include "services/text.h"

#include "widgets/video.h"

#include "shard/util/paths.h"

#include <algorithm>
#include <utility>

namespace shard::ui::editor {

namespace {

class ExportResultDialog final : public DialogView {
public:
  ExportResultDialog(ExportResult result, std::shared_ptr<VideoSurface> picture, ExportResultActions actions)
      : result_(std::move(result)), picture_(std::move(picture)), actions_(std::move(actions))
  {
  }

  std::string source() const override { return "rml/editor-export.rml"; }

  void bind() override
  {
    path_ = result_.path;
    file_ = services::fromPath(services::toPath(result_.path).filename());
    size_ = services::formatClipSize(result_.sizeMb * 1024 * 1024);
    error_ = result_.ok ? "" : result_.error.empty() ? "The export stopped without saying why." : result_.error;
    auto data = model("export_result");
    data.Bind("ok", &result_.ok);
    data.Bind("over", &result_.overTarget);
    data.Bind("path", &path_);
    data.Bind("file", &file_);
    data.Bind("size_text", &size_);
    data.Bind("error", &error_);
    data.Bind("found", &found_);
    data.Bind("deleting", &deleting_);
    handle_ = data.GetModelHandle();
    keep(app::services().library().changed.subscribe([this] { lookUp(); }));
    lookUp();
  }

  void mounted() override
  {
    if (auto* video = dynamic_cast<VideoElement*>(find("#export-picture")))
      video->setSurface(picture_.get());
    on("#export-thumb", "click", [this](Rml::Event&) { openClip(); });
    on("#export-thumb", "dragstart", [this](Rml::Event&) {
      if (!clip_.empty())
        app::dragClipOut(runtime(), clip_);
    });
    on("#export-open", "click", [this](Rml::Event&) { openClip(); });
    on("#export-folder", "click", [this](Rml::Event&) { app::services().library().revealInFolder(clip_); });
    on("#export-delete", "click", [this](Rml::Event&) { remove(); });
    on("#export-library", "click", [this](Rml::Event&) {
      const auto go = actions_.library;
      close();
      go();
    });
  }

  void unmounted() override
  {
    *alive_ = false;
    if (auto* video = dynamic_cast<VideoElement*>(find("#export-picture")))
      video->setSurface(nullptr);
  }

private:
  // The library adds the new file on its own; until it has, the buttons that
  // need it wait.
  void lookUp()
  {
    const auto& clips = app::services().library().clips();
    // pathKey() may ask the disk, so only for files with the right name.
    const std::string wanted = util::pathKey(result_.path);
    const auto it = std::find_if(clips.begin(), clips.end(), [&](const contract::ClipRecord& c) { return services::clipFileName(c) == file_ && util::pathKey(c.path) == wanted; });
    clip_ = result_.ok && it != clips.end() ? it->id : std::string();
    found_ = !clip_.empty();
    if (handle_)
      handle_.DirtyVariable("found");
  }

  void openClip()
  {
    if (clip_.empty())
      return;
    const auto open = actions_.open;
    const std::string clip = clip_;
    close();
    open(clip);
  }

  void remove()
  {
    deleting_ = true;
    handle_.DirtyVariable("deleting");
    app::services().library().remove(clip_, [this, alive = alive_](services::Status status) {
      if (!*alive)
        return;
      if (status) {
        close();
        return;
      }
      deleting_ = false;
      error_ = status.error();
      handle_.DirtyAllVariables();
    });
  }

  ExportResult result_;
  std::shared_ptr<VideoSurface> picture_;
  ExportResultActions actions_;
  Rml::DataModelHandle handle_;
  Rml::String path_, file_, size_, error_;
  std::string clip_;
  bool found_ = false, deleting_ = false;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace

LayerId openExportResult(Rml::Element* owner, ExportResult result, std::shared_ptr<VideoSurface> picture, ExportResultActions actions)
{
  DialogOptions options;
  options.title = result.ok ? "Export complete" : "Export failed";
  options.subtitle = result.ok ? "Ready to watch or share." : "Your edit is still here. You can try exporting again.";
  options.owner = owner;
  options.modal = "export-result";
  options.width = result.ok ? 720 : 480;
  return openDialog(std::move(options), std::make_unique<ExportResultDialog>(std::move(result), std::move(picture), std::move(actions)));
}

} // namespace shard::ui::editor
