// The desktop around the app: file dialogs, file manager, recycle bin,
// clipboard and dragging files out. Functions that can fail throw
// std::runtime_error with a message for the user.
//
// Everything except drag() may block and belongs on a worker thread.
#pragma once

#include "shard/media/previews.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace shard::ui::platform {

struct FileFilter {
  std::string name;
  std::vector<std::string> extensions; // without dots; empty = all files
};

struct PickRequest {
  enum class Kind { Folder, OpenFile, SaveFile };
  Kind kind = Kind::Folder;
  std::string title;
  std::string button;   // empty: the system's word
  std::string folder;   // where to start; ignored when it does not exist
  std::string fileName; // suggestion for SaveFile
  std::vector<FileFilter> filters;
};

class Shell {
public:
  virtual ~Shell() = default;

  // Window that owns the dialogs, so they stay on top of it. UI thread.
  virtual void setOwner(void* nativeWindow) = 0;

  // Waits for the user. Nullopt: the dialog was closed.
  virtual std::optional<std::string> pick(const PickRequest& request) = 0;
  // Closes an open dialog, so that shutting down does not wait for it. Any thread.
  virtual void cancelPick() = 0;

  virtual void reveal(const std::string& path) = 0;   // selects the file in the file manager
  virtual void openPath(const std::string& path) = 0; // file or folder with its default program
  virtual void openUrl(const std::string& url) = 0;   // http(s) only
  // Recycle bin, or a permanent delete on drives that have none.
  virtual void recycle(const std::string& path) = 0;
  virtual void copyText(const std::string& text) = 0;
  virtual void copyFile(const std::string& path) = 0;

  // UI thread, mouse button down. Returns when the drag has ended; false when
  // the platform cannot start one. `image` follows the cursor.
  virtual bool drag(const std::string& path, const media::Image& image) = 0;
};

std::unique_ptr<Shell> createShell();

} // namespace shard::ui::platform
