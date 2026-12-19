// The dialog after an export: the new file to drag into another program, and
// what else can be done with it, or why there is none.
#pragma once

#include "editor/editor_media.h"
#include "render/video_surface.h"
#include "widgets/dialog.h"

#include <functional>
#include <memory>
#include <string>

namespace shard::ui::editor {

struct ExportResultActions {
  std::function<void(const std::string& clipId)> open; // show it in the library
  std::function<void()> library;                       // back to the library
};

// `picture` is shown as the thumbnail and may be filled later.
LayerId openExportResult(Rml::Element* owner, ExportResult result, std::shared_ptr<VideoSurface> picture, ExportResultActions actions);

} // namespace shard::ui::editor
