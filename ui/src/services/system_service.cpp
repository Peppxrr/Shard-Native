#include "services/system_service.h"

#include "platform/environment.h"
#include "services/library_query.h"
#include "services/text.h"

namespace shard::ui::services {

std::string SystemManager::platform() const
{
#ifdef _WIN32
  return "windows";
#else
  return "linux";
#endif
}

std::string SystemManager::locale() const
{
  return platform::regionName();
}

bool SystemManager::vkcaptureActive() const
{
  return platform::vkcaptureActive();
}

std::string SystemManager::formatDate(double epochMs, DateStyle style) const
{
  const int64_t now = nowMs();
  if (style == DateStyle::Relative)
    if (std::string age = relativeAge(static_cast<double>(now) - epochMs); !age.empty())
      return age;
  const auto time = platform::formatLocalTime(static_cast<int64_t>(epochMs));
  if (style == DateStyle::DateTime)
    return time.date + ", " + time.time;
  return time.year == platform::formatLocalTime(now).year ? time.monthDay : time.date;
}

void SystemManager::setMainWindow(void* nativeHandle)
{
  options_.shell->setOwner(nativeHandle);
  options_.windowChanged(nativeHandle);
}

void SystemManager::run(std::function<void(platform::Shell&)> action, StatusCallback done)
{
  const auto reply = [executor = options_.executor, done = std::move(done)](const Status& status) {
    if (done)
      executor([done, status] { done(status); });
  };
  if (!options_.desktop->post([shell = options_.shell, action = std::move(action), reply] {
        try {
          action(*shell);
          reply(okStatus());
        } catch (const std::exception& e) {
          reply(Status::failure(sanitizeUtf8(e.what())));
        }
      }))
    reply(Status::failure("Shard is shutting down"));
}

void SystemManager::openFolder(const std::string& path, StatusCallback done)
{
  run(
      [path](platform::Shell& shell) {
        std::error_code ec;
        std::filesystem::create_directories(toPath(path), ec); // clips folders appear with the first clip
        shell.openPath(path);
      },
      std::move(done));
}

void SystemManager::openUrl(const std::string& url, StatusCallback done)
{
  run([url](platform::Shell& shell) { shell.openUrl(url); }, std::move(done));
}

void SystemManager::copyText(const std::string& text, StatusCallback done)
{
  run([text](platform::Shell& shell) { shell.copyText(text); }, std::move(done));
}

} // namespace shard::ui::services
