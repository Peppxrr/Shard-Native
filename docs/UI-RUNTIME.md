# UI runtime

How to write pages for `shard`. The code is in `ui/src/runtime/`; the headers
carry the details. `--route gallery` shows every feature listed here.

## Adding a page

1. `ui/assets/rml/stats.rml`: the inside of the page, without `<rml>`, `<head>`
   or `<body>`. The router wraps it in
   `<section class="page" data-shard-page="stats">`.

   ```html
   <div data-model="stats">
     <h1>Stats</h1>
     <p>{{clips}} clips</p>
     <button data-event-click="refresh"><shard-icon name="refresh-cw"/> Refresh</button>
   </div>
   ```

2. `ui/assets/rcss/stats.rcss`: its styles. All sheets share one document, so
   start selectors with the page: `[data-shard-page="stats"] .chart`.

3. `ui/src/app/pages/stats.cpp` (picked up by CMake on its own), plus one line
   in `pages.h` and one in `app.cpp`:

   ```cpp
   class StatsPage final : public View {
   public:
     std::string source() const override { return "rml/stats.rml"; }
     void bind() override                // before the RML is parsed
     {
       auto m = model("stats");
       m.Bind("clips", &clips_);
       m.BindEventCallback("refresh", [this](Rml::DataModelHandle h, Rml::Event&, const Rml::VariantList&) {
         ++clips_;
         h.DirtyVariable("clips");
       });
     }
     void mounted() override             // elements exist
     {
       on("h1", "click", [this](Rml::Event&) { runtime().router().go("library", {{"filter", "new"}}); });
     }
   private:
     int clips_ = 0;
   };

   void registerStatsPage(Runtime& runtime)
   {
     runtime.addStyle("rcss/stats.rcss");
     runtime.router().add("stats", [] { return std::make_unique<StatsPage>(); });
   }
   ```

- A page is created when opened and destroyed when left. `router().add(id, make,
  {.keep = true})` hides it instead; then `suspended()` and `resumed()` run.
- `on()`, `model()` and `keep()` (subscriptions, jobs) end with the page.
- `data-shard-nav="stats"` on any element opens the page.
- `param("filter")` reads parameters. `--route "library?filter=new"` sets them.
- `canLeave()` returning false keeps the user on the page.
- After 3 seconds out of sight the window lets go of its graphics memory,
  pictures and glyphs. After 30 seconds in the tray it also throws the document
  away and builds the same page with the same parameters when it is shown again.
  `mayUnload()` returning false prevents that; answer false while something
  would be lost (unsaved changes, a running export).

## Threads, timers, frames

`runtime::post(fn)` runs code on the UI thread from anywhere and fits
`services::Executor`. `runtime::after`, `every`, `background` (worker thread,
cancelled with its handle) are in `runtime/tasks.h`. Nothing is drawn while
nothing changes. Changes made in events, tasks and timers are picked up;
`Runtime::onFrame` is for things that follow the clock.

## Full screen and other windows

`window()->setFullscreen(true)` covers the monitor; leaving goes back to the
normal, maximised or snapped place. While a handle of `Runtime::hideCursor()`
lives, the pointer is hidden over the window; `keepScreenOn()` keeps the
display from turning off. `<shard-player>` does all of this itself.

A second native window has its own document, pages, shortcuts, menus and
dialogs, and the same styles, theme and graphics device:

```cpp
WindowSetup setup;
setup.name = "console"; // remembers its place in console-window.json
setup.title = "Shard Developer Console";
setup.build = [](Runtime& window) {
  registerWidgets(window);
  registerConsolePage(window);
  window.loadShell("rml/console-shell.rml"); // has data-shard-slot="content"
  window.router().go("console");
};
setup.closed = [] { /* the user closed it */ };
std::string error;
Runtime* console = runtime.openWindow(setup, error); // until `closed`
```

`closeWindow()` closes it. Events, frames, tasks and timers make their window
the current one, which is how `Overlays::get()` finds the right menus. Code of
one window that calls into another needs a `Runtime::Scope` around the call;
the router does that itself. Toasts always appear in the main window.

## Trying things

```powershell
build/windows-release/ui/shard.exe --dev --user-data $env:TEMP/shard-dev
build/windows-release/ui/shard.exe --screenshot out.png --size 1600x900 --scale 1.5 --route library --state fixture.json | Out-Null
```

