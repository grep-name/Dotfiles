# Dotfiles

Everything needed to get this desktop running on a fresh Arch Linux install:
Hyprland plus **myshell** (a native C++ Wayland shell with a Material 3 bar, a Super panel,
a lock screen, a wallpaper picker and a shortcut cheat sheet).

## Use

1. Install Arch with a normal user that can use `sudo`, plus networking (NetworkManager is fine).
2. Clone this repo and run the installer:
   ```
   git clone https://github.com/grep-name/Dotfiles.git ~/Dotfiles
   cd ~/Dotfiles && bash install.sh
   ```
3. Log in on TTY1 (or reboot). Hyprland and myshell start on their own.

The script is safe to run again. Any config it would replace is moved to `~/.config-backup-<date>/` first.

## What's in here

| Path | What it is |
|---|---|
| `install.sh` | Installs packages, builds myshell, copies configs, fonts and wallpapers, enables services |
| `packages/pacman.txt` | Official-repo packages (the last section is apps; trim what you don't want) |
| `packages/aur.txt` | AUR packages: GTK theme, icons, cursor, Material Symbols, emoji, Chrome, VS Code |
| `myshell/` | myshell source. Specs are in `myshell/docs/` |
| `config/` | Hyprland (shortcuts, idle and lock), foot, fish, starship, default apps, icon theme |
| `fonts/` | Google Sans Flex and Nunito (myshell's UI fonts) |
| `wallpapers/` | Wallpapers, copied to `~/Pictures` |

## After installing

- Tap **Super** for the panel, **Super+/** for every shortcut, **Super+W** for wallpapers.
- Colours come from the wallpaper through matugen.
- The lock screen is `myshell lock`. If it ever fails, hyprlock takes over.
- Updating: `git pull` and run `bash install.sh` again, or after editing `myshell/` run
  `meson compile -C myshell/build` and copy `myshell/build/myshell` to `~/.local/bin/`.
