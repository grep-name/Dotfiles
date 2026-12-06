#!/usr/bin/env bash
# Sets up the myshell desktop (Hyprland + myshell) on a fresh Arch Linux install.
#
#   cd myshell-setup && bash install.sh
#
# Run it as your normal user (not root) from a TTY or any terminal. It asks for
# your sudo password for package installs and services. Existing config files it
# would replace are moved to ~/.config-backup-<date>/ first. Safe to run again.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
STAMP="$(date +%Y%m%d-%H%M%S)"
BACKUP="$HOME/.config-backup-$STAMP"

say()  { printf '\n\033[1;35m==> %s\033[0m\n' "$*"; }
warn() { printf '\033[1;33m  ! %s\033[0m\n' "$*"; }
list() { grep -v '^\s*#' "$1" | grep -v '^\s*$'; }

[ "$(id -u)" -ne 0 ] || { echo "Run this as your normal user, not root."; exit 1; }
command -v pacman >/dev/null || { echo "This script is for Arch Linux (pacman not found)."; exit 1; }

# ---------------------------------------------------------------- packages
say "Installing packages from the official repos"
sudo pacman -Syu --needed $(list "$HERE/packages/pacman.txt")

if ! command -v yay >/dev/null; then
    say "Installing yay (AUR helper)"
    tmp="$(mktemp -d)"
    git clone --depth 1 https://aur.archlinux.org/yay-bin.git "$tmp/yay-bin"
    (cd "$tmp/yay-bin" && makepkg -si --noconfirm)
    rm -rf "$tmp"
fi

say "Installing AUR packages (themes, icons, fonts, Chrome, VS Code)"
yay -S --needed $(list "$HERE/packages/aur.txt")

# ---------------------------------------------------------------- myshell
say "Building myshell"
cd "$HERE/myshell"
if [ -d build ]; then meson setup build --reconfigure -Dbuildtype=release -Db_lto=true >/dev/null
else meson setup build -Dbuildtype=release -Db_lto=true >/dev/null; fi
meson compile -C build
mkdir -p "$HOME/.local/bin"
install -m755 build/myshell "$HOME/.local/bin/myshell.new"
mv "$HOME/.local/bin/myshell.new" "$HOME/.local/bin/myshell" # atomic, even if it's running
cd "$HERE"

# ---------------------------------------------------------------- configs
# put <src> at <dest>, backing up whatever was there; @HOME@ becomes your home folder
place() {
    local src="$1" dest="$2"
    if [ -e "$dest" ] && ! cmp -s "$src" "$dest"; then
        mkdir -p "$BACKUP/$(dirname "${dest#$HOME/}")"
        mv "$dest" "$BACKUP/${dest#$HOME/}"
    fi
    mkdir -p "$(dirname "$dest")"
    sed "s#@HOME@#$HOME#g" "$src" > "$dest"
}

say "Installing configs (old ones go to $BACKUP)"
place "$HERE/config/hypr/hyprland.lua"  "$HOME/.config/hypr/hyprland.lua"
place "$HERE/config/hypr/hypridle.conf" "$HOME/.config/hypr/hypridle.conf"
place "$HERE/config/hypr/hyprlock.conf" "$HOME/.config/hypr/hyprlock.conf"
place "$HERE/config/foot/foot.ini"      "$HOME/.config/foot/foot.ini"
place "$HERE/config/fish/config.fish"   "$HOME/.config/fish/config.fish"
place "$HERE/config/starship.toml"      "$HOME/.config/starship.toml"
place "$HERE/config/mimeapps.list"      "$HOME/.config/mimeapps.list"
place "$HERE/config/kdeglobals"         "$HOME/.config/kdeglobals" # icon theme myshell reads
# keep a wallpaper you've already picked on this machine
[ -f "$HOME/.config/myshell/config" ] || place "$HERE/config/myshell/config" "$HOME/.config/myshell/config"

# GTK look without needing a running session: dark Adwaita-style theme, Bibata cursor
for v in 3.0 4.0; do
    mkdir -p "$HOME/.config/gtk-$v"
    cat > "$HOME/.config/gtk-$v/settings.ini" <<EOF
[Settings]
gtk-theme-name=adw-gtk3-dark
gtk-application-prefer-dark-theme=1
gtk-cursor-theme-name=Bibata-Modern-Classic
gtk-cursor-theme-size=24
gtk-font-name=Google Sans Flex 11
EOF
done
if [ -n "${DBUS_SESSION_BUS_ADDRESS:-}" ]; then
    gsettings set org.gnome.desktop.interface gtk-theme adw-gtk3-dark || true
    gsettings set org.gnome.desktop.interface color-scheme prefer-dark || true
    gsettings set org.gnome.desktop.interface cursor-theme Bibata-Modern-Classic || true
fi

# ---------------------------------------------------------------- fonts, wallpapers
say "Installing fonts (Google Sans Flex, Nunito)"
mkdir -p "$HOME/.local/share/fonts"
cp -r "$HERE/fonts/." "$HOME/.local/share/fonts/"
fc-cache -f >/dev/null

say "Copying wallpapers to ~/Pictures"
xdg-user-dirs-update 2>/dev/null || true
mkdir -p "$HOME/Pictures"
cp -n "$HERE/wallpapers/"* "$HOME/Pictures/" 2>/dev/null || true

# ---------------------------------------------------------------- services
say "Enabling system services"
sudo systemctl enable --now NetworkManager bluetooth power-profiles-daemon
systemctl --user enable --now pipewire.socket pipewire-pulse.socket wireplumber.service 2>/dev/null ||
    warn "Couldn't start the audio services now; they start on next login."

# ---------------------------------------------------------------- start on login
say "Starting Hyprland automatically on TTY1"
if ! grep -q 'start-hyprland' "$HOME/.bashrc" 2>/dev/null; then
    cat >> "$HOME/.bashrc" <<'EOF'

# myshell-setup: start Hyprland when logging in on TTY1
export PATH="$HOME/.local/bin:$PATH"
if [ -z "${WAYLAND_DISPLAY}" ] && [ "${XDG_VTNR}" -eq 1 ]; then
    exec start-hyprland
fi
EOF
else
    warn "~/.bashrc already starts Hyprland; left it alone."
fi
[ -f "$HOME/.bash_profile" ] || printf '[[ -f ~/.bashrc ]] && . ~/.bashrc\n' > "$HOME/.bash_profile"

say "Done"
cat <<EOF
  Log out and log in on TTY1 (or reboot); Hyprland and myshell start on their own.
  Tap Super for the panel, Super+/ for every shortcut, Super+W for wallpapers.
  Replaced configs were saved in: $BACKUP (if anything was replaced)
EOF
