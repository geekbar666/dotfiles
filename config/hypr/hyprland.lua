-- Minimal monochrome setup, Lua version of hyprland.conf (Hyprland 0.55+ reads this file and ignores hyprland.conf).
-- Edit this file and reload with Super+Shift+R.
local mainMod  = "SUPER"
local terminal = "sh -c 'footclient -N || foot'"   -- foot server (instant windows); falls back to plain foot
local menu     = "wofi --show drun"

hl.monitor({ output = "", mode = "preferred", position = "auto", scale = 1 })

hl.on("hyprland.start", function()
    -- hyprlock is the login screen: SDDM auto-logs in, then this locks the session right away
    hl.exec_cmd("ds login-lock")
    -- Proton VPN at login (2026-12-03): waits for unlock, connects; off unless ~/.config/lite/vpn-autoconnect exists (vpn-tui toggles it). Undo: delete line
    hl.exec_cmd("~/.local/bin/vpn-autoconnect")
    -- nm-applet removed 2026-11-29 (all Wi-Fi passwords stored in NetworkManager; bar menu = ds wifi). Undo: uncomment
    -- hl.exec_cmd("sh ~/.local/bin/nm-applet-after-unlock")
    -- video wallpaper: 1080p30 H.264, hardware-decoded (VA-API), muted, looping.
    -- wallpaper-autopause pauses it while the visible workspace has a tiled window (floating-only keeps it playing)
    -- disabled: plain black background instead (see misc.background_color)
    -- hl.exec_cmd("mpvpaper -o 'no-audio loop hwdec=auto panscan=1.0 input-ipc-server=$XDG_RUNTIME_DIR/mpvpaper.sock' '*' ~/Pictures/Wallpapers/spinning-apple/apple-1080p-h264.mp4")
    -- hl.exec_cmd("~/.local/bin/wallpaper-autopause")
end)

hl.config({
    input = {
        kb_layout    = "us",
        follow_mouse = 1,
        sensitivity  = 0,
    },
    general = {
        gaps_in     = 0,
        gaps_out    = 0,
        border_size = 0,   -- no window borders (2026-11-29; was 1, colour rgb(303030))
        col = {
            active_border   = "rgb(303030)",
            inactive_border = "rgb(303030)",
        },
        layout = "dwindle",
    },
    decoration = {
        rounding         = 0,
        active_opacity   = 1,
        inactive_opacity = 1,
        shadow = {
            enabled      = false,
            range        = 10,
            render_power = 3,
            color        = "rgba(00000088)",
        },
        -- blur off 2026-11-29 (saves memory; bar/popups are solid black). Undo: hyprland.lua.bak-blur
        blur = {
            enabled  = false,
            size     = 8,
            passes   = 2,
            vibrancy = 0,
        },
    },
    misc = {
        -- lets a restarted hyprlock take over the lock if it ever dies
        allow_session_lock_restore = true,
        -- plain black desktop, no anime logo / splash text
        background_color         = "rgb(000000)",
        disable_hyprland_logo    = true,
        disable_splash_rendering = true,
    },
    -- Xwayland off 2026-11-29 to save RAM: X11-only apps (Steam, Wine, Ghidra) won't open. Undo: enabled = true
    xwayland = {
        enabled = false,
    },
})

-- No zoom-in animation when the screen comes up at login (2026-11-30). Undo: delete this line (backup hyprland.lua.bak-loginanim)
hl.animation({ leaf = "monitorAdded", enabled = false })

hl.bind(mainMod .. " + Q", hl.dsp.exec_cmd(terminal))
hl.bind(mainMod .. " + E", hl.dsp.exec_cmd("helium --new-window"))  -- Helium browser
hl.bind(mainMod .. " + T",      hl.dsp.exec_cmd("~/.local/bin/yazi-fm"))   -- yazi file manager (remove line to undo)
hl.bind(mainMod .. " + R", hl.dsp.exec_cmd("ds run"))  -- Win+R style Run box
hl.bind(mainMod .. " + D", hl.dsp.exec_cmd(menu))
hl.bind(mainMod .. " + C", hl.dsp.window.close())
hl.bind(mainMod .. " + M", hl.dsp.exit())
hl.bind(mainMod .. " + V", hl.dsp.window.float({ action = "toggle" }))
hl.bind(mainMod .. " + F", hl.dsp.window.fullscreen({ mode = "fullscreen", action = "toggle" }))
hl.bind(mainMod .. " + SHIFT + R", hl.dsp.exec_cmd("hyprctl reload"))

