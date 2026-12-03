# Instructions for Claude: install these dotfiles on CachyOS

Written 2026-12-03 for the Claude Code session on the user's new CachyOS PC. Read all of this before changing anything.

## About the user
- Casual, short messages. Vague request → look around, work out the likely meaning and act; don't quiz them.
- Likes pure black (#000000), black & white UI, modern-macOS feel.
- **No passwordless sudo.** Give every sudo command as ONE line for them to paste (no `&&`; they use fish, chain with `; and` if needed). Never prefix commands with `! `.
- Their notes (Obsidian vault `~/claude` on the old laptop) won't be on this PC. If they want long-term memory here, set up the same idea: a `~/claude` vault with `Memory/Memory.md` + `Log/YYYY-MM-DD.md`.

## The machine
- CachyOS (Arch-based), installed 2026-12-03: **ext4** root, its own 4 GiB FAT32 EFI partition at `/boot`, **Limine** bootloader, dual-boot with Windows (Windows has its own small EFI partition: leave it alone).
- No browser was installed by the installer. Packages chosen: base-devel, common, CachyOS packages, CachyOS shell (fish).
- Desktop PC (the dotfiles came from a ThinkPad laptop: battery/keyboard-backlight bits may just do nothing; that's fine).

## What to install
This repo is a copy of a Debian 13 + Hyprland (0.55, **Lua config** `~/.config/hypr/hyprland.lua`) setup: litebar (own C bar), fuzzel, wob, hyprlock, foot (server mode), yazi, everything driven by `~/.local/bin/ds`.

Install it **with these three changes** the user asked for:

### 1. No Helium; Google Chrome instead
- Don't copy `local/bin/helium` or `local/share/applications/helium.desktop`.
- In `hyprland.lua`, change the Super+E bind from `helium --new-window` to `google-chrome-stable --new-window` (and the comment). Update `config/lite/shortcuts.txt` ("Browser (Chrome)").
- Install Chrome from the AUR: `paru -S google-chrome`. `config/mimeapps.list` already makes `google-chrome.desktop` the default browser.

### 2. Steam must work → turn X11 (Xwayland) back on
The setup had Xwayland disabled to save RAM. Undo that:
- `hyprland.lua`: `xwayland = { enabled = true }` (fix the comment too).
- `local/bin/hyprland-session` forces everything to Wayland. Keep the Electron/Qt/Firefox hints, but **remove `SDL_VIDEODRIVER=wayland`** (breaks lots of games) and change `GDK_BACKEND=wayland` to `GDK_BACKEND=wayland,x11`. Remove them from the `import-environment` line too.
- Packages: `xorg-xwayland`, `steam` (multilib is enabled on CachyOS by default; check `/etc/pacman.conf`), and the 32-bit Vulkan driver for the GPU: check with `lspci | grep -i vga`, then `lib32-vulkan-radeon` (AMD), `lib32-nvidia-utils` (NVIDIA; CachyOS's `chwd` normally set up the driver already) or `lib32-vulkan-intel` (Intel).
- Test: log in again, `echo $DISPLAY` shows `:0` or similar, `steam` opens.
- README.md is the user's own text ("x11 is disabled"): don't rewrite it, just mention it to them.

### 3. No Proton VPN
- Don't copy `local/bin/vpn-autoconnect`, `local/share/applications/proton-vpn-tui.desktop`.
- `hyprland.lua`: delete the `vpn-autoconnect` exec line (and its comment) in the `hyprland.start` block.
- `local/src/lite-tools/Makefile`: remove `vpn-tui` from `BIN` and the `vpn-state` install line. `local/bin/ds`: remove the `vpn)` line.
- Don't install any Proton packages; no kill switch.

## Other things to handle on Arch/CachyOS
- **Packages:** `packages.txt` has Debian names. Map them to Arch (check each with `pacman -Ss`, else AUR via `paru`). Roughly: `hyprland hyprlock hypridle xdg-desktop-portal-hyprland fuzzel wob foot kitty fish starship eza cliphist wl-clipboard grim slurp brightnessctl ydotool libnotify networkmanager bluez bluez-utils power-profiles-daemon wireplumber playerctl fastfetch btop socat greetd ttf-jetbrains-mono ttf-jetbrains-mono-nerd ttf-font-awesome yazi ncspot wofi wayland wayland-protocols fcft pixman libpng pkgconf python-pillow python-numpy`, wallpaper daemon `awww` (or `swww`), and the AUR `xdg-desktop-portal-termfilechooser` (hunkyburrito fork; yazi file picker).
  Skip `waybar` and `mako`: litebar replaced both.
- **Hyprland version:** the config is Lua, needs Hyprland ≥ 0.55 (`hyprctl version`). Arch is usually newer, so that should be fine.
- **Login:** the old setup used greetd (`etc/greetd/config.toml`, replace `YOUR_USER`; on Arch `agreety` is `/usr/bin/agreety`, not `/usr/sbin`) to auto-login into Hyprland, then hyprlock as the real login screen. CachyOS may have installed SDDM or another login manager: ask the user if they want greetd like before, then `sudo systemctl disable sddm` + `sudo systemctl enable greetd` (one command each).
- **Skip `etc/ramtune/`**: it's laptop/Debian RAM tuning (module blacklist for the ThinkPad, zram). CachyOS already sets up zram.
- **Skip** `local/bin/claude-desktop`, `claudewhip`, `local/share/claude-whip`, `rip-launcher` bits unless the user asks: they point at apps that aren't installed here.
- The ncspot search-tab patch (`local/src/ncspot-build.sh`) is optional; plain `ncspot` from pacman works.

## Install steps
1. `git clone https://github.com/geekbar666/dotfiles ~/dotfiles`
2. Make changes 1–3 above in the repo copy first (a branch or uncommitted edits; don't push without asking).
3. Install packages, then run `sh ~/dotfiles/install.sh` (it backs up anything it overwrites to `~/.dotfiles-backup-<date>`, copies configs, builds the C tools with `make`).
4. Remove any files from the excluded list that install.sh copied anyway (it copies the whole `local/` tree), e.g. `rm ~/.local/bin/helium ~/.local/bin/vpn-autoconnect ~/.local/share/applications/helium.desktop ~/.local/share/applications/proton-vpn-tui.desktop`.
5. Set fish as the login shell if it isn't (`chsh -s /usr/bin/fish`).
6. Log in to Hyprland and check: bar shows, Super+Q terminal, Super+E Chrome, Super+T yazi, Super+R run box, `ds` popups, Steam opens and a game starts.
7. Tell the user what worked and what didn't, plainly.
