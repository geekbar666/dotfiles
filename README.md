# dotfiles

Black & white Hyprland desktop on Debian 13: waybar bar with macOS-style menus, mako notifications,
fuzzel launcher, wob volume/brightness bar, hyprlock lock screen, foot terminal, fish + starship, yazi.
Every desktop keybind goes through one dispatcher script, `ds` (`~/.local/bin/ds`).

## Install
```sh
sudo apt install $(grep -v '^#' packages.txt)   # plus the hand-installed tools listed at the bottom of packages.txt
./install.sh                                    # copies everything into ~, backs up what it replaces
```

## What's here
| Path | What |
|---|---|
| `config/hypr/` | Hyprland (Lua config, Hyprland 0.55), hyprlock, hypridle, lock-screen scripts |
| `config/waybar/` | the bar: logo, app name, File/Edit/View/Window/Help, tray, Wi-Fi, Bluetooth, sound, battery, clock |
| `config/mako`, `wob`, `fuzzel` | notifications, volume bar, launcher |
| `config/foot`, `kitty`, `fish`, `starship.toml`, `yazi`, `ncspot` | terminal, shell, file manager, Spotify client |
| `config/xdg-desktop-portal*` | yazi as the file picker for every app's Open/Save dialog (via xdg-desktop-portal-termfilechooser) |
| `config/lite/` | System Preferences settings + keyboard shortcut cheat sheet |
| `local/bin/ds` | desktop dispatcher (keybinds, popups, menus) |
| `local/src/lite-tools/` | C sources for the black & white terminal popups (`*-tui`, `system-prefs`: Wi-Fi, Bluetooth, sound, calendar, run box, menus, settings) and `dsh` (fast Hyprland helper for `ds`). `install.sh` builds them into `~/.local/bin` |
| `local/bin/nm-applet-after-unlock` | starts nm-applet after the login lock, with its tray icon hidden |
| `local/share/applications/` | launchers for Helium, ncspot, yazi, task manager |
| `wallpapers/` | fish ASCII wallpaper |
| `etc/greetd/` | greetd login config (auto-login into Hyprland, then the lock screen); replace `YOUR_USER` |
| `etc/ramtune/` | RAM tuning for a 16 GB laptop: zram (zstd), swappiness, smaller kernel reserves, idle reclaim timer, journald cap, unused services/drivers off. Run the `step*.sh` / `install.sh` scripts with sudo; read them first |

Not included on purpose: Wi-Fi/VPN profiles, keyrings, browser profiles, shell history, fish universal
variables, app logins, and any downloaded binaries.

## License

MIT, see [LICENSE](LICENSE).
