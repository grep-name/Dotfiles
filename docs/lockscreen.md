# Lock screen spec (approved 2026-12-05)

Mockup: https://claude.ai/artifact/QsPnAph1wDLE2xe3ba5smC (artboard "FINAL · Lock screen").

All sizes are for a 1280×720 reference. On a real output, multiply by `scale = output_height / 720`.

## Background
- The current wallpaper, blurred heavily (about 90px at reference size), covering the whole output.
- A black layer at 28% opacity on top, so text stays readable.

## Colours
Taken from the wallpaper with matugen (Material 3 dark scheme). Roles used:

| Role | Used for |
|---|---|
| `primary` | Clock hours, play/pause button, unlock button, progress fill |
| `on_primary` | Icons on primary buttons |
| `primary_container` / `on_primary_container` | Music icon circle |
| `on_surface` | Clock minutes, date, track title, typed text |
| `on_surface_variant` | Wi-Fi, Bluetooth and battery lines, artist |
| `surface` at 55% opacity | Glass behind the music player and password pill |
| `surface_container_lowest` at 75% opacity | Password field |

Fallback when matugen has no output: baseline purple (`primary #D0BCFF`, `on_primary #381E72`, `primary_container #4F378B`, `on_surface #E6E0E9`, `on_surface_variant #CAC4D0`, `surface #141218`).

## Font
Nunito (rounded), variable weight, for the clock and everything else.

## Clock (top left)
- Position: left 96, top 60.
- Hours on line one, minutes on line two, 24-hour.
- 300px, line height 0.8, letter spacing −10px.
- Hours weight 900 in `primary`; minutes weight 300 in `on_surface`.

## Date and status (top right, plain text, not clickable)
Right-aligned at right 96, top 72, 8px between lines. Each line is smaller than the one above, so the left edges form an upside-down right-angle triangle.

| Line | Size | Weight | Colour |
|---|---|---|---|
| Weekday ("Saturday") | 76 | 900 | `on_surface` |
| Day and month ("5 December") | 46 | 700 | `on_surface` |
| Wi-Fi network name | 30 | 600 | `on_surface_variant` |
| Bluetooth (on/off or device) | 23 | 600 | `on_surface_variant` |
| Battery % | 18 | 600 | `on_surface_variant` |

If a line would be wider than the line above it, shrink it until it fits, then truncate with an ellipsis.

## Bottom row (centred, bottom 48, 12px gap)
**Now playing**, 460 wide, fully rounded glass pill, 8px padding:
- 52px circle in `primary_container` with a music note.
- Title (15, weight 800, ellipsis), artist (13, weight 600, `on_surface_variant`), 4px progress bar.
- Previous (40px, no fill), play/pause (48px, radius 16, `primary`), next (40px, no fill).
- Controls the active MPRIS player. Hidden when nothing is playing.

**Password**, glass pill with 8px padding around a 380×52 field:
- Placeholder "Type password to unlock", dots while typing.
- 42px round `primary` button with an arrow; Enter also submits.

## Behaviour
- Uses `ext-session-lock-v1`, one surface per output.
- Checks the password with PAM.
- Unlocks only after PAM succeeds.

## Revision (2026-12-05)
- Status lines: Wi-Fi and Bluetooth removed; the triangle is now day, date, battery.
- Clock shrunk to 270 and moved up to make room for the media card.
- Media: a 540×156 rounded rectangle (radius 28) filled with the album art (lightly blurred, 45% dark scrim), with a "NOW PLAYING / PAUSED" label, a 26px title, the artist, then a progress bar and prev / play / next along the bottom. Without art it falls back to a darkened `primary_container`.
- Password: a compact 300×60 pill aligned to the card's bottom. Each typed character is an M3 shape (clover, gem, sun, pentagon, flower, scallop, cookie, repeating) in `primary` that pops in. The newest characters stay visible. A wrong password shakes the pill.
- Colours still come from the wallpaper's matugen scheme.
- Colour pass: the background scrim is tinted from `primary_container` instead of plain black. The hours are `primary` and the minutes `tertiary`, both in the same weight-900 rounded face. The date is `primary`, the battery is a `tertiary_container` chip with an icon, and the password pill is `primary_container`.
- Password characters: each gets a random shape and a random colour from the scheme (primary, secondary, tertiary and mixes of them). Each grows in from nothing with a slight overshoot while turning into place (380 ms).

## Entrance transitions and power buttons (added 2026-12-06)
- Before locking, `grim` snapshots each output to `$XDG_RUNTIME_DIR` (600 ms limit). The snapshot is loaded and deleted at once. The lock screen is revealed over it with a transition picked at random: fade, wipe (random side), stripes (alternating up/down), zoom, iris (closing circle), or tiles (rounded squares shrinking into dots, rippling from a random corner). Each takes about 1 s. In preview, `MYSHELL_LOCK_TRANSITION=0..5` forces one.
- Log out and power off: two 48px buttons right-aligned above the password pill. The first click arms a button: it becomes a spinning `error`-coloured sun with "Click again to …" beside it. A second click within 3 s runs `hyprctl dispatch 'hl.dsp.exit()'` or `systemctl poweroff`. Esc disarms. Preview only prints.
- Exit: once the password is accepted, another random transition plays backwards (with mirrored easing) over ~0.8 s, bringing the lock-time desktop snapshot back. Only then is the session unlocked. Input is ignored meanwhile. If there's no snapshot, it unlocks straight away. Preview: Esc plays the exit, and `MYSHELL_LOCK_AUTOEXIT=<ms>` triggers it on a timer.