`--dev` reloads RML and RCSS when they are saved; F8 opens the RmlUi debugger.
Saving only RCSS keeps the page as it is, scrolled and filled in; anything else
builds it again with the same parameters. Packaged builds have neither.
Development builds read `ui/assets` from the source tree, so edits to RML, RCSS
and icons need no build. `--size` is in pixels: at `--scale 1.5`, 1600 pixels
are 1067 dp. `--software` gives the same pixels on every machine. `--state` is
JSON the pages read through `runtime().fixture()`. The program has no console,
so PowerShell only waits for it when its output is piped. RmlUi warnings go to
stderr; a clean page prints none.

Without `--user-data` a build from source keeps its data in
`build/<preset>/user-data`, and an installed copy in the user's own folder.

### The Linux side on a Windows PC

Windows draws with Direct3D 11, Linux with OpenGL 3.3 (`render/gl3`). Both do
only what `render/gpu_backend.h` asks for; what is drawn is decided once, in
`gpu_backend.cpp` and `effects.cpp`. `RuntimeOptions::opengl` picks OpenGL on
Windows too. The tests that need the graphics card, from
`build/windows-release/ui/tests`:

```powershell
render/test_renderers.exe            # every effect with every renderer, compared
render/test_renderers.exe C:/shots   # and the pictures, into an existing folder
./shard_ui_runtime_tests.exe gl      # without a window
./shard_ui_window_tests.exe gl       # small windows, takes the focus for a moment
```

The Linux window (`platform/linux/window_linux.cpp`) only calls SDL. With
`scripts/dev.ps1 -Reconfigure -Define SHARD_UI_SDL_WINDOW=ON` the app and its
window tests use it on Windows; `OFF` goes back. Five full-screen checks fail
then on a PC with a program that arranges windows (worked out from the recorded
positions, not traced): it moves the new window half a second later, also one in
full screen. `window_windows.cpp` refuses such moves
in `WM_WINDOWPOSCHANGING`, SDL does not. On Wayland no program can move the
window of another, so there is nothing to refuse.

## Room to live in

The window can be anything from a quarter tile to an ultrawide screen. Pages
adapt to the room they have, through `data-width`:

| `data-width` | dp |
|---|---|
| `narrow` | below 720 |
| `medium` | 720 to 1199 |
| `wide` | 1200 to 1999 |
| `ultrawide` | 2000 and more |

It is on `<body>` for the window, on the content area, and on every element with
a `data-size-container` attribute, measured from that element in the dp of its
own window. A move to a monitor with another scale measures all of them again.
`body[data-height="short"]` means below 560 dp. The limits are in
`runtime/size_classes.h` and nowhere else.

```css
[data-width="narrow"] .sidebar { display: none; }
```

Because `[data-width="narrow"] .x` matches any ancestor, use `body[data-width=…]`
when the window is meant. Prefer flexible layouts (`flex: 1 1 320dp` with
`flex-wrap: wrap`) to breakpoints. `@media (max-width: 600dp)` works too.

`<body>` also has `data-window-state="normal|maximized|fullscreen"`,
`data-window-active`, `data-window-frame="page|system"`,
`data-platform="windows|linux"`, `data-page`, `data-theme`.

## Title bar

`data-app-region="drag"` makes an area move the window. Buttons, inputs and
`data-shard-nav` elements inside it stay usable; mark anything else with
`data-app-region="no-drag"`. `data-window-button="minimize|maximize|close"`
makes a window button; Windows shows its snap layouts on the maximise button.

On Linux the window has the title bar of the desktop, so the page must not draw
window buttons: hide them under `body[data-window-frame="system"]`. Second
windows can have the system's title bar on Windows too.

## Controls

The shared controls are in `ui/src/widgets/` and look the way
`rcss/components.rcss` says; `--route gallery` shows each one in every state.
A control keeps its state in attributes, so RCSS can show it and a data model
can fill it. A change by the user sends `change` (parameter `value`), and
`commit` follows when the user is done (slider let go, field left).

