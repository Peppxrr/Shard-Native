# UI design

Where things go in the app and how they look. [UI-RUNTIME.md](UI-RUNTIME.md) covers how to build them.

## Principles

1. **The window is the workspace.** Pages use the full width and height at every size. No centred column with empty sides, no small dialog holding something that deserves a page. Settings is the exception: its rows of label and control read badly when wider, so the page centres two columns.
2. **Content first.** Surfaces are flat and neutral. Colour means something: accent for the main action and selection, red for recording and deleting, amber for dropped frames and warnings, green for running.
3. **One of each.** One primary button per view. A value is shown once per screen.
4. **Quiet text.** Labels are nouns, buttons are verbs, sentence case everywhere. No slogans, no exclamation marks. Descriptions only where the label is not enough, one sentence.
5. **Nothing is hover-only.** Anything a hover reveals is also reachable by keyboard and in the context menu.

## Tokens

Theme API 1 names, so existing themes keep working. New values for the built-in Default theme; other built-in and user themes keep their own.

| Token | Value | Use |
| --- | --- | --- |
| `--bg-0` | `#0f1011` | page |
| `--bg-1` | `#151617` | sidebar, side panes, timeline |
| `--bg-2` | `#1c1d1f` | inputs, menus, dialogs |
| `--bg-3` | `#25272a` | buttons, selected navigation, hover on `--bg-2` |
| `--bg-4` | `#303336` | button hover, meter track, selected segment |
| `--stroke` / `-2` / `-3` | `#242628` / `#313437` / `#464a4f` | dividers / control borders / key caps, strong borders |
| `--fg` / `-2` / `-3` / `-4` | `#ecedee` / `#b3b7bc` / `#8b9097` / `#686d74` | text / secondary / hints and metadata / disabled only |
| `--accent` / `--accent-ink` | `#3a6fe8` / `#ffffff` | primary button, switch, progress |
| `--accent-2` | `#7ea4f7` | focus ring, links, selected outline on dark |
| `--accent-soft` / `-softer` | `rgba(76,130,247,.18)` / `.09` | selected range / selected card |
| `--rec` `--ok` `--warn` `--danger` | `#e5484d` `#46a872` `#dba13a` `#e5555a` | recording / running / dropped frames / delete |
| `--r-xs` `--r-sm` `--r-md` `--r-lg` `--r-xl` | 4, 6, 8, 10, 12px | badges, controls, thumbnails and cards, dialogs |
| `--sp-1…10` | 4, 8, 12, 16, 20, 24, 32, 40px | all spacing |
| `--control-height` | 32px | buttons, inputs, selects (28px in dense toolbars) |
| `--t-fast` | `0.12s` | colour and opacity only |

`--accent-grad*` resolve to plain colours in Default. Shadows only on things that float (menus, dialogs, toasts).

**Type.** Inter. 14/20 body, 13/18 descriptions and tables, 12/16 metadata, 15/20 semibold page title, 20/28 semibold section and session titles. Weights 400, 500, 600. The mono font only for times, key caps and logs.

**Scroll bars.** They keep their place but are only seen while the pointer moves over what they scroll, and fade out a second later. Where there is nothing to scroll down, the wheel scrolls sideways.

**Icons.** `<shard-icon>`, 16dp, text colour. 20dp only in the collapsed sidebar. Icon-only buttons need `aria-label` and a tooltip.

**Focus.** 2px `--accent-2` outline, 1px offset, keyboard focus only.

**Thumbnails** are the only rounded, colourful thing on a page: 16:9, radius 8, duration bottom right, source badge ("Edit", "Recording") bottom left, star top right if favourite, amber frame-drop icon next to the duration.

## Sizes

Everything responds to the room a container has (`data-width`), not to the monitor.

| `data-width` | dp | Typical |
| --- | --- | --- |
| `narrow` | < 720 | quarter or third tiles |
| `medium` | < 1200 | half of 1440p or 1080p |
| `wide` | < 2000 | full 1080p, two thirds of 1440p |
| `ultrawide` | ≥ 2000 | full 1440p, 21:9, 32:9 |

Minimum window 640 × 440 dp. `data-height="short"` (< 560) drops page padding to 12 and lets the sidebar footer collapse to one row. Test every page at 640×440, 760×1000, 960×700, 1280×720, 1600×900, 2560×1440, 3440×1440 and 5120×1440, at scale 1 and 1.5.

Grids of clips pick `columns = max(1, round(width / ideal))` with `ideal` 250 up to 1600dp of grid width, growing linearly to 320 at 3200dp, so ultrawide gets larger cards rather than twenty columns. Text columns never exceed about 80 characters; tables and forms gain columns instead of stretching.

## Shell

```
┌────────────┬──────────────────────────────────────────────┐
│ Shard      │ Page title   tabs   …   tools        _  □  ✕ │ 48dp, drags the window
├────────────┼──────────────────────────────────────────────┤
│ Capture    │                                              │
│ Library    │ page                                         │
│ Games      │                                              │
│ Settings   │                                              │
│            │                                              │
│ [game]     │                                              │
│ [Save ▾][●]│                                              │
│ storage    │                                              │
└────────────┴──────────────────────────────────────────────┘
```

