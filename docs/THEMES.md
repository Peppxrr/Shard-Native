# Make a Shard theme

A theme changes colors, fonts, icons, spacing, pictures and where the parts of the window are. It consists of style sheets, an optional manifest with options for the user, and an optional layout. Themes never run code.

There are two kinds of style sheet:

| File | Written in | Use it for |
| --- | --- | --- |
| `.rcss` | [RCSS](https://mikke89.github.io/RmlUiDoc/pages/rcss.html), the language of the app itself | New themes. What you write is what is drawn. |
| `.css` | Browser CSS | Themes made for the Electron version of Shard (0.1.x). They are converted when they load and keep working. |

Both use the same hooks and variables, listed in the [Theme API reference](THEME-API.md). One theme can have both: next to `theme.css`, a `theme.rcss` takes its place in this app, and older versions of Shard keep using the CSS.

## Install a theme

1. Choose **Settings → Appearance → Open themes folder**. It is `%APPDATA%\Shard\Themes` on Windows and `~/.config/Shard/Themes` on Linux.
2. Put the theme's folder, or its single file, into it. It appears in Appearance within a moment.
3. Select it and save.

Delete a theme's folder to remove it. If the selected theme is gone or broken when Shard starts, Default is shown.

If Shard closes unexpectedly while it starts to show a theme, the next start shows Default without `custom.css` and says why. Your choice stays saved: click the theme again or select **Reload themes** to give it another try. Once the theme is on the screen this no longer applies, so a power cut later on changes nothing.

## Start with one file

Put `my-theme.rcss` into the Themes folder, or create `Themes/my-theme/theme.rcss`, select the theme and edit. Shard applies every change when you save the file:

```css
/**
 * @name My theme
 * @author Your name
 * @version 1.0.0
 * @description A calm green workspace.
 */
body {
  --accent: #85dcc4;
  --accent-2: #a4e6d4;
  --accent-ink: #0a1b1a;
  --accent-soft: #85dcc42b;
  --accent-softer: #85dcc414;
  --focus: #a4e6d4;
}
[data-shard-component="card"] { border-radius: 6dp; }
```

Everything you leave out keeps the value of the Default theme, so a few variables are a complete theme.

The theme in use, its options, pictures and `custom.css` are applied again whenever one of their files changes. If a change breaks the theme, the last working version stays. If `custom.css` cannot be used, the theme is shown without it and Appearance says why.

The ID of a theme is the name of its folder, or of the file without its ending: `My Theme` becomes `my-theme`. `default`, `oled` and `midnight` are taken by the built-in themes, `custom` by your personal sheet. A folder wins over a file with the same ID. Of two folders with the same ID, the one that is spelled exactly like it wins, otherwise the first by name.

## Manifest and options

`theme.json` gives a theme its name, a list of style sheets and the controls shown in Appearance:

```json
{
  "schema": 1,
  "name": "My theme",
  "author": "Your name",
  "version": "1.0.0",
  "description": "A calm green workspace.",
  "minShardVersion": "0.2.0",
  "styles": ["theme.css", "pages/library.css"],
  "settings": {
    "accent": { "type": "color", "name": "Accent", "default": "#85dcc4" },
    "compact": { "type": "boolean", "name": "Compact spacing", "default": false },
    "text-size": { "type": "range", "name": "Text size", "min": 13, "max": 18, "step": 1, "unit": "px", "default": 14 },
    "corners": {
      "type": "select", "name": "Card corners", "default": "soft",
      "choices": [{ "value": "soft", "label": "Soft" }, { "value": "square", "label": "Square" }]
    }
  }
}
```

Only `schema` is required. What the manifest says wins over the comment in the style sheet. `styles` replaces the default `theme.css`; the sheets apply in this order. Up to 16 sheets and 32 options are allowed. Paths are relative to the theme's folder and cannot leave it. A theme with a `minShardVersion` above the installed version is listed with a note and cannot be used.

The format is the same as in older versions, so the paths in `styles` end in `.css`. If there is a file of the same name that ends in `.rcss`, it is used instead, and the `.css` file may be missing: the theme above can consist of `theme.rcss` and `pages/library.rcss`.

[theme.schema.json](theme.schema.json) lets an editor check and complete the manifest. Copy it next to the manifest and add `"$schema": "./theme.schema.json"`.

### Option types

The key of an option starts with a lowercase letter and consists of lowercase letters, digits and hyphens, at most 48. `type`, `name` and `default` are required, `description` is optional.

| Type | Declaration | What the theme gets |
| --- | --- | --- |
| `color` | Default with six hex digits, such as `#85dcc4` | `--theme-accent: #85dcc4` |
| `boolean` | `true` or `false` | `--theme-compact: 1` or `0`, and `data-theme-compact="true"` or `"false"` on `<body>` |
| `range` | Numbers for `min`, `max`, `default`; optional `step` (1) and `unit` | `--theme-text-size: 14dp` |
| `select` | 1 to 20 choices with `value` and `label` | `--theme-corners: soft`, and `data-theme-corners="soft"` on `<body>` |

The unit is empty, `px`, `rem`, `%` or `ms`. `px` becomes `dp`, so that it follows the display scale. Values that do not fit are moved into the range and to the nearest step; values that make no sense become the default.

The app does nothing with these variables itself. Map them to the ones it knows:

```css
body { --accent: var(--theme-accent); --fs-14: var(--theme-text-size); }
body[data-theme-compact="true"] { --sp-5: 14dp; --control-height: 28dp; }
body[data-theme-corners="square"] { --r-lg: 3dp; }
```

Option values are kept for each theme in `theme-options.json` beside `settings.json` and apply at once. Which theme is used is part of the settings.

## Pictures, fonts and icons

Paths are relative to the style sheet they are written in.

```css
/* theme.rcss */
@font-face { font-family: "My interface"; src: url("fonts/interface.ttf"); }
body {
  --font-ui: My interface;
  --icon-capture: url("assets/capture.svg");
}
[data-shard-page="capture"] { decorator: image(url("assets/background.webp") none cover); }
```

- **Pictures** can be PNG, JPEG, WebP, GIF (its first frame) or SVG, up to 10 MB. In RCSS a picture is a [decorator](https://mikke89.github.io/RmlUiDoc/pages/rcss/decorators/image.html); always write its path as `url("...")`.
- `data:` addresses work too.
- **SVG** drawings are turned into pictures when the theme loads, up to 2048 pixels wide or high. They must not refer to other files: `href` takes the `#id` of something in the same drawing, and `<image>` also a `data:` address with a PNG, JPEG or GIF. Text is not drawn, so convert it to paths.
- **Fonts** can be TTF, OTF, WOFF or WOFF2. The names of installed fonts work too: `--font-ui: Segoe UI`. CSS themes may list several; the first one that exists is used.
- **Icons** are replaced with `--icon-<name>` on `body` (`:root` in CSS). The names are in the [reference](THEME-API.md#icons). A drawing that uses `currentColor` takes the color of the text around it, like the app's own icons; any other keeps its colors.

Files outside of the Themes folder cannot be used, not even through links. Paths are written with `/` and contain no `..`, `:` or `\`, not even as `%5C`.

### A picture behind the whole window

`[data-shard-component="app"]` has two layers to draw on: `::before` lies behind everything in the window, `::after` over it. They are the only `::before` and `::after` there are. `content` is not needed.

```css
/* theme.css */
[data-shard-component="app"]::before {
  content: ""; position: absolute; inset: 0;
  background: url("assets/wallpaper.webp") center / cover no-repeat;
  opacity: .35;
}
```

The picture shows where nothing covers it. Pages have no background of their own; the sidebar (`[data-shard-slot="sidebar"]`), cards and the bar at the top of a page can be made see-through with a color such as `rgba(11, 21, 25, .6)`. In a `theme.rcss` the layers are `.backdrop--before` and `.backdrop--after`.

### Files from the web

`url()` and `@import` also take `https://` addresses. The theme is shown without them first, and again when they have arrived. They are kept for a week in `theme-cache` in Shard's data folder, and for longer if the server cannot be reached.

- Only `https`, only public servers, only the standard port. Redirects have to keep to the same rules. A name that leads to an address in your own network is refused.
- Style sheets up to 2 MB, pictures and fonts up to 10 MB. Each may take eight seconds. A theme can load 64 files, 64 MB and for 60 seconds in all; what is missing after that is left out.
- Nothing is loaded while the theme is not in use.

The server sees the address of everybody who uses the theme. Ship the files with the theme if you can, and include their licenses.

### Limits

A theme should not be able to stop the app, by accident or on purpose. Ordinary themes are far below these limits. What goes over one is left out, with a note in Appearance.

| What | Limit |
| --- | --- |
| Style sheets | 2 MB each, 8 MB together, 64 with those they import |
| A CSS theme after it was converted | 4 MB, 500 notes |
| A selector with lists in it, such as `:is(a, b)` | 256 combinations |
| Variables that use other variables | 24 levels, 64 KB of text |
| All the work of converting a CSS theme | About twelve times that for the whole style sheet of the old app |
| `theme.json` | 32 levels of brackets |
| Pictures | 10 MB and 16 million pixels each, 64 million pixels together, 128 files |
| SVG drawings | 1 MB, 20,000 elements, 100 levels, and about a second for drawing all of them. Backgrounds get fewer pixels first, down to 512 wide or high. |
| `<use>` in a drawing | 50,000 elements after everything is copied |
| `<style>` in a drawing | No `+`, `~`, `:first-child` and the like |
| Fonts | 10 MB each, 32 files and 32 MB together, 32 names of fonts that are not part of the theme |

## Layout

`layout.rml` in the theme's folder moves the parts of the window, for example the navigation to the top or the status to the right. See [Layout](THEME-API.md#layout) in the reference.

## What applies over what

1. The app's own style sheets.
2. The sheets of the theme, in their order.
3. The values of its options (`--theme-*`).
4. `Themes/custom.rcss` or `Themes/custom.css`, your personal changes to any theme.

A more specific selector wins over a later one, as in a browser. For variables on `body` the same order applies, also between CSS and RCSS sheets: a color in `custom.css` is also the one that `color-mix()` in it works with.

## What is different from a browser

CSS themes are converted: selectors and units are mapped, functions such as `color-mix()` and `calc()` are worked out, gradients and background pictures become decorators. What cannot be shown is left out, and the rest of the theme still works. **Settings → Appearance** lists for each theme what was left out or looks different, with file and line.

Not available:

- The place and size of the window's parts: title bar, navigation, status and page. Use a [layout](THEME-API.md#layout).
- `::before` and `::after` except on `body`, `:root` and `[data-shard-component="app"]`, `:has()`, `content`.
- `display: grid`; widths and margins that mix units, such as `calc(100% - 20px)`.
- `prefers-reduced-motion` and container queries.
- AVIF and ICO pictures, and `http:` or `file:` addresses.

Different:

- Borders are always solid.
- `outline` is drawn as a shadow around the element.
- `color-mix()` and the like need to know their colors in advance: variables that are set on `:root` work, variables that are set on single elements do not.
- `!important` works by making the rule more specific.

[UI-RUNTIME.md](UI-RUNTIME.md#rcss-is-not-css) compares RCSS and CSS for authors of `.rcss` files.

## Before you share a theme

- Look at every page, the editor and a dialog, in a small and in a large window.
- Keep the focus ring, labels, disabled controls, the recording indicator and the window's buttons visible. Text needs a contrast of 4.5:1.
- Try the options, with the longest labels and the largest text.
- Avoid animations that never end and large blurred areas. They cost performance while a game is running.
- Share only the theme's folder. `theme-options.json`, `custom.css` and `theme-cache` are yours.

If a theme hides the controls you need to get rid of it, close Shard and rename its folder.

## For contributors

```powershell
powershell -File scripts/dev.ps1 -Target shard_ui_themes_tests,shard_ui_theme_app_tests -Test shard_ui_theme
```

`shard_ui_themes_tests <folder of a theme>` prints what is different about a theme in this app. `ui/tests/themes/golden/` has pictures of the built-in themes and of the theme in `ui/tests/themes/fixtures`. After a change that is meant to look different, set `SHARD_UPDATE_GOLDENS=1` for one run, look at the new pictures and commit them.