| RML | what |
|---|---|
| `<button variant="primary" icon="save">Save</button>` | `default`, `primary`, `ghost`, `danger`, `icon` (32x32, name it with `aria-label`, which becomes the tooltip). `loading` keeps the width and shows a spinner; `disabled` and `loading` swallow clicks. `class="btn--small"` is 28dp. |
| `<div class="split"><button …/><button variant="primary" icon="chevron-down" aria-label="…"/></div>` | split button |
| `<shard-segmented data-value="seconds"><button value="30">30s</button>…</shard-segmented>` | one of a few; arrow keys move. `shard-tabs` (underlined) and `shard-choices` (cards with `<h3>` and `<p>`) work the same way. Items are any descendants with `value`, so `data-for` inside works. |
| `<shard-select data-value="order"><option value="new">Newest</option>…</shard-select>` | menu with a check mark, type to find; `placeholder`, `icon` and `disabled` on options |
| `<shard-switch data-checked="sound"/>` | |
| `<shard-slider data-value="volume" min="0" max="100" step="1"/>` | `--slider-fill` colours the filled part |
| `<shard-number min="128" max="16384" step="128" suffix="MB"/>` | arrow keys step; out of range or not a number: red border, reason below, value unchanged. `shard-duration` takes `30s`, `5m`, `1h 30m` and stores seconds. `shard-search` has a clear button. `finishFields(root)` checks all fields of a form and returns false if one is invalid. |
| `<shard-meter value="80"/>` | turns `--warn` from 75 and `--danger` from 90; `plain` keeps the accent |
| `<shard-keys keys="Ctrl+Shift+F8"/>` | key caps, also from settings strings such as `CommandOrControl+F8` |
| `<div class="notice" data-kind="warn"><shard-icon name="warning"/><span>…</span></div>` | one row, coloured icon; `.empty` for empty states, `.form-row` for a label above a field |

From C++: `valueOf`, `setValue`, `isChecked`, `setChecked` in `widgets/control.h`.

### Floating things

- `openMenu({.anchor = button, .align = Align::End}, items)` and, in a
  `contextmenu` listener, `openContextMenu(event, items)`. Items have a label,
  icon, shown shortcut, check mark, `disabled`, `danger` and an action that runs
  after the menu is gone. The `contextmenu` event is sent on right button
  release and for the Menu key and Shift+F10.
- `openDialog({.title = "Add game", .owner = root()}, std::make_unique<MyDialog>())`
  with a `DialogView` whose RML has `data-shard-slot="modal-body"` and
  `modal-footer`. `data-close` closes, Enter clicks `[data-default]`, Esc
  cancels, Tab stays inside, and the focus goes back where it was. The title
  bar stays usable for moving the window.
- `confirm({.title, .text, .confirm = "Delete", .danger = true}, answered)`:
  with `danger`, Enter means Cancel. `.alternative` adds a third answer.
- `toast("Clip saved", ToastKind::Ok, {"Show", action})`: bottom right, 3.5
  seconds, errors stay until closed, at most three.
- A `title` attribute is a tooltip after 500 ms, for keyboard focus too;
  `data-shortcut="ctrl+s"` adds the keys, `data-tooltip-side="right"` puts it
  beside (rail icons).

Theme API 1 hooks: `select-menu`, `context-menu`, `modal` with its slots,
`toast` with `data-shard-state`, `tooltip`, `button`, `icon-button`.

### Shortcuts

`shortcut("Ctrl+S", handler)` in a View works while the page is on screen and
no dialog covers it; a dialog's own shortcuts work while it is open. While a
text field has the focus, keys it uses go to it; `{.whileTyping = true}` makes
a shortcut win anyway. A focused slider, select or grid keeps its arrow keys.
Held keys repeat only with `{.repeat = true}`. Enter and Space press the focused
button when the focus ring shows.

### Images

`<shard-image src="ABSOLUTE PATH"/>` decodes JPEG, PNG, WebP and GIF off the UI
thread at about the size shown, fills its box like `object-fit: cover`
(`fit="contain"` letterboxes) and is rounded by its own `border-radius`.
`data-state` is `loading`, `ready` or `failed`. Only pages can set such paths;
network and device paths are refused, and theme files cannot reach outside the
asset folders.

### Many items