-- ThinkPad special keys: volume, mic mute, brightness, keyboard light, Wi-Fi.
hl.bind("XF86AudioRaiseVolume",  hl.dsp.exec_cmd("wpctl set-volume -l 1.5 @DEFAULT_AUDIO_SINK@ 5%+ && ds osd volume"), { locked = true, repeating = true })
hl.bind("XF86AudioLowerVolume",  hl.dsp.exec_cmd("wpctl set-volume @DEFAULT_AUDIO_SINK@ 5%- && ds osd volume"), { locked = true, repeating = true })
hl.bind("XF86AudioMute",         hl.dsp.exec_cmd("wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle && ds osd volume"), { locked = true })
hl.bind("XF86AudioMicMute",      hl.dsp.exec_cmd("wpctl set-mute @DEFAULT_AUDIO_SOURCE@ toggle && ds osd mic"), { locked = true })
hl.bind("XF86MonBrightnessUp",   hl.dsp.exec_cmd("brightnessctl -q set 5%+ && ds osd brightness"), { locked = true, repeating = true })
hl.bind("XF86MonBrightnessDown", hl.dsp.exec_cmd("brightnessctl -q -n1 set 5%- && ds osd brightness"), { locked = true, repeating = true })
hl.bind("XF86KbdLightOnOff",     hl.dsp.exec_cmd("toggle-keyboard-backlight"))
hl.bind("XF86KbdBrightnessUp",   hl.dsp.exec_cmd("brightnessctl -d tpacpi::kbd_backlight set 1+"))
hl.bind("XF86KbdBrightnessDown", hl.dsp.exec_cmd("brightnessctl -d tpacpi::kbd_backlight set 1-"))
hl.bind("XF86WLAN",              hl.dsp.exec_cmd("toggle-wifi"))
hl.bind("XF86Favorites",         hl.dsp.exec_cmd("wofi --show drun"))

hl.bind(mainMod .. " + left",  hl.dsp.focus({ direction = "left" }))
hl.bind(mainMod .. " + right", hl.dsp.focus({ direction = "right" }))
hl.bind(mainMod .. " + up",    hl.dsp.focus({ direction = "up" }))
hl.bind(mainMod .. " + down",  hl.dsp.focus({ direction = "down" }))
hl.bind(mainMod .. " + SHIFT + S", hl.dsp.exec_cmd("ds screenshot"))

-- Resize the focused window with Super+S, then the arrow keys; Esc or Enter exits.
hl.bind(mainMod .. " + S", hl.dsp.submap("resize"))
hl.define_submap("resize", function()
    hl.bind("left",  hl.dsp.window.resize({ x = -20, y = 0,   relative = true }), { repeating = true })
    hl.bind("right", hl.dsp.window.resize({ x = 20,  y = 0,   relative = true }), { repeating = true })
    hl.bind("up",    hl.dsp.window.resize({ x = 0,   y = -20, relative = true }), { repeating = true })
    hl.bind("down",  hl.dsp.window.resize({ x = 0,   y = 20,  relative = true }), { repeating = true })
    hl.bind(mainMod .. " + V", hl.dsp.window.float({ action = "toggle" }))
    hl.bind(mainMod .. " + SHIFT + S", hl.dsp.exec_cmd("ds screenshot"))
    hl.bind("escape", hl.dsp.submap("reset"))
    hl.bind("return", hl.dsp.submap("reset"))
end)

for i = 1, 5 do
    hl.bind(mainMod .. " + " .. i,         hl.dsp.focus({ workspace = i }))
    hl.bind(mainMod .. " + SHIFT + " .. i, hl.dsp.window.move({ workspace = i }))
end
hl.bind(mainMod .. " + mouse_down", hl.dsp.focus({ workspace = "e+1" }))
hl.bind(mainMod .. " + mouse_up",   hl.dsp.focus({ workspace = "e-1" }))
hl.bind(mainMod .. " + mouse:272", hl.dsp.window.drag(),   { mouse = true })
hl.bind(mainMod .. " + mouse:273", hl.dsp.window.resize(), { mouse = true })


