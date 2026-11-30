#!/bin/sh
# Copies these dotfiles into $HOME. Anything it would overwrite is moved to ~/.dotfiles-backup-<date> first.
set -e
cd "$(dirname "$0")"
bak="$HOME/.dotfiles-backup-$(date +%Y%m%d-%H%M%S)"
put() {   # put <source in repo> <target>
    if [ -e "$2" ] || [ -L "$2" ]; then mkdir -p "$bak/$(dirname "${2#$HOME/}")"; mv "$2" "$bak/${2#$HOME/}"; fi
    mkdir -p "$(dirname "$2")"; cp -P "$1" "$2"
}
find config -type f | while read -r f; do put "$f" "$HOME/.$f"; done
find local -type f -o -type l | while read -r f; do put "$f" "$HOME/.$f"; done
chmod +x "$HOME"/.local/bin/* "$HOME"/.config/hypr/scripts/*.sh
make -C "$HOME/.local/src/lite-tools" install   # C popups + dsh helper (needs gcc + make)
mkdir -p "$HOME/Pictures/Wallpapers" "$HOME/Pictures/Screenshots"
cp -n wallpapers/* "$HOME/Pictures/Wallpapers/"
[ -d "$bak" ] && echo "Old files moved to $bak"
echo "Done. Log out and back in (or start Hyprland) to load everything."
