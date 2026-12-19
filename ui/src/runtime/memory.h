// Giving memory back to the system.
#pragma once

namespace shard::ui {

// After much was freed: the allocator keeps freed pages for later, and pages
// nobody will touch for a while count as used. For a window that went to the
// tray; what is needed again comes back from the standby list.
void returnFreeMemory();

} // namespace shard::ui