- **Sidebar** 224dp, `--bg-1`, 1px right border. Below 1080dp window width, or when the user collapses it, it becomes a 56dp rail with icons and tooltips. The choice is remembered; a window too narrow always shows the rail. The button for it is the last thing at the foot in both forms. It does not stand with the pages, where it gets clicked instead of *Capture*.
- **Sidebar footer** has the theme hooks of a status bar (`statusbar`, `status-game-icon`, `status-tools`, `console-launcher`):
  - update notice, only when there is one
  - what is captured: artwork, name, "4m 12s ready to save" (or "Nothing to capture", "Core not running" with *Restart*)
  - **Save 1m** split button (the tooltip says "Save last 1m") (menu: 30 seconds, 1, 2, 5 minutes) and the record button, which is a red stop button while recording. The elapsed time then stands in the line above ("Recording 12:34"), so neither button changes its width and every clip length fits
  - export progress with cancel while an export runs
  - storage used of the limit with a meter; click opens Settings › Storage
  - The capture block is hidden on the Capture page, which shows the same controls larger.
- **Top bar** belongs to the page: title, then tabs, then tools on the right, then window controls. Empty parts drag the window; double-click maximises; right-click opens the system menu. If tabs and tools do not fit, tools move to a second 48dp row, then tabs get their own row. Nothing is clipped. Hooks: `titlebar`, `titlebar-drag`, `window-controls`.
- Windows snap layouts work on the maximise button. Linux follows the desktop's button layout where the compositor reports one.
- **Toasts** bottom right of the page area, 3.5 s, errors until dismissed, at most three.
- Page scroll positions, the selected tab, filters, pane widths, sidebar state and window placement survive navigation and restarts.

## Capture

Top to bottom, full width:

1. **Session**: 48dp artwork, name, one line "Game capture, 2560 × 1440 at 60 fps" with the dropped-frame hint after it when there is one; right: clip length segmented (30s 1m 2m 5m), **Save clip**, *Record*. While saving the button shows a spinner and stays the same width. While recording the button reads *Stop 12:41* with the elapsed time and a red stop icon, so the time sits where the eye already is.
2. **Buffer timeline**, 64dp: the whole configured replay length from left ("10m ago") to right ("Now"). Filled part is what is buffered. The part the next clip takes is tinted, starts with a 2px accent edge that has a small handle, and says "Last 2m" and the estimated size. Dropped-frame spans are amber ticks at the bottom edge with a tooltip giving cause and count. Clicking or dragging on it picks the clip length (any value, snapping to the four presets); arrow keys do the same. Axis labels below, thinned out when they would touch. If nothing is captured it stays in place, empty, with "Starts when a game or display is captured".
3. **Notices**: capture method, administrator game, core errors. One row each, icon, sentence, action, and dismiss where it makes sense.
4. **Recent clips**: as many rows as fit the window height, at least two. *Open library* on the right. No empty frame around it; with no clips a single sentence naming the shortcut that saves one.
5. **Shortcuts, Video, Storage**: three lists of label and value. From `wide` a 300dp column on the right; `medium` a row of three under the clips; `narrow` stacked. Each heading links to its Settings section.

## Library

- Tabs: All, Clips, Recordings, Edits, Favorites, with counts. Tools: search, game filter, sort (newest, oldest, longest, largest, favorites, game, name), grid/list switch. A dropdown shows ten rows and scrolls beyond that, so a filter by game stays usable with a hundred of them.
- Virtualised grid grouped by day ("Today", "Yesterday", "Monday", "3 December"), sticky day headings, also a list view where every column sorts and a second click turns the order round. Orders that only exist there (shortest, smallest, Z to A, by type) are named in the closed sort menu, but are not entries of it. Grouping is off when the sort is not by date.
- Card: thumbnail, title, then game (or size when the title is the game) and time. Hover and focus: play on the thumbnail, favourite, more menu. Hovering previews the clip. Double-click or Enter opens it, Space plays, Del asks, F2 or a double-click on the name renames it where it stands, Ctrl+A and Shift/Ctrl-click select. With several selected, the tools row turns into a selection bar (count, favourite, move to trash, clear).
- **Viewer** is a docked pane, not a dialog: 34% of the page (420–900dp, draggable), video on top edge to edge, transport, title, actions (**Edit**, *Copy file*, *Show in folder*, *Rename*, delete), facts. Selecting another clip swaps it. Below 1120dp of page width it replaces the grid, with *Back to library*. "Expand" gives it the full page; fullscreen works from any state. It carries `data-shard-component="modal" data-shard-modal="clip-viewer"` and all `viewer-*` hooks so themes still match.
- Deleting asks inline in the card or the pane, renaming happens in the name itself. Neither opens a dialog. Clip drag-out gives other programs the file.
- Empty library: one sentence and *Import from Medal*; no results: *Clear filters*.

## Games