`<shard-grid mode="grid" ratio="0.5625" caption="48"/>` shows any number of
items; only the visible ones exist as elements. Give it a `GridSource` from C++
(`widgets/grid.h`): sections with a heading (the library's days, which stay at
the top while their items scroll by), `create(cell)` to build a cell and
`fill(cell, index)` to show an item in it, since cells are reused. Columns
follow the width: about 250dp up to a 1600dp wide grid, 320dp at 3200dp.
`mode="list"` is one column of `row` dp. Clicks, Shift, Ctrl, arrows, Home, End,
Page Up/Down and Ctrl+A select; `change` reports the selection, `activate` a
double click or Enter. The grid is its own scroll area, so give it the room
below the bar (`flex: 1 1 0`).

## RCSS is not CSS

`rcss/base.rcss` sets block display, border-box sizing and scrollbars. Colours
and sizes come from the variables in `rcss/tokens.rcss`.

Works: `var()` with fallbacks, flexbox with `gap`, `position: absolute/fixed`,
`z-index`, `border-radius`, `box-shadow`, `opacity`, `transform`, `transition`,
`animation` with `@keyframes`, `filter`, `backdrop-filter`, `mask-image`,
`@media`, lengths in `px dp em rem % vw vh`, `text-overflow:
ellipsis`, attribute selectors, `:hover :active :focus :focus-visible :checked
:not() :nth-child() :placeholder-shown`. Images: PNG.

| CSS | here |
|---|---|
| `display: grid` | flexbox with wrapping |
| `calc()`, `min()`, `clamp()` | `min-width`, `max-width`, flex |
| `background: linear-gradient(...)` | `decorator: linear-gradient(...)` |
| `background-image: url(x.png)` | `decorator: image(x.png cover)` |
| `border: 1px solid red` | `border: 1px red` |
| `outline` | `border`, or `box-shadow: red 0 0 0 2dp` |
| `box-shadow: 0 2px 4px red` | colour first: `box-shadow: red 0 2dp 4dp 0` |
| `rgba(0, 0, 0, 0.5)` | `#00000080` or `rgba(0, 0, 0, 128)`; a fraction silently becomes 0 |
| `border-radius: 50%` | a length, half the size |
| `currentColor` | not available; `<shard-icon>` follows `color` |
| `align-items: start` | `flex-start` |
| `@keyframes` + `animation: spin 1s` | duration first: `animation: 1s spin infinite` |
| a positioned element added later lies on top | give it a `z-index`, even 0: added under the mouse it is otherwise drawn like inline content, behind its positioned siblings |
| `<button disabled>` | RmlUi only styles it; the runtime swallows clicks on `[disabled]` and `[data-loading="true"]` |
| `1px` | fine for hairlines; everything else in `dp`, which follows the display scale. RmlUi computes a `var()` again only when the style of its element changes, so the runtime gives a window new style sheets when its scale changes |

- Text needs a font family from `ui/assets/fonts`. Other scripts and emoji fall
  back to system fonts. There is no shaping, so Arabic and Indic text does not
  join correctly.
- A background ends at the inside of the border. A transparent border shows what
  is behind the element.
- `blur`, `box-shadow`, `backdrop-filter` and masks need extra render targets the
  size of the window. Use them for overlays, not for every card.
- Text directly inside a flex container is not drawn. Put it in a `<span>`.
- An element with `data-for` should have no other `data-` binding; put those on
  the element inside it. Otherwise RmlUi reads entries that are already gone
  when the list gets shorter, and warns about it.
- An image has no `aspect-ratio`. Set its height from code (`app/clip_grid.h`).
- Flex items need `min-width: 0` (or `min-height: 0`) before they shrink below
  their content.
- Two shorthands with `var()` that set the same longhands, such as
  `border: 1px var(--a)` in one rule and `border-color: var(--b)` in another,
  are expanded in no particular order, whatever their specificity. Write
  `border-width: 1px; border-color: var(--a)` so that the later rule replaces
  the same shorthand, or set a longhand (`border-bottom-color`).
- A click goes to the nearest element that can take the focus, and RmlUi
  focuses whatever is clicked. Parts of controls therefore have `focus: none`;
  never give it to an element that has its own click handler.
- Enter and Space click the focused element if its `tab-index` is `auto`.
- Data bindings only work in RML that was parsed; elements made from C++ get no
  data views, so controls build their parts from C++ and report through events.
- Every layout change lays out the whole document. Moving an absolutely
  placed element with a set size (`top`, `left`) does not; the grid relies on
  that.
- Text inputs have no undo.
