// What the editor and the library's viewer do alike with a clip's media.
#pragma once

#include "editor/editor_media.h"

#include "shard/contract/rpc.h"

#include <functional>
#include <memory>

namespace shard::ui {
class PlayerElement;
class Runtime;
}

namespace shard::ui::editor {

// Media for a clip of the library, not opened yet. The sample library's clips
// are not real files; their media is drawn.
std::unique_ptr<EditorMedia> createClipMedia(Runtime& runtime, const contract::ClipRecord& clip);

// Makes the volume, mute and speed controls of `player` work on whatever
// `media` returns, which may be null. Volume and mute are remembered, once for
// every player.
void connectSound(PlayerElement& player, std::function<EditorMedia*()> media);
// The same volume for media that was just made; the speed starts at 1 again.
void applySound(PlayerElement& player, EditorMedia& media);

void copyPlaybackReport(const contract::ClipRecord& clip, const EditorMedia& media);

} // namespace shard::ui::editor
