-- Minimal Material 3 setup for myshell

hl.monitor({ output = "", mode = "preferred", position = "auto", scale = 1 })

hl.env("ELECTRON_OZONE_PLATFORM_HINT", "auto")
hl.env("QT_QPA_PLATFORM", "wayland;xcb")

hl.on("hyprland.start", function()
    hl.exec_cmd("dbus-update-activation-environment --systemd WAYLAND_DISPLAY XDG_CURRENT_DESKTOP HYPRLAND_INSTANCE_SIGNATURE")
    hl.exec_cmd("$HOME/.local/bin/myshell")
    hl.exec_cmd("/usr/lib/polkit-gnome/polkit-gnome-authentication-agent-1")
    hl.exec_cmd("gnome-keyring-daemon --start --components=secrets")
    hl.exec_cmd("hypridle")
    hl.exec_cmd("wl-paste --type text --watch cliphist store")
    hl.exec_cmd("wl-paste --type image --watch cliphist store")
    hl.exec_cmd("hyprctl setcursor Bibata-Modern-Classic 24")
end)

-- Material 3 baseline dark palette
hl.config({
    general = {
        gaps_in = 4,
        gaps_out = 5,
        border_size = 1,
        resize_on_border = true,
        col = { active_border = "rgba(f6bc7059)", inactive_border = "rgba(4f453933)" },
    },
    decoration = {
        rounding = 18,
        blur = { enabled = true, size = 10, passes = 3, new_optimizations = true, xray = false },
        shadow = { enabled = true, range = 16, render_power = 3, color = "rgba(00000055)" },
    },
    animations = { enabled = true },
    dwindle = { preserve_split = true },
    input = {
        kb_layout = "us",
        numlock_by_default = true,
        repeat_delay = 250,
        repeat_rate = 35,
        follow_mouse = 1,
        touchpad = { natural_scroll = true, disable_while_typing = true, clickfinger_behavior = true, scroll_factor = 0.7 },
    },
    misc = {
        disable_hyprland_logo = true,
        disable_splash_rendering = true,
        background_color = "rgba(18120cff)",
        mouse_move_enables_dpms = true,
        key_press_enables_dpms = true,
        focus_on_activate = true,
        allow_session_lock_restore = true, -- `myshell lock` can be relaunched if it ever crashes
    },
})

-- Material 3 "emphasized decelerate" motion
hl.curve("m3Decel", { type = "bezier", points = { { 0.05, 0.7 }, { 0.1, 1.0 } } })
hl.animation({ leaf = "windows", enabled = true, speed = 4, bezier = "m3Decel", style = "popin 85%" })
hl.animation({ leaf = "workspaces", enabled = true, speed = 4, bezier = "m3Decel", style = "slide" })

hl.gesture({ fingers = 3, direction = "swipe", action = "move" })
hl.gesture({ fingers = 4, direction = "horizontal", action = "workspace" })

-- myshell: only its own layers get blur; windows stay sharp
hl.window_rule({ match = { class = ".*" }, no_blur = true })
hl.layer_rule({ match = { namespace = "myshell-panel" }, blur = true })
hl.layer_rule({ match = { namespace = "myshell-panel" }, ignore_alpha = 0 })
hl.layer_rule({ match = { namespace = "myshell-panel" }, no_anim = true })
hl.layer_rule({ match = { namespace = "myshell-wallpaper" }, no_anim = true })
hl.layer_rule({ match = { namespace = "myshell-shot" }, no_anim = true })

-- Every bind carries "Category: what it does"; myshell's cheat sheet (Super + /)
-- reads these back from `hyprctl binds`.
local function d(desc, opts)
    local o = { description = desc }
    for k, v in pairs(opts or {}) do o[k] = v end
    return o
end
local function run(keys, cmd, desc, opts) hl.bind(keys, hl.dsp.exec_cmd(cmd), d(desc, opts)) end
local shell = "$HOME/.local/bin/myshell msg "

