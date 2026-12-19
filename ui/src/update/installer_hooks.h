#pragma once

// What the installer expects from the application.

#include "install_location.h"

#include <filesystem>
#include <string>

namespace shard::update {

// Must be the first thing main() does, before a window, a log or another
// process. When the installer started this process only to run a hook
// (install, update, uninstall), the call does not return. It does nothing in
// a build that was not installed from a package.
void runInstallerHooks();

// Whether the installer started this process to run a hook.
bool startedForHook();
// The id that joins Shard's windows, taskbar pin and notifications. The
// library sets it from the package; this is for a start without the library.
void setApplicationId();

// Where the installer and Update.exe write their log.
std::filesystem::path installerLogFile(const std::string& appId);

// Lets "Uninstall" in the system's list of programs start `shard --uninstall`,
// which asks what to keep. For every start: installing an update puts the
// installer's own command back. Does nothing for a portable copy.
void offerUninstallChoices();
// Removes the program without another question and keeps the user's files. The
// installer ends this process on its way. False: it did not start.
bool startUninstaller(const InstallLocation& location);

// Called while Shard is uninstalled: removes what the app registered itself
// for the current user and the installer does not know about.
void removeRegistrations(const InstallLocation& location);

} // namespace shard::update
