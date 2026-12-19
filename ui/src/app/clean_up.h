// The question before the oldest clips go, for the pages that offer it.
#pragma once

#include <functional>
#include <string>

namespace Rml {
class Element;
}

namespace shard::ui::app {

// Asks, then deletes the oldest clips until the library fits its limit again.
// `state` hears when that starts and when it has ended, with what went wrong.
// It is not called when the user says no.
void askCleanUp(Rml::Element* owner, std::function<void(bool running, const std::string& error)> state);

} // namespace shard::ui::app