- Tabs: Games, Excluded, with counts. Tools: search, source filter, **Add game**.
- Table: artwork and name, program, found through, status, row actions (edit for own games, exclude). Running games first and green. In `narrow` the program moves under the name. From `ultrawide` the table splits into two columns of rows.
- From 1040dp a 340dp pane on the right holds *Record game sessions* and detection help; below that it is a section under the table.
- *Add game* and *Exclude an app* are 480dp dialogs with the running-program picker first and manual entry under it.

## Settings

One continuous page. Left: 200dp section list (Appearance, Capture, Video, Export, Audio, Shortcuts, Storage, App) that jumps to a section and follows scrolling; in `narrow` it becomes a tab row. `data-shard-section` on the page names the section in view. Search in the top bar filters the page to matching rows, with matches in order and everything else hidden; Enter jumps to the first.

- A section is a 20/28 heading over groups, at most 1200dp wide and centred, with a 1px `--stroke-3` line above every section but the first one shown. Groups flow into two columns from 1040dp, one below, in reading order. A group stays in its column when another one grows.
- A row is label, optional one-line description, control on the right, 1px divider. Long controls (choice cards, audio sources, shortcut lists, theme grid) take the full group width under the label.
- Changes are not live: a 56dp bar slides in at the bottom, "Unsaved changes", *Discard*, **Save changes** (Ctrl+S). Leaving or closing asks *Cancel / Discard changes / Save changes*. Theme, start with Windows and recording priority apply at once and have no effect on the bar.
- Invalid input: red border, reason under the control, Save disabled.
- The theme picker shows real miniatures rendered from each theme's tokens, in one row that scrolls sideways, also with the mouse wheel.
- App audio: a click into the program field lists the running programs, typing searches their names and window titles.

## Editor

Fills the window; the sidebar is gone while it is open. Top bar: *Library*, clip name with rename, undo state saved, *Reset*, **Export**. Preview left, inspector (304dp, draggable 260–420) right, timeline below (246dp, draggable 160dp to 60%).

- In `medium` the inspector stays; in `narrow` it becomes tabs (Export, Audio, Selection) between preview and timeline, or a toggled pane when `short`.
- Ultrawide: the inspector splits into two columns at ≥ 2400dp and the preview takes the rest.
- Inspector: export facts and limit, audio tracks with gain, mute and include, selected clip start and end (editable), shortcuts.
- Timeline tools: undo, redo, split, delete, trim to playhead, link audio, snap, zoom. Lanes: ruler, export range, video with filmstrip, audio waveforms in track colours, dropped-frame spans, playhead. The audio is folded into the video clips as one waveform until the user opens its rows or separates it; both states keep a height of their own.
- Export result: a 720dp dialog with the draggable thumbnail, file facts and actions.

## Moving from the old app

The first start with the old Electron app still installed (`rml/move.rml`). Fills the window: what is happening and what to do on the left, the four steps with their state on the right, under it in `narrow`. One primary button at most; none while it works. A start without an old app never shows it.

## Developer console

A page in its own window (and reachable in the main window when the platform has no second window). Dense: 12/16 mono rows, columns time, severity, source, message; filters and search in the top bar; row details in a pane on the right from `wide`. Follows new lines until the user scrolls up, then shows *Jump to latest*.

## Components

Page code uses these from `ui/assets/rcss/components.rcss` and `ui/src/widgets/`; it does not restyle them.

| Component | Notes |
| --- | --- |
| Button | `default` (bg-3), `primary`, `ghost`, `danger`; 32dp, radius 6, icon 16 + label; loading keeps the width |
| Icon button | 32 × 32, tooltip, `aria-pressed` for toggles |
| Split button | main action and a menu |
| Segmented | 2–5 short options, `--bg-2` track, selected `--bg-4`, no moving thumb |
| Tabs | underline 2px accent, count in `--fg-3` |
| Select, menu, context menu | `--bg-2`, 1px `--stroke-2`, radius 8, 32dp rows, check on the selected row, type to find, flips to stay in the window |
| Input, duration, number | label above in dialogs, left in settings rows; unit as suffix |
| Switch | 34 × 20, colour change only |
| Slider | 4dp track, 12dp knob, value editable beside it, arrow keys |
| Choice cards | 2–4 options with one line each, border and `--accent-softer` when selected |
| Key caps | mono 11, 1px border |
| Dialog | 480 (forms, confirmations) or 720dp, `--bg-2`, radius 12, title, body, actions right aligned; Esc cancels, Enter confirms unless destructive, focus returns |
| Notice | one row, coloured icon, no tinted box |
| Meter | 4dp; `--fg-3`, `--warn` from 75%, `--danger` from 90% |
| Toast, tooltip, empty state | plain; empty state is a sentence and at most one button |

## Writing

"Shortcuts", "Edits", "Desktop", "Shard could not save the clip: the disk is full." Say what happened and what to do. Durations as `30s`, `5m`, `1m 30s`; clip lengths as `0:30`; sizes in MB and GB with three digits; dates relative for two days, then weekday, then date. Never show error codes outside the developer console.
