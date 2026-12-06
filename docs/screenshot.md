# Screenshot picker

`Super+Shift+S` runs `myshell msg screenshot` (the same command cancels it).

- The focused monitor is captured with `grim` first, so the picker works on a
  frozen frame; the rest of the screen is dimmed and tinted with the wallpaper's
  primary colour.
- Hover: the window under the pointer is outlined (the outline slides between
  windows) with a chip showing its class and size. Click to copy that window.
- Drag: selects a region, with spinning corner handles and a size label.
- Click on the bare desktop, press Enter, or use the toolbar's fullscreen button
  for the whole monitor. Esc, `q`, right click or the toolbar's close button cancel.
- The loupe magnifies 8x around the pointer and shows the colour under it;
  `C` copies that colour as `#RRGGBB`.

The image is cropped from the frozen frame, encoded as PNG with zlib on a
worker thread and handed to `wl-copy -t image/png` (so cliphist keeps it too).
Nothing is saved to disk. Window positions come from `hyprctl monitors` and
`hyprctl clients` (visible windows on this monitor; floating and fullscreen first).
The layer namespace is `myshell-shot`, with a `no_anim` layer rule in Hyprland.
