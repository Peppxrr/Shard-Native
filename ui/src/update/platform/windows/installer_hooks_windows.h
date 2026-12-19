#pragma once

// What an uninstall needs, with its registry keys and the way it starts programs
// passed in, so that tests touch neither.

#include "login_items.h"
#include "run_program.h"
#include "update/installer_hooks.h"

#include <functional>

namespace shard::update {

using ProgramRunner = std::function<std::optional<int>(const std::filesystem::path& program,
                                                       const std::vector<std::string>& arguments,
                                                       std::chrono::milliseconds limit)>;

// `key` is the program's entry in the list. False: it belongs to another copy,
// or there is none.
bool offerUninstallChoices(const InstallLocation& location, const std::wstring& key);

void removeRegistrations(const InstallLocation& location, const LoginItemKeys& keys, const ProgramRunner& run);

} // namespace shard::update