-- Desktop keybinds go through `ds` (~/.local/bin/ds): waybar + mako + fuzzel + wob + hyprlock
hl.bind(mainMod .. " + SHIFT + V", hl.dsp.exec_cmd("ds clipboard"))
hl.bind(mainMod .. " + period", hl.dsp.exec_cmd("ds emoji"))
hl.bind(mainMod .. " + SPACE",  hl.dsp.exec_cmd("ds bar-toggle"))   -- hide / show the top bar
hl.bind(mainMod .. " + SHIFT + SPACE", hl.dsp.exec_cmd("ds launcher"))
hl.bind("ALT + TAB",            hl.dsp.exec_cmd("ds switcher"))
hl.bind(mainMod .. " + TAB",       hl.dsp.exec_cmd("~/.local/bin/claudewhip"))   -- toggle the claude-whip overlay (2026-11-30); Tab also puts it away
hl.bind("CTRL + ALT + W",       hl.dsp.exec_cmd("ds wallpapers"))
hl.bind("Print",                hl.dsp.exec_cmd("ds screenshot"))
hl.bind(mainMod .. " + L",      hl.dsp.exec_cmd("ds lock"))

-- autostart: bar, notifications, volume bar, idle, clipboard, wallpaper
hl.on("hyprland.start", function()
    hl.exec_cmd("ds start")
end)

-- Desktop blur rules disabled 2026-11-29 (blur is off, surfaces are solid black)
-- hl.layer_rule({ name = "lite-waybar", match = { namespace = "waybar" },        blur = true, ignore_alpha = 0.1 })
-- hl.layer_rule({ name = "lite-mako",   match = { namespace = "notifications" }, blur = true, ignore_alpha = 0.1 })
-- hl.layer_rule({ name = "lite-fuzzel", match = { namespace = "launcher" },      blur = true, ignore_alpha = 0.1 })
-- hl.layer_rule({ name = "lite-wob",    match = { namespace = "wob" },           blur = true, ignore_alpha = 0.1 })
hl.layer_rule({ name = "litebar-noanim", match = { namespace = "^waybar$" }, no_anim = true })   -- litebar animates itself (slides with desktops, 2026-12-02); Hyprland's layer fade would fight it
hl.window_rule({ name = "lite-popup", match = { class = "^ds-popup$" }, float = true, animation = "slide top" })   -- size from foot -W; position set per click by `ds` (rule "ds-popup-pos")
hl.window_rule({ name = "run-popup", match = { class = "^ds-popup$", title = "^ds:run-tui$" }, animation = "popin 85%" })   -- Super+R Run box opens in the middle: pop in from the centre instead of sliding from the top (2026-11-30)
hl.window_rule({ name = "file-picker", match = { class = "^file-picker$" }, float = true })   -- yazi as a file picker (telegram-tui's + button); size from foot -W
hl.window_rule({ name = "colour-picker", match = { class = "^(zenity|org.gnome.Zenity)$" }, float = true })   -- lite-theme pick (System Preferences › Appearance), 2026-11-30
hl.window_rule({ name = "claude-whip", match = { class = "^claude-whip$" }, float = true, move = "0 0", size = "1920 1080", pin = true, border_size = 0, no_shadow = true, no_blur = true, rounding = 0, no_anim = true })   -- ~/claude-whip overlay: full screen, above everything (2026-11-30)
hl.window_rule({ name = "wine-opaque", match = { class = "(?i).*\\.exe$" }, opaque = true, force_rgbx = true })   -- Wine games (Wayland driver) showed see-through parts: draw *.exe windows fully opaque and ignore their alpha (= as if black behind) (2026-12-01). Remove line to undo

-- Lid closed = screen off, opened = on (2026-11-30). Normally the laptop suspends anyway; when litebar keeps it
-- awake (Spotify on Bluetooth headphones) this makes sure the screen still turns off. Undo: delete these two lines.
hl.bind("switch:on:Lid Switch",  hl.dsp.dpms({ action = "off" }), { locked = true })
hl.bind("switch:off:Lid Switch", hl.dsp.dpms({ action = "on" }),  { locked = true })
