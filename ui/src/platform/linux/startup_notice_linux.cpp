#include "platform/startup_notice.h"

namespace shard::ui::platform {

struct StartupNotice::Impl {};

StartupNotice::StartupNotice() = default;
StartupNotice::~StartupNotice() = default;
void StartupNotice::show(const std::string&) {}
void StartupNotice::setText(const std::string&) {}
void StartupNotice::pump() {}

} // namespace shard::ui::platform
