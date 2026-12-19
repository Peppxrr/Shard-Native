// One line per page, so that pages can be written independently. Each function
// lives in the page's own .cpp file.
#pragma once

namespace shard::ui {

class Runtime;

namespace app {

void registerCapturePage(Runtime& runtime);
void registerLibraryPage(Runtime& runtime);
void registerGamesPage(Runtime& runtime);
void registerSettingsPage(Runtime& runtime);
void registerConsolePage(Runtime& runtime);
void registerEditorPage(Runtime& runtime); // ui/src/editor

} // namespace app
} // namespace shard::ui
