# Desktop bar spec (approved 2026-12-05)

Mockup: https://claude.ai/artifact/QsPnAph1wDLE2xe3ba5smC (Desktop page, "FINAL · Desktop bar").
Based on end4's illogical-impulse bar (source in `~/end4-backup-2026-12-05/quickshell/ii/modules/ii/bar`).
Sizes are real pixels at 1920×1080, scale 1.

## Frame
- 40px tall, full width, attached to the top edge (end4 "hug" style), with no margins.
- Background `layer0`: the M3 `background` colour at 89% opacity.
- 23px rounded corners drawn in the bar colour just below each end of the bar, so the screen's top corners look rounded.
- 23px black rounded corners at the two bottom screen corners.
- Font: Google Sans Flex.

## Left (from x = 23)
- Active window: app class (12px, inactive colour) above the window title (15px). No sidebar button.

## Centre (centred, 4px between groups)
Each group is 32px tall (4px inset top and bottom), radius 12, background `layer1` (M3 `surface_container_low`).

1. **Resources and media**, 360px wide, 10px padding, 12px gaps:
   - RAM gauge, CPU gauge, CPU temperature gauge, in that order. No swap.
   - Each gauge: 26px ring (2px stroke, `on_secondary_container` arc over a `secondary_container` circle) with a 14px icon inside, and the value beside it at 15px.
   - Media: the same ring with a music icon, then "Title • Artist" at 15px, truncated with an ellipsis.
2. **Workspaces**, 10 shown, 26px each, 5px padding:
   - Active: 22px `primary` circle with the number in `on_primary`.
   - Occupied: `secondary_container` at 60%, with neighbours joined into one pill.
   - Empty: 5px dot in the inactive colour.
3. **Clock and status**, 360px wide:
   - "7:42 pm" (17px, format `h:mm ap`), "•", "Sat, 05/12" (15px, format `ddd, dd/MM`).
   - Mic toggle and performance-profile buttons, 26px round, `layer2` background.
   - Battery gauge (ring with a bolt icon and %).

## Right (ending at x = 1920 − 23, right to left)
- Wi-Fi and Bluetooth icons (19px, 15px apart) in a round button that opens the quick settings sidebar.
- System tray icons (17px).
- Weather: cloud icon and temperature (15px).

## Windows (Hyprland)
- Gaps: 5px to the screen edges, 8px between windows.
- 18px rounding, 1px border: `primary` at 35% when active.

## Colours
From matugen (wallpaper), M3 dark scheme; same roles as the lock screen.
