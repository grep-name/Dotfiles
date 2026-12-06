# Super panel spec (approved 2026-12-05)

Mockup: https://claude.ai/artifact/QsPnAph1wDLE2xe3ba5smC (Panel page, "FINAL · Super panel").
Full-screen overlay, toggled by tapping the Super key. Esc or Super again closes it.
Sizes are real pixels at 1920×1080, scale 1. Font: Google Sans Flex.

## Background
- The desktop behind, heavily blurred (about 110px), with black at 60% opacity on top.

## Layout
12-column grid, padding 72 top / 96 sides / 64 bottom, 32px column gap, 40px row gap.
Rows: search, content, footer.

### Row 1
- **Search** (8 columns): borderless input, 52px weight 300, placeholder "What do you want to do?", 3px `primary` underline, "ENTER ↵" hint on the right (14px, weight 700, 3px letter spacing).
- **Right** (4 columns): "ESC TO CLOSE" hint, same small-caps style.

### Row 2
- **Date masthead** (5 columns): "Sat." 210px weight 900, "05.12" 210px weight 200 in `primary`, line height 0.82, letter spacing −9px. At the bottom: time 64px weight 700, then "pm · Week 49" 24px in `on_surface_variant`.
- **Now playing** (4 columns): "NOW PLAYING" label, square cover (max 360px, radius 6, `tertiary_container` placeholder), title 36px weight 800, "Artist — Album" 18px.
  - Controls: previous and next are 60px 6-scallop shapes in `surface_container_highest`; play/pause is an 84px 9-scallop cookie in `primary`. All filled glyphs, no text.
- **Calendar and notifications** (3 columns): "DECEMBER 2026" month grid, Monday first. Today sits on a 12-point sun shape in `primary`. Then "NOTIFICATIONS · N" and the latest two, separated by hairlines.

### Row 3: footer
1px hairline on top (white at 18%), 18px above the content.
- **Left:** workspaces as numbers 01–10, 44px. The active one is weight 900 in `primary`, occupied ones are weight 300 in `on_surface`, and empty ones are white at 25%.
- **Right:** "RAM % · CPU % · °C · BATTERY %" in small caps, a 48px divider, then the quick settings dock.

## Quick settings dock
- **Always visible**, 56px each: Wi-Fi, Bluetooth, Always awake (idle inhibitor).
- **More button**: 56px, a 5-sided gem in `tertiary_container` that turns into an 8-petal flower in `tertiary` when open. The chevron flips.
- **More sheet**: opens above the dock's right corner (right 96, bottom 150, 660 wide), `surface_container_low`, radius 40/40/12/40. Two columns of rows (48px shape, name 17px, On/Off on the right): Silent, Night light, Airplane mode, Mic off, Power saver, Dark mode.

### Toggle shapes
- **Off:** soft pentagon in `surface_container_highest`, icon in `on_surface_variant`.
- **On:** filled `primary`, icon in `on_primary`, morphing into the toggle's own shape:

| Toggle | On shape |
|---|---|
| Wi-Fi, Airplane | 9-scallop cookie |
| Bluetooth, Mic off | 5-leaf clover |
| Always awake, Dark mode | 12-point sun |
| Silent, Power saver | 8-petal flower |
| Night light | 6-scallop |

Shapes are polar curves: `r(θ) = R + a·cos(nθ)`, with (n, a) of cookie (9, 3.5), 5-leaf clover (5, 9), sun (12, 2.5), flower (8, 6), 6-scallop (6, 6), and the soft pentagon (5, 2.5). No shape has fewer than 5 sides. Shapes that are on (and play while music plays) spin slowly, one turn every 14 s. Animate the morph by interpolating `a` and `n` (or the sampled points), about 300ms with M3 emphasized easing.

## Colours
From matugen (wallpaper), M3 dark scheme, same roles as the bar and lock screen.

## Wi-Fi and Bluetooth sheets (added 2026-12-05)
Right-click Wi-Fi or Bluetooth in the dock (or its icon in the bar) to open a sheet in the More sheet's place; left-click flips power.
- Header: title, status line, M3 switch (Wi-Fi also has a rescan button).
- Up to 7 rows (40px shape, name, status). The connected row uses the toggle's spinning "on" shape and has a Disconnect action.
- Wi-Fi: unknown secured networks expand a password field; known and open networks connect on click.
- Bluetooth: scans while open; click pairs (then trusts and connects) or connects a paired device.
  If a paired device refuses to connect because it has forgotten this laptop (bluez says `br-connection-key-missing`, e.g. earbuds reset or paired to a phone), myshell forgets it too, scans, shows "Put it in pairing mode" on its row, and pairs and connects again when it reappears (gives up after 90 s).

## Todo list (added 2026-12-05)
Under the date in the masthead: "TO DO · N LEFT" label, then one row per task: a 20px checkbox (outline when open, `primary` with a check when done; done text is dimmed and struck through), and a close icon on hover that deletes it. The last row, "+ Add a task", becomes a text field on click: Enter adds and keeps the field open, Esc leaves it, and clicking elsewhere saves what was typed. If the tasks don't fit, the list ends with "+N more". Stored in `~/.local/share/myshell/todo.txt` as `[ ] text` / `[x] text`.

## Cheat sheet and wallpaper picker (added 2026-12-05)
Both are centred cards (`surface_container_low`, radius 32) over a dimmed, blurred screen that zoom in like the panel and close with Esc, a right click or a click outside.
- **Cheat sheet** (Super + /, `myshell msg cheatsheet`): reads `hyprctl binds` and shows every bind with a `description = "Category: label"` in a three-column masonry layout, with keys drawn as keycaps. Binds that share a label fold together (Super + 1 – 0, arrow keys).
- **Wallpaper picker** (Super + W, `myshell msg wallpapers`): a grid of the jpg/png images in `~/Pictures`. Thumbnails decode on a worker thread. The current wallpaper has a check badge, and the keyboard selection has a `primary` outline. Arrows move, Enter or a click applies (recolouring everything), and "Browse" (or O) opens a zenity file picker in `~/Pictures`.

## Clipboard in search (added 2026-12-06)
Typing `;` in the search box switches the results to clipboard history (`cliphist list`, re-read each time the panel opens), filtered by the text after the `;`. Rows use the search-result style: a pentagon tile (a cookie in `primary` when selected) with a `content_paste` or `image` icon, then the preview on one line. Enter or a click copies the entry back with `cliphist decode | wl-copy` and closes the panel.
