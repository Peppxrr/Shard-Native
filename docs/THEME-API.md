# Theme API reference

What themes can rely on. [THEMES.md](THEMES.md) explains how to make one.

- **Theme API 1** is the set of hooks (`data-shard-*`), tokens (`--bg-0` and so on), icon names and classes below. It came with the Electron version of Shard, and everything here means the same in this app. CSS themes are written against it.
- **Theme API 2** adds style sheets in RCSS, which are used as they are, and [layouts](#layout). The hooks and tokens are those of API 1, so `data-shard-theme-api` is still `1`.

Entries are only added. Removing one or changing its meaning needs a new version and advice on how to move. Selectors that are not listed here are internal and may change with every release. Nothing here promises how deep elements are nested, their order or their tag names.

## Root attributes

They are on `<body>`. CSS themes can write `html`, `:root` or `body`, which are all the same element here.

| Selector | Meaning |
| --- | --- |
| `body[data-shard-theme-api="1"]` | Version of the hooks |
| `body[data-theme="<id>"]` | The theme that is shown, which is Default if the selected one is broken |
| `body[data-theme-<option>="<value>"]` | Value of a boolean or select option |
| `body[data-page="<page>"]` | The page that is shown, for what floats above it: see [menus and dialogs](#menus-and-dialogs) |

## Pages

`[data-shard-page="capture"]`, `library`, `games`, `settings`, `editor`, and `console` identify their page containers. The shared frame is outside of them.

- Capture: `data-shard-state="idle|capturing|recording"`, `data-saving="true|false"`.
- Settings: `data-shard-section="appearance|capture|video|export|audio|hotkeys|storage|app"`.
- Editor: `data-playing="true|false"`.

## Components

Use `[data-shard-component="<value>"]` with these values:

| Value | State / behavior |
| --- | --- |
| `app` | Application shell |
| `navigation` | Main navigation; items have `data-shard-nav="capture|library|games|settings"` and active `aria-current="page"` |
| `card` | Shared panel; optional `data-shard-span="full"` spans the Settings section grid |
| `utility-rail` | Secondary information grouped with dividers and quiet, unbordered panels; Capture summary and Games options |
| `button` | `data-variant="default|primary|ghost|soft|danger"`, `data-loading="true|false"`, native `:disabled` |
| `icon-button` | Native disabled state, `aria-pressed` where applicable |
| `toggle` | `data-checked="true|false"`; nested checkbox carries disabled state |
| `select` | Button with `aria-expanded="true|false"`, native disabled state |
| `select-menu` | Dropdown listbox; options use `aria-selected` |
| `context-menu` | Player/editor context menu |
| `modal` | Dialog overlay; `data-shard-modal="clip-viewer"` identifies the clip preview dialog; `data-shard-modal="editor"` identifies the full-screen editor workspace; `data-shard-modal="export-result"` identifies the finished export dialog |
| `toast` | `data-shard-state="info|ok|error"` |
| `empty` | Empty-state content |
| `theme-picker` | Theme selection/options area |
| `capture-hero` | Capture status panel |
| `capture-button` | Save-clip button; `data-shard-state="ready|saving"` |
| `record-button` | `data-shard-state="idle|recording"` |
| `clip` | `data-favorite="true|false"`, `data-source="clip|recording|edited"` |
| `library-filters` | Library tab group; child filter buttons expose `data-source="all|clip|recording|edited|favorites"` and `aria-pressed`. Favorites includes protected clips from every source. |
| `clip-viewer` | Video and details layout inside the preview dialog; `data-source="clip|recording|edited"` |
| `game` | Running entry: `data-running="true|false"`; excluded entry: `data-excluded="true"`. Its `game-icon` slot shows the game's own artwork (`data-shard-state="image"`: the executable icon on Windows, Steam's library icon, the icon a running game set on its window on Windows, or on Linux the matching desktop entry's icon) or the generic glyph (`data-shard-state="fallback"`). |
| `duration-control` | Settings duration text input that accepts lengths such as `30s`, `5m`, `1h 30m` or `1:30` and redisplays them compactly (`5m`, `1m 30s`); `data-unit="sec|min"` (`min` from one minute up), `data-shard-state="invalid"` after unparseable input until the next edit. Uses the existing number-input surface, control sizing, spacing and focus tokens, plus `--danger` for the invalid border. |
| `audio-source` | One recording audio track row in Settings › Audio: `data-kind="output|input|process"`, `data-shard-state="on|off"` (off rows are dimmed). Its `.audio-source__kind` tile shows the app's own icon on App audio rows when one is found (`data-shard-state="image|fallback"`). Rows sit inside the `audio-source-list` slot and use existing select, slider, toggle and divider surfaces. |
| `clip-sound` | Clip saved sound body (sound file and volume rows); `data-shard-state="on|off"` follows the `clip-sound-toggle` switch in its card header. |
| `player` | `data-playing`, `data-fullscreen`, `data-controls-visible`, each `"true|false"`; `data-shard-state="loading|ready|error"` |
| `clip-rename` | `data-shard-state="editing|saving"`; the text field that takes the place of a clip's name on a card, in the list and in the viewer. It is only there while a name is edited. |
| `medal-import` | `data-shard-state="idle|importing|complete"`; folder selection and import results |
| `developer-console` | `data-shard-state="loading|ready|error"`, `data-stream-state="live|paused"`, `data-action-state="idle|clearing|copying|exporting"`; diagnostic log viewer |
| `timeline` | Editor timeline; `data-audio="linked|separate|none"` (whether audio shares video clip ranges or owns per-track clips; editing groups still move together in separate mode) and `data-audio-view="collapsed|expanded"` (absent without audio). Collapsed (the default) shows the mix of all tracks in the video clips, expanded one row per audio track. Collapsing never moves or relinks clips. |
| `timeline-segment` | A video clip on the timeline: `data-selected="true|false"`, `data-linked-selected="true|false"` for other members of the selected editing group. Its `.timeline-segment__handle` edges trim it; dragging its body moves the linked group with offsets preserved. Video edge trims also crop associated audio reversibly, including separated rows; Alt trims only video, moves only this clip, and bypasses snapping. |
| `audio-clip` | A clip on a separated audio row: `data-selected="true|false"`, `data-linked-selected="true|false"`; inherits `--track-color` and uses the same edge handles as `timeline-segment`. Separate rows retain editing groups; Audio trims never trim video. Alt allows individual moves/splits. |
| `audio-track` | Separated audio row: `data-selected`, `data-muted`, `data-included`, each `"true"` or `"false"`; sets `--track-color` to its `--waveform-N` palette entry |
| `mixer-track` | Editor inspector audio stream: `data-muted`, `data-included`, each `"true"` or `"false"`; sets `--track-color` like `audio-track` |

Some specialized buttons use a specific component value such as `capture-button` in place of `button`; `.btn` continues to match every shared button. Use native/ARIA state selectors for hover, focus, selection, and disabled controls rather than inferring those states from colors.

### Menus and dialogs

Dropdowns, context menus, dialogs, tooltips and toasts are in a layer above all pages. Shard decides where they are and when they close; no `overflow`, `filter`, `transform` or `opacity` of a page has an effect on them. Style their surfaces, fonts, borders and options.

They are not inside of their page, so a rule for the menus or dialogs of one page names the page on `<body>`:

```css
body[data-page="settings"] [data-shard-component="select-menu"] { background-color: var(--bg-3); }
```

In CSS themes `[data-shard-page="settings"] [data-shard-component="select-menu"]` means the same, and variables set on a page reach its menus and dialogs.

A menu closes after a click outside of it, with Escape, and when the button it belongs to is scrolled out of view.

### Cards

`theme-picker` is the layout wrapper around several cards, including the gaps between them. To decorate individual panels without a rectangular background showing behind rounded corners, scope a background to `[data-shard-component="theme-picker"] [data-shard-component="card"]`. Navigation containers likewise have their own surface.

## Slots

`[data-shard-slot="<value>"]` identifies a region inside a component:

- Shell: `sidebar` (everything left of the page, with a background of its own), `titlebar` (the bar at the top of a page), `titlebar-drag` (the empty area of the sidebar, which moves the window), `content`, `statusbar` (below the navigation), `status-game-icon` (the captured game's artwork in the statusbar capture chip, replacing its glyph when available), `status-tools`, `window-controls` (minimize/maximize/close; a fixed overlay at the top right of the window, above pages, dialogs, and the editor, `--titlebar-h` tall).
- Cards: `card-header`, `card-body`.
- Settings: `settings-navigation`, `settings-content`, `settings-search` (search input in the title bar), `settings-search-results` (scrollable matching destinations in a top-layer popup), `settings-section-layout` (responsive arrangement of independent panels), `storage-import` (Import section in Storage), `audio-source-list` (bordered list of `audio-source` rows in Audio), `clip-sound-toggle` (the on/off switch in the Clip saved sound card header).
- Appearance: `theme-search` (custom-theme filter), `custom-theme-list` (scrollable list showing up to five entries at a time).
- Capture: `capture-primary` (compact status and clip controls), `capture-actions`, `capture-summary` (supporting hotkey, encoding, and storage panels), `capture-recent` (clip grid without an enclosing card). On Linux, `data-shard-component="capture-method-notice"` appears inside `capture-primary` below the actions while a game is recorded through the desktop screencast instead of game capture (`data-shard-state` carries the core's reason, e.g. `vkcapture_not_enabled`); it uses the editor notice surface and the `--warn` token for its icon. On Windows, `data-shard-component="hotkeys-elevated-notice"` appears in the same place (and at the top of Settings › Hotkeys) while the primary game runs as administrator and no elevated core covers hotkeys; it uses the same notice surface and `--warn` icon.
- Storage: `data-shard-component="storage-summary"` in Capture and Storage settings shows clip usage against the cleanup limit and bytes kept separately (`storage-usage`) above the meter. `data-shard-state="loading|within-target|disabled|cleaning|recent|minimum|needs-review|busy"` identifies cleanup state. The summary and statusbar meters continuously blend from `--accent` toward `--warn` as usage rises to 75%, then toward `--danger` at 90% or above. `storage-notice` explains an over-limit state or previews unsaved cleanup settings; in `needs-review` it contains a danger **Clean up now** button that opens a confirmation dialog. `storage-cleanup-toggle` is the on/off switch in the Automatic cleanup card header. These use the existing meter, button, toggle, spacing, foreground, background, border, and radius tokens.
- Library: `library-header`, `library-heading`, `library-header-actions`, `library-summary`, `library-navigation`, `library-source-filter`, `library-filter-count`, `toolbar`, `library-search`, `library-results`, `clip-grid`.
- Clip cards: `clip-thumbnail`, `clip-image`, `clip-placeholder`, `clip-play`, `clip-source`, `clip-duration`, `clip-details`, `clip-heading`, `clip-title`, `clip-filename`, `clip-date`, `clip-size`, `clip-actions`, `clip-delete-confirmation`, `clip-error`.
- Dialogs: `modal-panel`, `modal-header`, `modal-heading`, `modal-title`, `modal-subtitle`, `modal-body`, `modal-footer`.
- Clip viewer: `viewer-media`, `viewer-details`, `viewer-heading`, `viewer-metadata`, `viewer-date`, `viewer-duration`, `viewer-size`, `viewer-resolution`, `viewer-framerate`, `viewer-actions`, `viewer-file`, `viewer-filename`, `viewer-error`.
- Games, editor, and timeline: `toolbar`, `games-status` (compact detection status), `games-workspace` (game list beside supporting options on wide windows), `games-options` (secondary recording and detection settings), `game-icon` (artwork tile in each `game` entry), `editor-rename`, `timeline-audio-mix` (the collapsed mixed-waveform band inside each video clip), `timeline-audio-only` (collapsed separated audio playing over empty video time: a dashed "Audio only" block holding its own `timeline-audio-mix` band), `timeline-snap-guide` (the line drawn where a dragged clip edge snapped), `timeline-export-range` (the bar under the ruler marking occupied video/included-audio bounds; only empty outer time is trimmed during export).
- Editor layout: the header (`toolbar`) is the titlebar while the editor is open; its export button becomes **Cancel export** while encoding. `editor-body` arranges `editor-stage` (the player) beside `editor-inspector`, with the timeline below a `timeline-resize` separator; `editor-body` exposes `data-timeline-size="auto|custom"` and `--editor-timeline-h` once the user resizes. Inspector panels: `editor-output` (output length, resolution, frame rate), `editor-selection`, `editor-mixer` (one `mixer-track` component per audio stream with `data-muted` and `data-included`), and `editor-shortcuts`. A finished export opens `editor-export` (`data-shard-state="complete|error"`) inside the `export-result` modal. On wide windows this is a rectangular dialog with the thumbnail beside the file details and actions; narrow windows stack these regions. `export-thumbnail` is a clickable video thumbnail that drags the exported file into other apps; `export-file`, `export-actions`, and `export-error` identify file details, actions, and errors. **Open clip** returns to the library and opens the export in the clip viewer; **Library** uses the editor's back action. Show in folder and delete remain available. Failures retain the edit and show the error, Library, and close actions. The dialog uses shared modal, surface, accent, danger, text, border, radius, and media tokens.
- Player: `player-stage`, `player-video`, `player-feedback`, `player-loading`, `player-status`, `player-controls`, `player-seek`, `player-transport`, `player-time`, `player-volume`, `player-speed`, `player-error`. In the editor stage the player uses a single-row transport, so `player-seek` sits inside `player-transport` between the time and volume. While the editor playhead is in empty timeline time, `player-video` has `data-blank="true"` and renders black. The editor player clock and seek bar use elapsed export time, starting at the beginning of the export-range bar on the ruler; ruler positions stay in freeform timeline time. The `player-time` tooltip gives the corresponding timeline position. During an editor export the playhead, `player-seek`, and picture follow the encoder silently, and `player-status` shows the phase and percentage.
- Renaming: `rename-form` (on the `clip-rename` component), `rename-input` (also the field in the editor's bar), `rename-error`.
- Medal import: `import-description`, `import-options`, `import-progress`, `import-result`, `import-error`, `import-actions`.
- Developer console: `console-shell`, `console-header`, `console-identity`, `console-heading`, `console-live-state`, `console-controls`, `console-filters`, `console-search`, `console-actions`, `console-workspace`, `console-overflow`, `console-feedback`, `console-results`, `console-list`, `console-empty`, `console-row`, `console-time`, `console-source`, `console-severity`, `console-message`, `console-footer`, `console-counts`, `console-paging`, `console-keyboard-help`.
- Frame pacing: `data-shard-component="perf-hint"` on the Capture page is an inline yellow dropped-frame indicator after the capture metadata, with details in its native tooltip. It appears while recording drops frames, with `data-shard-state="gpu_starved|render_stall|encoder_overloaded"`. Clip cards show `clip-lag` (same `data-shard-state` values) when the capture lost frames; the editor's video track draws one `timeline-lag` region per lossy span, also with the cause as `data-shard-state`. These use the `--warn`/`--warn-soft` tokens. Settings → App has `data-shard-component="recording-priority"` with `data-shard-state="loading|unsupported|busy|off|active|inactive"` (`active` only when the core is elevated and libobs applied GPU priority; `inactive` when enabled but not in effect) and slots `priority-warning` (inline GPU-load tradeoff note within the description), `priority-status` (approval wait or active confirmation), `priority-message` (error, or why an enabled Recording priority is not in effect), `priority-hags` (shown on or off when hardware-accelerated GPU scheduling means Recording priority cannot raise GPU priority further), plus `diagnostics-export` for the Export diagnostics row. Recording performance uses the shared settings spacing, separator, and text tokens.

Slots are intentionally reusable; scope a toolbar to its page/component. Modal placement is controlled by Shard, so do not assume all dialogs descend from a particular page.

The clip viewer's outer overlay uses `[data-shard-component="modal"][data-shard-modal="clip-viewer"]`; its video/details layout uses `[data-shard-component="clip-viewer"]`. Use the former for dialog placement, panel, and header styling, and the latter for media, metadata, and actions. Its compact header places `modal-title` and `modal-subtitle` inline inside `modal-heading`, truncating long titles while keeping the source label visible. The full backdrop above the panel dismisses the viewer; titlebar dragging is suspended while it is open, and window controls remain available. The same viewer opens from Library and Capture. Clip cards keep `.clip`, `.clip__thumb`, and `.clip__meta`, but the thumbnail and title are now keyboard-accessible buttons; reset button-specific styling through the corresponding slots if needed.

Medal import is embedded in Settings → Storage under `storage-import`, with its existing `medal-import` component and description/options/progress/result/error slots. The former `medal-import` modal and `import-actions` slot are no longer rendered. `library-results` wraps the grid or empty state; the active tab label is shown only in the library navigation. Rename and import controls use the shared button/input tokens. Playback speed uses the existing select and select-menu components inside `player-speed`; its value affects preview playback only.

The developer-console root exposes `data-shard-state="loading|ready|error"` for history loading, `data-stream-state="live|paused"` for the live feed, and `data-action-state="idle|clearing|copying|exporting"` for the current asynchronous action. The `console-actions` slot also exposes that action state as `data-shard-state`. Console rows expose `data-severity="debug|info|warn|error"` and `data-source="core|core.stdout|core.stderr|app|rpc|event|updates"`. Source identifies where a line came from; severity describes its content. In particular, `core.stderr` is not itself an error or warning. Use status tokens for severity emphasis and preserve selectable log text. The live view retains bounded history; its overflow notice is independent of the full-session export.

Fullscreen player controls animate out of view after inactivity. Style their colors and surfaces through the slots/tokens, while preserving Shard's visibility, transforms, focus behavior, and media geometry. Keyboard-focused controls remain visible. Loading, errors, and optional metadata slots are rendered only when relevant.

### Parts of the timeline

The timeline is drawn as one element. The hooks below still match, descendant selectors and `data-*` states included, and their colors, borders, corners and opacity are applied to the drawn parts:

| Hook | `background-color` | `border` | `color` |
| --- | --- | --- | --- |
| `timeline-segment` | Behind the pictures, until they are loaded | Outline | No effect |
| `audio-clip` | Replaces the tint of the waveform color | Outline | Waveform |
| `timeline-audio-mix` | Band over the lower part of the video clip | Outline of the band | Waveform |
| `audio-track` | Row behind the clips | Line between the rows | No effect; set `--track-color` |
| `timeline-audio-only` | Block | Outline | Label |
| `timeline-export-range`, `timeline-lag` | Bar | Outline | No effect |
| `timeline-snap-guide` | No effect | `border-left` is the line | No effect |

`border-radius` works on all of them except the guide, and `opacity` on all. Borders are always solid and lie inside the part. The outlines of clips with `data-linked-selected="true"` are drawn at 70 % strength. Where the outline of a clip is transparent it shows the color of the row, which keeps neighboring clips apart.

Nothing else has an effect on these hooks: size, position, spacing, `display`, gradients and images, shadows, filters, transforms, `:hover` and pseudo-elements. Trim handles and the playhead have no element; use `--timeline-handle` and `--timeline-playhead`.

## Design tokens

Define tokens on `:root`. Values inherit unless explicitly overridden by a component. The table is exhaustive for supported base tokens; variables beginning `--_` are private. Generated `--theme-*` variables belong to your manifest.

| Family | Supported names |
| --- | --- |
| Surfaces | `--bg-0`, `--bg-1`, `--bg-2`, `--bg-3`, `--bg-4` |
| Borders | `--stroke`, `--stroke-2`, `--stroke-3` |
| Text | `--fg`, `--fg-2`, `--fg-3`, `--fg-4` |
| Accent | `--accent`, `--accent-2`, `--accent-ink`, `--accent-soft`, `--accent-softer`, `--accent-grad`, `--accent-grad-soft` |
| Status | `--rec`, `--rec-soft`, `--ok`, `--ok-soft`, `--warn`, `--warn-soft`, `--danger`, `--danger-soft` |
| Radii | `--r-xs`, `--r-sm`, `--r-md`, `--r-lg`, `--r-xl`, `--r-pill` |
| Spacing | `--sp-1`, `--sp-2`, `--sp-3`, `--sp-4`, `--sp-5`, `--sp-6`, `--sp-8`, `--sp-10` |
| Fonts | `--font-ui`, `--font-mono`; legacy aliases `--font`, `--mono` |
| Font sizes | `--fs-10`, `--fs-11`, `--fs-12`, `--fs-13`, `--fs-14`, `--fs-15`, `--fs-17`, `--fs-20`, `--fs-26` |
| Controls | `--control-height`, `--control-radius`, `--focus` |
| Layout | `--page-width`, `--page-gutter`, `--page-padding-block`, `--settings-content-width`, `--titlebar-h` (titlebar and editor header height); `--window-controls-w` is the reserved window-button width (read-only, `0px` without custom window controls) |
| Elevation | `--shadow-1`, `--shadow-2`, `--shadow-3` |
| Transitions | `--t`, `--t-fast` (duration plus timing function) |
| Overlays | `--overlay-bg`, `--media-badge-bg`, `--media-badge-fg` |
| Player | `--player-bg`, `--player-controls-bg`, `--player-overlay-bg`, `--player-overlay-fg` |
| Timeline | `--timeline-bg`, `--timeline-label-bg`, `--timeline-ruler-bg`, `--timeline-track-bg` (clip body base), `--timeline-cut` (empty track time, which exports as black video / silence), `--timeline-selection`, `--timeline-handle`, `--timeline-playhead`, `--timeline-snap` (snap guide) |
| Waveform | `--waveform` (linked mix), `--waveform-1` … `--waveform-6` (per-track palette when audio is separated, cycling by audio stream), `--waveform-muted`; canvas colors repaint on theme/option changes |
| Icons | `--icon-<name>`; see below |

`--bg-0` is the deepest background and higher numbers are raised surfaces. `--fg` is primary text, with decreasing emphasis through `--fg-4`. `--accent-ink` is text on solid accent buttons. `--accent-grad` and `--accent-grad-soft` accept CSS background images. Token changes do not alter video pixels; the actual video canvas stays black outside the image. Fixed media-coordinate geometry and some internal decoration intentionally are not tokenized.

`--player-overlay-bg` accepts a CSS background, including a gradient, for fullscreen controls. `--player-overlay-fg` controls their foreground and derives from `--media-badge-fg` by default. Keep both readable over light and dark video frames. Media thumbnails, loading indicators, and playback feedback use the existing media badge tokens.

Some tokens only matter to CSS themes, because the app's own sheets do not need them. They work in your rules, and a CSS theme that sets one of these gets its old effect: `--accent-grad` fills primary buttons, switches and progress bars, `--shadow-2` is the shadow of menus and toasts, `--shadow-3` the one of dialogs, `--player-controls-bg` the background of the player's controls, `--player-overlay-bg` the one they have in full screen. `--shadow-1`, `--accent-grad-soft`, `--page-width`, `--settings-content-width`, `--t` and `--t-fast` have no effect by themselves.

`--focus` is the color of the focus ring. CSS themes may still set it to a shadow; its color is used.

## Layout

A file named `layout.rml` in a theme's folder arranges the parts of the window. The parts are the app's own and keep working; the theme decides where they are and what surrounds them.

```html
<layout>
  <div class="top">
    <part name="brand"/>
    <part name="navigation"/>
  </div>
  <part name="content"/>
  <part name="statusbar"/>
  <part name="window-controls"/>
</layout>
```

| Part | What it is | Its element | |
| --- | --- | --- | --- |
| `navigation` | The buttons of the four pages | `.nav` | Required |
| `content` | The page | `[data-shard-slot="content"]` | Required |
| `window-controls` | Minimize, maximize and close, at the top right above everything else | `.window-controls` | Required |
| `brand` | Icon and name | `.brand` | Can be left out |
| `statusbar` | Current game, Save clip, Record, storage and the button that folds the sidebar | `[data-shard-slot="statusbar"]` | Can be left out |

In small windows the parts switch to the form they have in a narrow sidebar: `#app[data-sidebar="rail"]` instead of `"full"`.

Every part can be there once. Around and between them a layout can have:

- `<div>`, `<span>`, `<p>`, `<h1>`, `<h2>` and `<h3>`, with text
- `<img src="assets/picture.png"/>`, a picture of the theme
- `<shard-icon name="film"/>`, one of the app's icons (a file name from `ui/assets/icons`)
- the attributes `class`, and `data-app-region="drag"` for an area that moves the window

Nothing else is allowed: no events, no data of the app and no styles in the file. Give the elements a `class` and style them in the theme's sheet. The root of the window is `#app`, a flex container with the sidebar and the page side by side; a layout replaces all of its contents, so its sheet has to say how the new contents are arranged:

```css
#app { flex-direction: column; }
.top { display: flex; flex: 0 0 auto; align-items: center; height: var(--titlebar-h); background-color: var(--bg-1); }
.top .brand { width: 160dp; }
.top .nav { flex-direction: row; }
.top .nav__item { width: auto; }
[data-shard-slot="content"] { flex: 1 1 0; min-height: 0; }
```

If there is a mistake in the file, the theme is shown with the normal layout, and Appearance says what is wrong. The editor covers the whole window and hides the normal sidebar; a layout can do the same with `body[data-page="editor"] .top { display: none; }`.

In CSS themes the place and size of these parts cannot be changed from the style sheet.

## RCSS sheets

A `.rcss` sheet is used as it is, after `url()` was replaced by the files of the theme. [UI-RUNTIME.md](UI-RUNTIME.md#rcss-is-not-css) lists the differences between RCSS and CSS. In addition:

- **Write variables into single properties, not into shorthands.** If two rules for the same element use `var()` in shorthands that overlap, RmlUi applies them in any order and ignores which rule is more specific. `border-color: var(--accent)` in a theme can lose against `border: 1px var(--stroke)` in the app. Set each side instead:

  ```css
  [data-shard-component="clip"] {
    border-top-color: var(--accent); border-right-color: var(--accent);
    border-bottom-color: var(--accent); border-left-color: var(--accent);
  }
  ```

  The same goes for `border`, `border-width`, `border-radius`, `padding`, `margin`, `background`, `font`, `flex`, `gap` and `overflow`. Shorthands without variables are safe. Appearance lists the places in a theme where this can happen. CSS themes do not need it, because converting them splits the shorthands.
- Tokens, options and icons are set on `body`, not `:root`.
- `@import "file.rcss"` and `@font-face` work, although RCSS itself does not have them.
- There is no `!important`. Make the selector more specific.

## Icons

`[data-icon="<name>"]` selects a decorative SVG. An image override uses `--icon-<name>: url(...)`. Supported names:

`aperture`, `scissor`, `play`, `pause`, `stop`, `record`, `scissors`, `settings`, `gear`, `export`, `folder`, `folder-open`, `trash`, `star`, `star2`, `droplet`, `x`, `search`, `filter`, `sliders`, `screen`, `monitor`, `chevron`, `chevron-down`, `check`, `plus`, `capture`, `video`, `bell`, `link`, `power`, `refresh`, `volume`, `speaker`, `volume-off`, `maximize`, `minimize`, `maximize-window`, `restore`, `zoom-in`, `zoom-out`, `fit`, `crosshair`, `target`, `back`, `terminal`, `save`, `film`, `mic`, `disc`, `hard-drive`, `auto`, `bell-off`, `edit`, `clock`, `undo`, `redo`, `key`, `box`, `games`, `gamepad`, `paintbrush`, `overlay`, `question`.

`film` also sets `library`, the icon of that page in the navigation, and `play` and `pause` also set `play-filled` and `pause-filled`, which are drawn over pictures. These three can be set on their own as well.

This app does not use `fit`, `back`, `bell-off`, `clock` and `overlay`. Setting them is harmless and gives a note in CSS themes.

## Legacy class contract

These classes remain supported alongside the semantic hooks:

```text
.app .app__bar .app__main .app__status
.nav .nav__item
.card .card__head .card__title .card__body .card__foot
.settings .settings__nav .settings__nav-item .settings__content
.capture .capture__hero .capture__title .capture__subject
.library .grid .clip .clip__thumb .clip__meta
.games .games__row .editor .timeline
.btn .btn--primary .btn--ghost .chip .badge
.modal .toasts .toast
.window-controls .window-control .window-control--close
.empty .toolbar .search .meter .seg .toggle .input .select
```

In CSS themes they lead to the counterparts in this app, for example `.badge` to the badges on clips and `.capture__subject` to the line below the title. `.chip` and `.card__foot` have none. Neither have the slots `card-footer`, `console-pagination`, `rename-actions` and `settings-navigation-divider`. Rules for what is gone are left out, and Appearance says so.

`.editor` is now an explicit alias on the editor workspace. `.select` targets native selects; the custom select button has the `select` component hook. For layouts, keep titlebar drag regions and window buttons accessible; use responsive rules for small windows.
