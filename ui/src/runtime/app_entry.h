// The seam between the runtime and the app. shard_ui_app implements it; the
// runtime calls it once, before the first frame.
#pragma once

#include <string>
#include <vector>

namespace shard::ui {

class Runtime;
struct RuntimeOptions;

// Before the window exists. Fills in what only the app knows: the data folder,
// and whether the user turned hardware acceleration off. False: Shard already
// runs for this folder, has been handed `args` and shows itself; this start
// should end.
bool claimInstance(RuntimeOptions& options, const std::vector<std::string>& args);

// `shard --uninstall`: asks what happens to the user's files, deletes what they
// chose and starts the uninstaller. The program's exit code.
int uninstallApp();

// Registers style sheets and pages and loads the shell. False: the user closed
// Shard while it was asking something first.
bool registerApp(Runtime& runtime);
// Before the runtime goes away.
void releaseApp();

} // namespace shard::ui
