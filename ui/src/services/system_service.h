// Desktop integration behind app_services.h.
#pragma once

#include "platform/shell.h"
#include "services/app_services.h"
#include "services/worker.h"

namespace shard::ui::services {

struct SystemOptions {
  std::string version;
  Executor executor;
  Worker* desktop = nullptr;
  platform::Shell* shell = nullptr;
  std::function<void(void* nativeWindow)> windowChanged;
  std::function<void(const WindowState&)> windowStateChanged;
  std::function<void(const platform::PopupStyle&)> popupStyle;
  std::function<void(StatusCallback)> restart;
  std::function<bool()> hasTray;
};

class SystemManager final : public SystemService {
public:
  explicit SystemManager(SystemOptions options) : options_(std::move(options)) {}

  std::string version() const override { return options_.version; }
  std::string platform() const override;
  std::string locale() const override;
  std::string formatDate(double epochMs, DateStyle style) const override;
  void setMainWindow(void* nativeHandle) override;
  void setWindowState(const WindowState& state) override { options_.windowStateChanged(state); }
  void openFolder(const std::string& path, StatusCallback done) override;
  void openUrl(const std::string& url, StatusCallback done) override;
  void copyText(const std::string& text, StatusCallback done) override;
  bool vkcaptureActive() const override;
  void setPopupStyle(const platform::PopupStyle& style) override { options_.popupStyle(style); }
  bool hasTray() const override { return options_.hasTray(); }
  void quit() override { quitRequested.emit(); }
  void restartApp(StatusCallback done) override { options_.restart(std::move(done)); }

private:
  void run(std::function<void(platform::Shell&)> action, StatusCallback done);

  SystemOptions options_;
};

} // namespace shard::ui::services
