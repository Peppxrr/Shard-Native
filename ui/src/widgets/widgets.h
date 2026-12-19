// All shared controls. docs/UI-RUNTIME.md lists them; the gallery page
// (shard --route gallery) shows every one in every state.
#pragma once

#include "widgets/bits.h"
#include "widgets/button.h"
#include "widgets/choice.h"
#include "widgets/dialog.h"
#include "widgets/field.h"
#include "widgets/menu.h"
#include "widgets/select.h"
#include "widgets/slider.h"
#include "widgets/toast.h"
#include "widgets/toggle.h"

namespace shard::ui {

// Call once, before the shell is loaded and before any other style sheet is
// added: pages may then adjust a control without fighting its style.
void registerWidgets(Runtime& runtime);

} // namespace shard::ui
