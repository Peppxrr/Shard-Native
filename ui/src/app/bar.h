// <shard-bar>: the strip at the top of every page. It holds the title, tabs and
// tools, moves the window and leaves room for the window buttons.
//
//   <shard-bar>
//     <h1 class="bar-title">Games</h1>
//     <div class="bar-tabs">...</div>
//     <div class="bar-tools" data-min="420">...</div>
//   </shard-bar>
//
// Everything sits in one row while it fits. Otherwise data-rows becomes 2 (the
// tools move below) or 3 (the tabs too). `data-min` is the width in dp below
// which the tools are no longer comfortable.
#pragma once

namespace shard::ui::app {
void registerBar();
}