-- tap Super for the myshell panel (its search also opens apps; ";" shows clipboard history)
run("SUPER + SUPER_L", shell .. "panel", "Shell: Open the panel", { release = true })
run("SUPER + SUPER_R", shell .. "panel", "Shell: Open the panel", { release = true })
run("SUPER + slash", shell .. "cheatsheet", "Shell: Keyboard shortcuts")
run("SUPER + W", shell .. "wallpapers", "Shell: Choose wallpaper")
run("SUPER + Escape", "loginctl lock-session", "Shell: Lock screen")
hl.bind("SUPER + SHIFT + M", hl.dsp.exit(), d("Shell: Log out of Hyprland"))

run("SUPER + Return", "foot", "Apps: Terminal")
run("SUPER + E", "thunar", "Apps: Files")
run("SUPER + SHIFT + F23", "google-chrome-stable", "Apps: Chrome (Copilot key)") -- the Copilot key sends Super+Shift+F23
run("SUPER + C", "code", "Apps: VS Code")
run("SUPER + SHIFT + S", shell .. "screenshot", "Screenshot: Copy a region or window")
run("Print", "grim - | wl-copy", "Screenshot: Copy the screen")

hl.bind("SUPER + Q", hl.dsp.window.close(), d("Windows: Close"))
hl.bind("SUPER + F", hl.dsp.window.fullscreen({ mode = "fullscreen", action = "toggle" }), d("Windows: Fullscreen"))
hl.bind("SUPER + M", hl.dsp.window.fullscreen({ mode = "maximized", action = "toggle" }), d("Windows: Maximize"))
hl.bind("SUPER + V", hl.dsp.window.float({ action = "toggle" }), d("Windows: Float"))
hl.bind("SUPER + mouse:272", hl.dsp.window.drag(), d("Windows: Move with mouse", { mouse = true }))
hl.bind("SUPER + mouse:273", hl.dsp.window.resize(), d("Windows: Resize with mouse", { mouse = true }))

-- vim keys: focus, move, and resize by 40 px
local step = 40
for _, k in ipairs({
    { "H", "l", -step, 0 }, { "J", "d", 0, step }, { "K", "u", 0, -step }, { "L", "r", step, 0 },
}) do
    hl.bind("SUPER + " .. k[1], hl.dsp.focus({ direction = k[2] }), d("Windows: Focus left / down / up / right"))
    hl.bind("SUPER + SHIFT + " .. k[1], hl.dsp.window.move({ direction = k[2] }), d("Windows: Move left / down / up / right"))
    hl.bind("SUPER + CTRL + " .. k[1], hl.dsp.window.resize({ x = k[3], y = k[4], relative = true }),
        d("Windows: Resize", { repeating = true }))
end

for i = 1, 10 do
    hl.bind("SUPER + " .. (i % 10), hl.dsp.focus({ workspace = i }), d("Workspaces: Go to workspace"))
    hl.bind("SUPER + SHIFT + " .. (i % 10), hl.dsp.window.move({ workspace = i, follow = false }),
        d("Workspaces: Send window to workspace"))
end

hl.bind("SUPER + grave", hl.dsp.workspace.toggle_special("special"), d("Workspaces: Scratchpad"))
hl.bind("SUPER + SHIFT + grave", hl.dsp.window.move({ workspace = "special:special", follow = false }),
    d("Workspaces: Send window to scratchpad"))

local held = { locked = true, repeating = true }
run("XF86AudioRaiseVolume", shell .. "volume up", "Media: Volume up / down", held)
run("XF86AudioLowerVolume", shell .. "volume down", "Media: Volume up / down", held)
run("XF86MonBrightnessUp", shell .. "brightness up", "Media: Brightness up / down", held)
run("XF86MonBrightnessDown", shell .. "brightness down", "Media: Brightness up / down", held)
run("XF86AudioMute", shell .. "volume mute", "Media: Mute", { locked = true })
run("XF86AudioMicMute", "wpctl set-mute @DEFAULT_AUDIO_SOURCE@ toggle", "Media: Mute microphone", { locked = true })
run("XF86AudioPlay", "playerctl play-pause", "Media: Play / pause", { locked = true })
run("XF86AudioNext", "playerctl next", "Media: Next track", { locked = true })
run("XF86AudioPrev", "playerctl previous", "Media: Previous track", { locked = true })
