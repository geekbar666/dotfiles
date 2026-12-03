/* system-prefs: System Preferences for the lite desktop, yazi-style, black & white (C rewrite 2026-11-29).
 * Three columns like yazi (sections | settings | values). Settings apply right away.
 * Live values (volume, Wi-Fi, ...) load in the background, so the window never waits on nmcli / wpctl.
 * Saved prefs: ~/.config/lite/prefs.json (re-applied at login by `system-prefs --apply`).
 * Usage: system-prefs [section]      system-prefs --apply */
#include "lt.h"
#include <dirent.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <math.h>

static char HOME_[1024], PREFS[1100], WAYBAR[1100], WAYBAR_CSS[1100], HYPRIDLE[1100], WALLS[1100], EE_OUT[1100], EE_IN[1100];

/* ------------------------------------------------------------------ prefs */
enum { P_REPRATE, P_REPDELAY, P_MSENS, P_MNAT, P_TPNAT, P_TPTAP, P_TPDWT, P_TPSCROLL, P_NIGHTON, P_NIGHTTEMP,
       P_CLOCK24, P_SHOWDATE, P_SHOWSEC, P_BATPCT, P_LOCKMIN, P_SCREENOFF, P_BARFONT, P_BAROPACITY, P_BARAUTOHIDE, P_BARANIM, P_BARPRESUMED, P_BARAPPEAR, P_BARAPPEARMS, P_BARAPPEARCURVE, P_WSANIM, P_WSMS, P_WSCURVE, P_BARPOPHALF, P_POPCLOSEMS, P_POPOPENMS, P_BARPOS, NP };
static const char *pkey[NP] = { "kbRepeatRate", "kbRepeatDelay", "mouseSens", "mouseNatural", "tpNatural", "tpTap", "tpDwt", "tpScroll",
    "nightOn", "nightTemp", "clock24h", "showDate", "showSeconds", "batteryPct", "lockMin", "screenOffMin", "barFont", "barOpacity", "barAutoHide", "barAnim", "barPresumedOff", "barAppear", "barAppearMs", "barAppearCurve", "wsAnim", "wsMs", "wsCurve", "barPopHalf", "popupCloseMs", "popupOpenMs", "barPos" };
enum { PT_INT, PT_FLOAT, PT_BOOL };
static const int ptype[NP] = { PT_INT, PT_INT, PT_FLOAT, PT_BOOL, PT_BOOL, PT_BOOL, PT_BOOL, PT_FLOAT, PT_BOOL, PT_INT,
    PT_BOOL, PT_BOOL, PT_BOOL, PT_BOOL, PT_INT, PT_INT, PT_INT, PT_INT, PT_BOOL, PT_INT, PT_BOOL, PT_INT, PT_INT, PT_INT, PT_INT, PT_INT, PT_INT, PT_BOOL, PT_INT, PT_INT, PT_INT };
static double P[NP] = { 35, 250, 0.0, 0, 0, 1, 0, 1.0, 0, 4000, 0, 1, 0, 1, 10, 11, 15, 100, 0, 0, 0, 2, 250, 0, 0, 400, 0, 0, 230, 230, 0 };
static Str extra;   /* keys we don't know, kept as raw JSON text */

static void prefs_cb(void *ctx, char path[][128], int d, const char *v, int s) {
    (void)ctx;
    if (d != 1) return;
    for (int i = 0; i < NP; i++) if (!strcmp(path[0], pkey[i])) {
        if (!strcmp(v, "true")) P[i] = 1; else if (!strcmp(v, "false")) P[i] = 0; else P[i] = atof(v);
        return;
    }
    sprintf_(&extra, ",\n  \"%s\": ", path[0]);
    if (s) { sputs(&extra, "\""); for (const char *c = v; *c; c++) { if (*c == '"' || *c == '\\') sputs(&extra, "\\"); sadd(&extra, c, 1); } sputs(&extra, "\""); }
    else sputs(&extra, v);
}
static void load_prefs(void) { char *t = slurp(PREFS); if (t) { json_walk(t, prefs_cb, NULL); free(t); } }
static void save_prefs(void) {
    char dir[1100]; snapf(dir, sizeof dir, "%s/.config/lite", HOME_); mkdir(dir, 0755);
    Str o = {0}; sputs(&o, "{");
    for (int i = 0; i < NP; i++) {
        sprintf_(&o, "%s\n  \"%s\": ", i ? "," : "", pkey[i]);
        if (ptype[i] == PT_BOOL) sputs(&o, P[i] ? "true" : "false");
        else if (ptype[i] == PT_INT) sprintf_(&o, "%d", (int)P[i]);
        else { char f[32]; snapf(f, sizeof f, "%.10g", P[i]); if (!strpbrk(f, ".e")) strcat(f, ".0"); sputs(&o, f); }
    }
    if (extra.s) sputs(&o, extra.s);
    sputs(&o, "\n}");
    spit(PREFS, o.s); free(o.s);
}

/* ------------------------------------------------------------------ apply */
static const char *lb(double v) { return v ? "true" : "false"; }
static void apply_input(void) {
    hyprf("eval hl.config({ input = { repeat_rate = %d, repeat_delay = %d, sensitivity = %.2f, natural_scroll = %s, "
          "touchpad = { natural_scroll = %s, tap_to_click = %s, disable_while_typing = %s, scroll_factor = %.2f } } })",
          (int)P[P_REPRATE], (int)P[P_REPDELAY], P[P_MSENS], lb(P[P_MNAT]), lb(P[P_TPNAT]), lb(P[P_TPTAP]), lb(P[P_TPDWT]), P[P_TPSCROLL]);
}
/* desktop switch animation (2026-12-02): Hyprland's "workspaces" animation, set live with hl.animation (also at login
 * via --apply); litebar re-reads it on SIGUSR2 so the bar moves the same way */
static const char *WSSTYLE[] = { "slide", "slidevert", "fade", "slidefade 20%", "slidefadevert 20%", "slide" };
static void apply_ws(void) {
    int a = (int)P[P_WSANIM]; if (a < 0 || a > 5) a = 0;
    double sp = P[P_WSMS] / 100.0; if (sp < 0.1) sp = 0.1;
    hyprf("eval hl.animation({ leaf = \"workspaces\", enabled = %s, speed = %.2f, bezier = \"%s\", style = \"%s\" })",
          a == 5 ? "false" : "true", sp, P[P_WSCURVE] ? "linear" : "default", WSSTYLE[a]);
    free(RUN(0, 5000, NULL, "pkill", "-SIGUSR2", "-x", "litebar"));
}
static void apply_night(void) {
    free(RUN(0, 5000, NULL, "pkill", "-x", "hyprsunset"));
    if (P[P_NIGHTON]) { char t[16]; snapf(t, sizeof t, "%d", (int)P[P_NIGHTTEMP]); BG("hyprsunset", "-t", t); }
}
/* replace the value of the first `"key": "..."` found in [from, to) */
static void repl_str(Str *t, size_t from, size_t to, const char *key, const char *val) {
    char pat[128]; snapf(pat, sizeof pat, "\"%s\": \"", key);
    char *s = t->s + from, *e = t->s + to, *p = s;
    while ((p = strstr(p, pat)) && p < e) {
        char *v = p + strlen(pat), *q = v;
        while (*q && *q != '"') { if (*q == '\\' && q[1]) q++; q++; }
        if (q >= e) return;
        Str o = {0}; sadd(&o, t->s, v - t->s); sputs(&o, val); sputs(&o, q);
        free(t->s); *t = o; return;
    }
}
static void apply_bar(void) {
    char *txt = slurp(WAYBAR); if (!txt) return;
    Str t = { txt, strlen(txt), strlen(txt) + 1 };
    char tm[64], fmt[128];
    snapf(tm, sizeof tm, "%s%s%s", P[P_CLOCK24] ? "%H:%M" : "%I:%M", P[P_SHOWSEC] ? ":%S" : "", P[P_CLOCK24] ? "" : " %p");
    snapf(fmt, sizeof fmt, "{:%s%s}", P[P_SHOWDATE] ? "%a %d %b  " : "", tm);
    char *c = strstr(t.s, "\"clock\": {");
    if (c) {
        size_t cs = c - t.s; char *ce = strstr(c, "\n    }"); size_t cend = ce ? (size_t)(ce - t.s) : t.n;
        repl_str(&t, cs, cend, "format", fmt);
        c = t.s + cs;
        const char *iv = "\n        \"interval\": 1,";
        char *has = strstr(c, iv); int near = has && has - c < 40;
        if (P[P_SHOWSEC] && !near) {
            Str o = {0}; sadd(&o, t.s, cs + 10); sputs(&o, iv); sputs(&o, t.s + cs + 10); free(t.s); t = o;
        } else if (!P[P_SHOWSEC] && near && has == c + 10) {
            Str o = {0}; sadd(&o, t.s, cs + 10); sputs(&o, has + strlen(iv)); free(t.s); t = o;
        }
    }
    const char *pct = P[P_BATPCT] ? " {capacity}%" : "", *bolt = " \xef\x83\xa7";   /* U+F0E7 */
    char *b = strstr(t.s, "\"battery\": {");
    if (b) {
        size_t bs = b - t.s; char v[128];
        char *be = strstr(b, "\n    }"); size_t bend = be ? (size_t)(be - t.s) : t.n;
#define BREPL(key, val) do { char *bb = strstr(t.s + bs, "\n    }"); bend = bb ? (size_t)(bb - t.s) : t.n; repl_str(&t, bs, bend, key, val); } while (0)
        snapf(v, sizeof v, "{icon}%s", pct); BREPL("format", v); BREPL("format-full", v);
        snapf(v, sizeof v, "{icon}%s%s", bolt, pct); BREPL("format-charging", v); BREPL("format-plugged", v);
        (void)bend;
    }
    spit(WAYBAR, t.s); free(t.s);
    free(RUN(0, 5000, NULL, "pkill", "-SIGUSR2", "-x", "waybar"));
    free(RUN(0, 5000, NULL, "pkill", "-SIGUSR2", "-x", "litebar"));   /* litebar re-reads these files */
}
static void apply_bar_font(void) {
    char *css = slurp(WAYBAR_CSS); if (!css) return;
    for (char *p = css; (p = strchr(p, '*')); p++) {   /* first `* { ... font-size: Npx` */
        char *q = p + 1; while (isspace((unsigned char)*q)) q++;
        if (*q != '{') continue;
        char *end = strchr(q, '}'), *f = strstr(q, "font-size:");
        if (!f || (end && f > end)) continue;
        char *n = f + 10; while (isspace((unsigned char)*n)) n++;
        char *ne = n; while (isdigit((unsigned char)*ne) || *ne == '.') ne++;
        if (!starts(ne, "px")) continue;
        Str o = {0}; sadd(&o, css, n - css); sprintf_(&o, "%d", (int)P[P_BARFONT]); sputs(&o, ne);
        spit(WAYBAR_CSS, o.s); free(o.s);
        break;
    }
    free(css);
    char *lb = RUN(0, 5000, NULL, "pgrep", "-x", "litebar");
    if (lb && *lb) free(RUN(0, 5000, NULL, "pkill", "-SIGUSR2", "-x", "litebar"));   /* litebar reloads the font live */
    else { free(RUN(0, 5000, NULL, "pkill", "-x", "waybar")); BG("waybar"); }   /* full restart: quick reload doesn't re-apply fonts */
    free(lb);
}
static void apply_idle(void) {
    char d[16]; time_t now = time(NULL); strftime(d, sizeof d, "%Y-%m-%d", localtime(&now));
    Str o = {0};
    sprintf_(&o, "# Lite desktop idle, written by system-prefs (%s)\ngeneral {\n    lock_cmd = pidof hyprlock || hyprlock\n"
                 "    before_sleep_cmd = loginctl lock-session\n    after_sleep_cmd = hyprctl dispatch 'hl.dsp.dpms({ action = \"on\" })'\n}\n", d);
    if (P[P_LOCKMIN]) sprintf_(&o, "listener {\n    timeout = %d\n    on-timeout = loginctl lock-session\n}\n", (int)P[P_LOCKMIN] * 60);
    if (P[P_SCREENOFF]) sprintf_(&o, "listener {\n    timeout = %d\n    on-timeout = hyprctl dispatch 'hl.dsp.dpms({ action = \"off\" })'\n"
                                     "    on-resume = hyprctl dispatch 'hl.dsp.dpms({ action = \"on\" })'\n}\n", (int)P[P_SCREENOFF] * 60);
    spit(HYPRIDLE, o.s); free(o.s);
    free(RUN(0, 5000, NULL, "pkill", "-x", "hypridle")); BG("hypridle");
}
static void apply_pref(int k) {
    switch (k) {
    case P_NIGHTON: case P_NIGHTTEMP: apply_night(); break;
    case P_CLOCK24: case P_SHOWDATE: case P_SHOWSEC: case P_BATPCT: apply_bar(); break;
    case P_BARFONT: apply_bar_font(); break;
    case P_WSANIM: case P_WSMS: case P_WSCURVE: apply_ws(); break;
    case P_BAROPACITY: case P_BARAUTOHIDE: case P_BARANIM: case P_BARPRESUMED: case P_BARAPPEAR: case P_BARAPPEARMS: case P_BARAPPEARCURVE: case P_BARPOPHALF: case P_POPCLOSEMS: case P_BARPOS: free(RUN(0, 5000, NULL, "pkill", "-SIGUSR2", "-x", "litebar")); break;   /* litebar re-reads prefs.json */
    case P_LOCKMIN: case P_SCREENOFF: apply_idle(); break;
    default: apply_input();
    }
}

/* ------------------------------------------------------------------ items */
enum { T_BOOL, T_ENUM, T_INT, T_FLOAT, T_ACTION, T_INFO };
typedef struct { int ok; double n; char s[256]; } Val;
typedef struct Item {
    const char *label, *desc; int type;
    double lo, hi, st;           /* int / float range */
    char **opts; int nopts;      /* enum (strings) */
    const double *nopt; int nnopt; /* enum (numbers) */
    int pref;                    /* -1 or P_* (value lives in prefs) */
    const char *get;             /* shell command for live values (parsed by parse()) */
    int gid;                     /* parser id */
    int sid;                     /* setter / action id */
    /* live value cache */
    Val v; long long t; Job job;
} Item;
typedef struct { const char *name; Item *it; int n; } Section;
static Section S[16]; static int NS;

enum { G_NONE, G_WIFION, G_WIFINAME, G_BTON, G_VOL, G_MUTE, G_BRIGHT, G_POWER, G_WALL, G_EE, G_DND, G_TEXT };
enum { A_NONE, A_LOCK, A_SLEEP, A_LOGOUT, A_RESTART, A_SHUTDOWN, A_WIFI_TUI, A_NMTUI, A_BT_TUI, A_SOUND_TUI, A_BARTOGGLE, A_CLEARNOTIF,
       S_WIFI, S_BT, S_OUTVOL, S_OUTMUTE, S_INVOL, S_INMUTE, S_EE, S_BRIGHT, S_POWER, S_WALL, S_DND,
       S_THEME, A_PICK_BG, A_PICK_FG, A_PICK_SOFT, A_PICK_DIM, A_PICK_LINE };

static char **list_dir(const char *dir, const char *const exts[], int strip, int *n) {
    DIR *d = opendir(dir); *n = 0; if (!d) return NULL;
    char **o = xmalloc(sizeof(char *) * 512); struct dirent *e;
    while ((e = readdir(d)) && *n < 512) {
        const char *dot = strrchr(e->d_name, '.'); if (!dot || e->d_name[0] == '.') continue;
        int ok = 0; for (int i = 0; exts[i]; i++) ok |= !strcasecmp(dot + 1, exts[i]);
        if (!ok) continue;
        o[*n] = xstrdup(e->d_name); if (strip) *strrchr(o[*n], '.') = 0; (*n)++;
    }
    closedir(d);
    for (int i = 1; i < *n; i++) for (int j = i; j > 0 && strcmp(o[j - 1], o[j]) > 0; j--) { char *t = o[j]; o[j] = o[j - 1]; o[j - 1] = t; }
    return o;
}
static Item mk(const char *label, int type, const char *desc) { Item i; memset(&i, 0, sizeof i); i.label = label; i.type = type; i.desc = desc; i.pref = -1; return i; }
static Item act(const char *label, int sid, const char *desc) { Item i = mk(label, T_ACTION, desc); i.sid = sid; return i; }
static Item live(const char *label, int type, const char *get, int gid, int sid, const char *desc) { Item i = mk(label, type, desc); i.get = get; i.gid = gid; i.sid = sid; return i; }
static Item pref(const char *label, int type, int p, const char *desc) { Item i = mk(label, type, desc); i.pref = p; return i; }
static Item range(Item i, double lo, double hi, double st) { i.lo = lo; i.hi = hi; i.st = st; return i; }
static Section sec(const char *name, int n, Item *src) { Section s = { name, xmalloc(sizeof(Item) * (n ? n : 1)), n }; memcpy(s.it, src, sizeof(Item) * n); return s; }
#define SEC(name, ...) do { Item _t[] = { __VA_ARGS__ }; S[NS++] = sec(name, sizeof _t / sizeof *_t, _t); } while (0)
static const double LOCKS[] = { 0, 5, 10, 15, 30, 60 }, OFFS[] = { 0, 5, 10, 11, 15, 30, 60 };
static char *BANIMS[] = { "Window", "Offset" };
static char *BPOS[] = { "Top", "Bottom", "Left", "Right" };   /* index = barPos (2026-12-03) */
static char *BAPPEAR[] = { "None", "Fade", "Slide down" };   /* index = barAppear */
static char *CURVES[] = { "Eased", "Linear" };   /* index = barAppearCurve / wsCurve */
static char *WSANIMS[] = { "Slide", "Slide vertical", "Fade", "Slide + fade", "Slide + fade vertical", "None" };   /* index = wsAnim */   /* index = barAnim in prefs.json */
static char *PMODES[] = { "power-saver", "balanced", "performance" };

static void build(void) {
    SEC("Power", act("Lock", A_LOCK, "Lock the screen."), act("Sleep", A_SLEEP, "Suspend the laptop."),
        act("Log Out", A_LOGOUT, "End the session (back to the lock screen)."), act("Restart", A_RESTART, "Restart the laptop."),
        act("Shut Down", A_SHUTDOWN, "Turn the laptop off."));
    SEC("Wi-Fi", live("Wi-Fi", T_BOOL, "nmcli -t radio wifi", G_WIFION, S_WIFI, "Turn the Wi-Fi radio on or off."),
        live("Network", T_INFO, "nmcli -t -f ACTIVE,SSID dev wifi | grep '^yes:' | head -1 | cut -d: -f2-", G_WIFINAME, 0, "The network you are connected to."),
        act("Networks…", A_WIFI_TUI, "Pick a network (opens here)."), act("Advanced (nmtui)…", A_NMTUI, "Edit connections, work/school logins, VPN."));
    SEC("Bluetooth", live("Bluetooth", T_BOOL, "bluetoothctl show", G_BTON, S_BT, "Turn Bluetooth on or off."),
        act("Devices…", A_BT_TUI, "Pair and connect devices (opens here)."));
    int no = 0, ni = 0; static const char *const js[] = { "json", NULL };
    char **eo = list_dir(EE_OUT, js, 1, &no), **ei = list_dir(EE_IN, js, 1, &ni);
    Item spk = live("Speaker effects", T_ENUM, "easyeffects -s output", G_EE, S_EE, "EasyEffects preset for the speakers."); spk.opts = eo; spk.nopts = no;
    Item mic = live("Mic effects", T_ENUM, "easyeffects -s input", G_EE, S_EE, "EasyEffects preset for the microphone."); mic.opts = ei; mic.nopts = ni;
    SEC("Sound", range(live("Output volume", T_INT, "wpctl get-volume @DEFAULT_AUDIO_SINK@", G_VOL, S_OUTVOL, "Speaker / headphone volume. Up to 150%."), 0, 150, 5),
        live("Mute output", T_BOOL, "wpctl get-volume @DEFAULT_AUDIO_SINK@", G_MUTE, S_OUTMUTE, "Silence the speakers."),
        range(live("Input volume", T_INT, "wpctl get-volume @DEFAULT_AUDIO_SOURCE@", G_VOL, S_INVOL, "Microphone level."), 0, 100, 5),
        live("Mute microphone", T_BOOL, "wpctl get-volume @DEFAULT_AUDIO_SOURCE@", G_MUTE, S_INMUTE, "Turn the mic off."),
        spk, mic, act("Mixer…", A_SOUND_TUI, "Per-app volumes and devices (opens here)."));
    SEC("Display", range(live("Brightness", T_INT, "brightnessctl -m", G_BRIGHT, S_BRIGHT, "Screen brightness."), 5, 100, 5),
        pref("Night light", T_BOOL, P_NIGHTON, "Warmer colours (hyprsunset)."),
        range(pref("Night light warmth (K)", T_INT, P_NIGHTTEMP, "Lower = warmer."), 2500, 6500, 250));
    Item pm = live("Power mode", T_ENUM, "powerprofilesctl get", G_POWER, S_POWER, "power-saver gives the longest battery life."); pm.opts = PMODES; pm.nopts = 3;
    SEC("Battery", pm, pref("Show percentage", T_BOOL, P_BATPCT, "Battery % in the bar."));
    static const char *const im[] = { "png", "jpg", "jpeg", "webp", "gif", NULL }; int nw = 0;
    Item wp = live("Wallpaper", T_ENUM, "awww query", G_WALL, S_WALL, "Pictures in ~/Pictures/Wallpapers."); wp.opts = list_dir(WALLS, im, 0, &nw); wp.nopts = nw;
    SEC("Wallpaper", wp);
    /* Appearance (2026-11-30): lite-theme sets the colours of the terminal, bar, popups, launcher, OSD, lock screen, yazi */
    char th_dir[1100]; snapf(th_dir, sizeof th_dir, "%s/.config/lite/themes", HOME_);
    static const char *const thx[] = { "theme", NULL }; int nt = 0;
    Item th = live("Theme", T_ENUM, "sed -n 's/^name=//p' ~/.config/lite/theme.conf", G_TEXT, S_THEME, "Colours of the terminal, top bar, popups, launcher, volume bar, lock screen and yazi."); th.opts = list_dir(th_dir, thx, 1, &nt); th.nopts = nt;
#define PICK(lbl, role, id, d) ({ Item _i = act(lbl, id, d " Opens a colour picker; changing a colour switches to the Custom theme."); _i.get = "sed -n 's/^" role "=/#/p' ~/.config/lite/theme.conf"; _i.gid = G_TEXT; _i; })
    SEC("Appearance", th, PICK("Background", "bg", A_PICK_BG, "The blacks."), PICK("Text", "fg", A_PICK_FG, "The whites: main text."),
        PICK("Soft text", "soft", A_PICK_SOFT, "Secondary text."), PICK("Dim", "dim", A_PICK_DIM, "Frames, hints, greyed text."),
        PICK("Lines", "line", A_PICK_LINE, "Borders and muted icons."));
    Item banim = pref("Animation", T_ENUM, P_BARANIM, "How the bar comes back (with Hide with tiled windows). Window: it slides in with the desktop you switch to, like part of it. Offset: it appears once the desktop switch animation has finished. Either way it disappears instantly when a tiled window takes the desktop."); banim.opts = BANIMS; banim.nopts = 2;
    Item bapp = pref("Appear animation", T_ENUM, P_BARAPPEAR, "How the bar shows up on the same desktop: Super+Space, or when the last tiled window closes. Fade in, or slide down from the top like the bar popups. Desktop switches use Animation."); bapp.opts = BAPPEAR; bapp.nopts = 3;
    Item bcurve = pref("Appear curve", T_ENUM, P_BARAPPEARCURVE, "Eased: starts fast and settles. Linear: the same speed the whole way."); bcurve.opts = CURVES; bcurve.nopts = 2;
    Item wsa = pref("Switch animation", T_ENUM, P_WSANIM, "How desktops change (Super+1, 2, 3...). The menu bar moves the same way."); wsa.opts = WSANIMS; wsa.nopts = 6;
    Item wsc = pref("Switch curve", T_ENUM, P_WSCURVE, "Eased: starts fast and settles. Linear: the same speed the whole way."); wsc.opts = CURVES; wsc.nopts = 2;
    SEC("Desktops", wsa, range(pref("Switch duration (ms)", T_INT, P_WSMS, "How long switching desktops takes."), 100, 1500, 50), wsc);
    Item bpos = pref("Position", T_ENUM, P_BARPOS, "Which edge of the screen the menu bar is on. On the left or right the letters run down one under another, upright. Popups open next to it."); bpos.opts = BPOS; bpos.nopts = 4;
    SEC("Menu Bar", bpos, pref("24-hour clock", T_BOOL, P_CLOCK24, "14:00 instead of 2:00 PM."), pref("Show date", T_BOOL, P_SHOWDATE, "Date next to the clock."),
        pref("Show seconds", T_BOOL, P_SHOWSEC, "Seconds in the clock."),
        range(pref("Font size (px)", T_INT, P_BARFONT, "Text size in the menu bar. 15 matches the terminal."), 11, 20, 1),
        range(pref("Opacity (%)", T_INT, P_BAROPACITY, "How solid the menu bar background is. 0 = fully transparent (text and icons stay solid), 100 = solid."), 0, 100, 10),
        pref("Hide with tiled windows", T_BOOL, P_BARAUTOHIDE, "Hide the menu bar while the current desktop has a tiled window; it comes back on an empty desktop. Floating windows and popups don't count."),
        banim, bapp,
        range(pref("Appear duration (ms)", T_INT, P_BARAPPEARMS, "How long the appear animation takes."), 0, 1500, 50),
        bcurve,
        pref("Share close time with popups", T_BOOL, P_BARPOPHALF, "When popups (Settings, Wi-Fi...) are open as the bar closes, they close first and the bar after. On: popups get the first half of the Appear duration and the bar the second, so together they take exactly as long as the bar alone. Off: popups take the Popup close duration, then the bar its full Appear duration."),
        range(pref("Popup open duration (ms)", T_INT, P_POPOPENMS, "How long a bar popup (Settings, Wi-Fi, menus...) takes to slide down when it opens. 0 = there at once."), 0, 1500, 10),
        range(pref("Popup close duration (ms)", T_INT, P_POPCLOSEMS, "How long a bar popup (Settings, Wi-Fi, menus...) takes to slide up when it closes. 0 = gone at once."), 0, 1500, 10),
        pref("Bar presumed off", T_BOOL, P_BARPRESUMED, "Switching desktops always leaves the bar off: a bar that was up slides away with its desktop, and nothing is drawn on the one you switch to. It comes back when that desktop asks for it (its last tiled window closes or floats) or with Super+Space."),
        act("Hide / show bar", A_BARTOGGLE, "Same as Super+Space."));
    SEC("Notifications", live("Do Not Disturb", T_BOOL, "test -e ~/.local/state/lite/dnd && echo do-not-disturb", G_DND, S_DND, "Hide notifications."),
        act("Clear all", A_CLEARNOTIF, "Dismiss every notification."));
    Item lk = pref("Lock after (min)", T_ENUM, P_LOCKMIN, "Lock when idle. 0 = never."); lk.nopt = LOCKS; lk.nnopt = 6;
    Item so = pref("Screen off after (min)", T_ENUM, P_SCREENOFF, "Turn the screen off when idle. 0 = never."); so.nopt = OFFS; so.nnopt = 7;
    SEC("Lock & Idle", lk, so, act("Lock now", A_LOCK, "Lock the screen."));
    SEC("Keyboard & Mouse", range(pref("Key repeat rate", T_INT, P_REPRATE, "Repeats per second when a key is held."), 10, 80, 1),
        range(pref("Key repeat delay (ms)", T_INT, P_REPDELAY, "Wait before a held key repeats."), 150, 800, 25),
        range(pref("Pointer speed", T_FLOAT, P_MSENS, "0 = default."), -1, 1, 0.1),
        pref("Mouse natural scroll", T_BOOL, P_MNAT, "Content follows the wheel."), pref("Touchpad natural scroll", T_BOOL, P_TPNAT, "Content follows your fingers."),
        pref("Tap to click", T_BOOL, P_TPTAP, "Tap the touchpad to click."), pref("Disable while typing", T_BOOL, P_TPDWT, "Ignore the touchpad while typing."),
        range(pref("Touchpad scroll speed", T_FLOAT, P_TPSCROLL, "Scroll speed multiplier."), 0.2, 3.0, 0.1));
    S[NS++] = (Section){ "About", NULL, 0 };
}

/* ------------------------------------------------------------------ values */
static void parse(Item *it, char *o) {
    Val v = { .ok = 1 }; char *t = trim(o);
    switch (it->gid) {
    case G_WIFION: v.n = !strcmp(t, "enabled"); break;
    case G_WIFINAME: snapf(v.s, sizeof v.s, "%s", *t ? t : "not connected"); break;
    case G_BTON: v.n = strstr(t, "Powered: yes") != NULL; break;
    case G_VOL: { char *q = strpbrk(t, "0123456789"); v.n = q ? (int)(atof(q) * 100 + 0.5) : 0; break; }
    case G_MUTE: v.n = strstr(t, "MUTED") != NULL; break;
    case G_BRIGHT: { char *p = t; for (int i = 0; i < 3 && p; i++) { p = strchr(p, ','); if (p) p++; } v.n = p ? atoi(p) : 0; break; }
    case G_POWER: snapf(v.s, sizeof v.s, "%s", t); break;
    case G_WALL: { char *m = strstr(t, "image: "); v.s[0] = 0;
        if (m) { m += 7; char *e = strchr(m, '\n'); if (e) *e = 0; char *b = strrchr(m, '/'); snapf(v.s, sizeof v.s, "%s", b ? b + 1 : m); } break; }
    case G_EE: snapf(v.s, sizeof v.s, "%s", t); break;
    case G_DND: v.n = strstr(t, "do-not-disturb") != NULL; break;
    case G_TEXT: snapf(v.s, sizeof v.s, "%s", t); break;
    }
    it->v = v;
}
static int value_of(Item *it, Val *out) {   /* 1 = known; starts a background refresh when stale */
    if (it->pref >= 0) { out->ok = 1; out->n = P[it->pref]; out->s[0] = 0;
        if (it->type == T_ENUM && !it->nnopt && it->nopts) { int i = (int)out->n; i = i < 0 ? 0 : i >= it->nopts ? it->nopts - 1 : i; snapf(out->s, sizeof out->s, "%s", it->opts[i]); }
        return 1; }
    if (!it->get) return 0;
    if (it->job.done) { it->job.done = 0; parse(it, it->job.out.s); it->t = now_ms(); }
    if (!it->job.active && (!it->v.ok || now_ms() - it->t > 3000)) JOB(&it->job, "sh", "-c", (char *)it->get);
    *out = it->v; return it->v.ok;
}
static int is_num(Item *it) { return it->type != T_ENUM || it->nnopt; }
static void fmt(Item *it, const Val *v, char *o, size_t n) {
    o[0] = 0; if (!v->ok) return;
    switch (it->type) {
    case T_BOOL: snapf(o, n, "%s", v->n ? "on" : "off"); return;
    case T_FLOAT: { snapf(o, n, "%.2f", v->n); char *e = o + strlen(o); while (e[-1] == '0') *--e = 0; if (e[-1] == '.') e[-1] = 0; if (!strcmp(o, "-0")) strcpy(o, "0"); return; }
    case T_INT: snapf(o, n, ends(it->label, "volume") || !strcmp(it->label, "Brightness") ? "%d%%" : "%d", (int)v->n); return;
    case T_ENUM: if (it->nnopt) { if (v->n == 0 && strstr(it->label, "min")) snapf(o, n, "never"); else snapf(o, n, "%d", (int)v->n); } else snapf(o, n, "%s", v->s); return;
    case T_INFO: snapf(o, n, "%s", v->s); return;
    }
}
static int nvalues(Item *it) {
    switch (it->type) {
    case T_BOOL: return 2;
    case T_ENUM: return it->nnopt ? it->nnopt : it->nopts;
    case T_INT: case T_FLOAT: return (int)((it->hi - it->lo) / it->st + 1e-6) + 1;
    }
    return 0;
}
static Val value_at(Item *it, int i) {
    Val v = { .ok = 1 };
    switch (it->type) {
    case T_BOOL: v.n = i == 0; break;
    case T_ENUM: if (it->nnopt) v.n = it->nopt[i]; else { snapf(v.s, sizeof v.s, "%s", it->opts[i]); v.n = i; } break;
    case T_INT: v.n = (int)(it->lo + i * it->st + 0.5); break;
    case T_FLOAT: v.n = ((long)((it->lo + i * it->st) * 1000 + (it->lo + i * it->st >= 0 ? 0.5 : -0.5))) / 1000.0; break;
    }
    return v;
}
static int same(Item *it, const Val *a, const Val *b) {
    if (!a->ok || !b->ok) return 0;
    if (is_num(it)) return a->n - b->n < 1e-6 && b->n - a->n < 1e-6;
    return !strcmp(a->s, b->s);
}
static int value_index(Item *it) {
    Val v; value_of(it, &v); int n = nvalues(it);
    for (int i = 0; i < n; i++) { Val o = value_at(it, i); if (same(it, &o, &v)) return i; }
    return 0;
}

static char msg[256];
static void do_set(Item *it, const Val *v) {
    char a[64];
    if (it->pref >= 0) { P[it->pref] = v->n; save_prefs(); apply_pref(it->pref); }
    else switch (it->sid) {
    case S_WIFI: free(RUN(0, 10000, NULL, "nmcli", "radio", "wifi", v->n ? "on" : "off")); break;
    case S_BT: free(RUN(0, 10000, NULL, "bluetoothctl", "power", v->n ? "on" : "off")); break;
    case S_OUTVOL: snapf(a, sizeof a, "%d%%", (int)v->n); free(RUN(0, 5000, NULL, "wpctl", "set-volume", "-l", "1.5", "@DEFAULT_AUDIO_SINK@", a)); break;
    case S_INVOL: snapf(a, sizeof a, "%d%%", (int)v->n); free(RUN(0, 5000, NULL, "wpctl", "set-volume", "-l", "1", "@DEFAULT_AUDIO_SOURCE@", a)); break;
    case S_OUTMUTE: free(RUN(0, 5000, NULL, "wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", v->n ? "1" : "0")); break;
    case S_INMUTE: free(RUN(0, 5000, NULL, "wpctl", "set-mute", "@DEFAULT_AUDIO_SOURCE@", v->n ? "1" : "0")); break;
    case S_EE: free(RUN(0, 10000, NULL, "easyeffects", "-l", (char *)v->s)); break;
    case S_BRIGHT: snapf(a, sizeof a, "%d%%", (int)v->n); free(RUN(0, 5000, NULL, "brightnessctl", "-q", "set", a)); break;
    case S_POWER: free(RUN(0, 5000, NULL, "powerprofilesctl", "set", (char *)v->s)); break;
    case S_WALL: { char p[2048]; snapf(p, sizeof p, "%s/%s", WALLS, v->s); free(RUN(0, 10000, NULL, "awww", "img", p, "--transition-type", "fade", "--transition-duration", "0.7")); break; }
    case S_THEME: free(RUN(0, 15000, NULL, "lite-theme", "set", (char *)v->s)); lt_theme_load();
        for (int s2 = 0; s2 < NS; s2++) for (int i = 0; i < S[s2].n; i++) if (S[s2].it[i].gid == G_TEXT) S[s2].it[i].t = 0;   /* re-read the colours */
        break;
    case S_DND: free(sh_out(v->n ? "mkdir -p ~/.local/state/lite; echo 1 > ~/.local/state/lite/dnd" : "rm -f ~/.local/state/lite/dnd", NULL)); free(RUN(0, 2000, NULL, "pkill", "-USR2", "-x", "litebar")); break;   /* litebar does DND (2026-11-30) */
    }
    /* show the new value now; re-read the real one shortly */
    if (it->get) { it->v = *v; it->t = now_ms() - 2500; }
    char f[256]; fmt(it, v, f, sizeof f); snapf(msg, sizeof msg, "%s → %s", it->label, f);
    /* the same live value can appear twice (volume + mute share a getter): refresh siblings too */
    for (int s = 0; s < NS; s++) for (int i = 0; i < S[s].n; i++) if (S[s].it[i].get && it->get && &S[s].it[i] != it && !strcmp(S[s].it[i].get, it->get)) S[s].it[i].t = 0;
}

/* ------------------------------------------------------------------ UI state */
static int level, curs[3], offs[3], help;
static Item *items(void) { return S[curs[0]].it; }
static int nitems(void) { return S[curs[0]].n; }
static Item *item(void) { return nitems() && curs[1] < nitems() ? &items()[curs[1]] : NULL; }

static void suspend_run(char *const argv[]) {
    tui_end();
    pid_t p = fork();
    if (p == 0) { execvp(argv[0], argv); _exit(127); }
    if (p > 0) while (waitpid(p, NULL, 0) < 0 && errno == EINTR);
    tui_begin(0);
    for (int s = 0; s < NS; s++) for (int i = 0; i < S[s].n; i++) S[s].it[i].t = 0;
}
static void draw(void);
static int ask(const char *q) {
    snapf(msg, sizeof msg, "%s", q); draw();
    int k; do k = tui_key(-1); while (k == K_JOB || k == K_RESIZE || k == K_NONE);
    msg[0] = 0; return k == 'y' || k == 'Y';
}
static void action(Item *it) {
    switch (it->sid) {
    case A_LOCK: BG("ds", "lock"); break;
    case A_SLEEP: BG("systemctl", "suspend"); break;
    case A_LOGOUT: if (ask("Log out? (y/n)")) BG("hyprctl", "dispatch", "hl.dsp.exit()"); break;
    case A_RESTART: if (ask("Restart? (y/n)")) BG("systemctl", "reboot"); break;
    case A_SHUTDOWN: if (ask("Shut down? (y/n)")) BG("systemctl", "poweroff"); break;
    case A_WIFI_TUI: suspend_run((char *const[]){ "wifi-tui", NULL }); break;
    case A_NMTUI: suspend_run((char *const[]){ "nmtui", NULL }); break;
    case A_BT_TUI: suspend_run((char *const[]){ "bt-tui", NULL }); break;
    case A_SOUND_TUI: suspend_run((char *const[]){ "sound-tui", NULL }); break;
    case A_BARTOGGLE: BG("ds", "bar-toggle"); break;
    case A_CLEARNOTIF: BG("pkill", "--signal", "RTMIN+1", "-x", "litebar"); break;   /* dismiss all pop-ups */
    case A_PICK_BG: BG("lite-theme", "pick", "bg"); break;
    case A_PICK_FG: BG("lite-theme", "pick", "fg"); break;
    case A_PICK_SOFT: BG("lite-theme", "pick", "soft"); break;
    case A_PICK_DIM: BG("lite-theme", "pick", "dim"); break;
    case A_PICK_LINE: BG("lite-theme", "pick", "line"); break;
    }
}

/* ------------------------------------------------------------------ drawing */
typedef struct { char txt[300], right[300]; int a; } Row;
static void col(int x0, int wd, Row *rows, int n, int sel, int lvl, int active, int top, int hgt) {
    if (sel >= 0) {
        if (sel < offs[lvl]) offs[lvl] = sel;
        if (sel >= offs[lvl] + hgt) offs[lvl] = sel - hgt + 1;
    }
    int o = sel >= 0 ? offs[lvl] : 0;
    for (int i = 0; i < hgt && i + o < n; i++) {
        Row *r = &rows[i + o]; char line[1200], tmp[1200];
        snapf(tmp, sizeof tmp, " %s", r->txt);
        if (r->right[0]) {
            int gap = wd - u8len(tmp) - u8len(r->right) - 1; if (gap < 1) gap = 1;
            Str s = {0}; sputs(&s, tmp); rep(&s, " ", gap); sputs(&s, r->right); sputs(&s, " "); snapf(tmp, sizeof tmp, "%s", s.s); free(s.s);
        }
        fit(line, sizeof line, tmp, wd);
        putn(top + i, x0, line, i + o == sel ? (A_REV | (active ? A_BOLD : 0)) : r->a, wd);
    }
}
static Row rows[600];
static int sec_rows(void) { for (int i = 0; i < NS; i++) { snapf(rows[i].txt, 300, "%s", S[i].name); rows[i].right[0] = 0; rows[i].a = A_BOLD; } return NS; }
static int item_rows(int si) {
    for (int i = 0; i < S[si].n; i++) {
        Item *it = &S[si].it[i]; Val v;
        snapf(rows[i].txt, 300, "%s", it->label); rows[i].a = 0;
        if (it->type == T_ACTION && !it->get) snapf(rows[i].right, 300, "↗");
        else if (it->type == T_ACTION) { if (value_of(it, &v)) snapf(rows[i].right, 300, "%s", v.s); else snapf(rows[i].right, 300, "…"); }
        else if (value_of(it, &v)) fmt(it, &v, rows[i].right, 300);
        else snapf(rows[i].right, 300, "…");
    }
    return S[si].n;
}
static int value_rows(Item *it) {
    Val v; int have = value_of(it, &v), n = nvalues(it); if (n > 600) n = 600;
    for (int i = 0; i < n; i++) {
        Val o = value_at(it, i); char f[256]; fmt(it, &o, f, sizeof f);
        int m = have && same(it, &o, &v);
        snapf(rows[i].txt, 300, "%s %s", m ? "›" : " ", f); rows[i].right[0] = 0; rows[i].a = m ? A_BOLD : 0;
    }
    return n;
}
static void about(int x, int wd, int top, int hgt) {
    char lines[7][2][256]; int n = 0;
    char host[256] = ""; gethostname(host, sizeof host);
    struct utsname u; uname(&u);
    char osn[256] = ""; char *os = slurp("/etc/os-release");
    if (os) { char *p = strstr(os, "PRETTY_NAME="); if (p) { p += 12; if (*p == '"') p++; char *e = strpbrk(p, "\"\n"); if (e) *e = 0; snapf(osn, sizeof osn, "%s", p); } free(os); }
    char cpu[256] = ""; char *ci = slurp("/proc/cpuinfo");
    if (ci) { char *p = strstr(ci, "model name"); if (p) { p = strchr(p, ':'); if (p) { char *e = strchr(p, '\n'); if (e) *e = 0; snapf(cpu, sizeof cpu, "%s", trim(p + 1)); } } free(ci); }
    char mem[128] = ""; char *mi = slurp("/proc/meminfo");
    if (mi) { char *t = strstr(mi, "MemTotal:"), *a = strstr(mi, "MemAvailable:");
        if (t && a) { double tot = atof(t + 9) / 1024, av = atof(a + 13) / 1024; snapf(mem, sizeof mem, "%.1f of %.1f GB used", (int)(tot - av) / 1024.0, (int)tot / 1024.0); } free(mi); }
    char bat[128] = ""; char *cap = slurp("/sys/class/power_supply/BAT0/capacity");
    char *ef = slurp("/sys/class/power_supply/BAT0/energy_full"), *ed = slurp("/sys/class/power_supply/BAT0/energy_full_design");
    if (cap) { snapf(bat, sizeof bat, "%s%%", trim(cap)); if (ef && ed && atof(ed) > 0) { char h[64]; snapf(h, sizeof h, "  %d%% health", (int)(100 * atof(ef) / atof(ed) + 0.5)); strcat(bat, h); } }
    free(cap); free(ef); free(ed);
    char up[128] = ""; char *ut = slurp("/proc/uptime");
    if (ut) { long s = atol(ut); free(ut);
        long w = s / 604800, d = s / 86400 % 7, h = s / 3600 % 24, m = s / 60 % 60; Str o = {0};
#define UP(v, name) if (v) sprintf_(&o, "%s%ld %s%s", o.n ? ", " : "", v, name, v == 1 ? "" : "s");
        UP(w, "week") UP(d, "day") UP(h, "hour") UP(m, "minute")
        snapf(up, sizeof up, "%s", o.s ? o.s : "0 minutes"); free(o.s); }
#define L(k, v) do { snapf(lines[n][0], 256, "%s", k); snapf(lines[n][1], 256, "%s", v); n++; } while (0)
    L("Computer", host); L("System", osn); L("Kernel", u.release); L("Processor", cpu); L("Memory", mem); L("Battery", bat); L("Uptime", up);
    for (int i = 0; i < n && i < hgt / 2; i++) { putn(top + i * 2, x + 1, lines[i][0], A_GREY, wd - 1); putn(top + i * 2 + 1, x + 1, lines[i][1], A_BOLD, wd - 1); }
}
/* Wallpaper preview (2026-11-30): a thumbnail of the highlighted wallpaper (level 2) or the current one (level 1),
 * as a sixel image made and cached by ~/.local/bin/wall-thumb, drawn by lt.h's overlay at the end of each frame. */
static char *wall_six, wall_key[2300], job_key[2300];
static Job wall_job;
static int wall_all_started;
/* fresh cached thumbnail? -> its contents (read straight away, no process) */
static char *wall_cached(const char *name, const char *path, int w, int h) {
    char c[2600]; snapf(c, sizeof c, "%s/.cache/lite/wall-thumbs/%s-%dx%d.six", HOME_, name, w, h);
    struct stat a, b;
    if (stat(c, &a) || stat(path, &b) || a.st_mtime < b.st_mtime) return NULL;
    return slurp(c);
}
static int wall_preview(Item *it, int x, int wd, int top, int hgt) {
    char name[300] = "";
    if (level == 2) { if (curs[2] < it->nopts) snapf(name, sizeof name, "%s", it->opts[curs[2]]); }
    else { Val v; if (value_of(it, &v)) snapf(name, sizeof name, "%s", v.s); }
    int cw, ch; tui_cellpx(&cw, &ch);
    int wpx = (wd - 2) * cw, hpx = wpx * 9 / 16, irows = (hpx + ch - 1) / ch;
    if (!name[0] || irows + 4 > hgt) return 0;
    char path[2048], key[2300], ws[16], hs[16]; snapf(path, sizeof path, "%s/%s", WALLS, name);
    snapf(key, sizeof key, "%s %dx%d", path, wpx, hpx);
    snapf(ws, sizeof ws, "%d", wpx); snapf(hs, sizeof hs, "%d", hpx);
    if (!wall_all_started) {   /* once: make every missing thumbnail in the background, at low priority */
        wall_all_started = 1;
        BG("nice", "-n", "15", "wall-thumb", "--all", WALLS, ws, hs);
    }
    if (strcmp(key, wall_key)) {
        /* the picture to show changed: drop the old one, use the cache if it's there, else make it in the background.
         * A job for a picture we've already moved past is killed, so fast scrolling never waits (2026-11-30). */
        free(wall_six); wall_six = wall_cached(name, path, wpx, hpx);
        if (wall_six) { snapf(wall_key, sizeof wall_key, "%s", key); job_cancel(&wall_job); job_key[0] = 0; }
        else {
            if (wall_job.done && !strcmp(job_key, key)) {   /* our job finished */
                wall_job.done = 0;
                if (wall_job.rc == 0) wall_six = slurp(trim(wall_job.out.s));
                snapf(wall_key, sizeof wall_key, "%s", key);   /* also on failure: don't retry on every frame */
            } else if (strcmp(job_key, key) || (!wall_job.active && !wall_job.done)) {
                job_cancel(&wall_job);
                snapf(job_key, sizeof job_key, "%s", key);
                JOB(&wall_job, "wall-thumb", path, ws, hs);
            }
        }
    }
    int y = top + 1;
    if (wall_six && !strcmp(key, wall_key)) { lt_ov = wall_six; lt_ov_y = y; lt_ov_x = x + 1; }
    else putn(y + irows / 2, x + 1 + (wd - 2 - 10) / 2, strcmp(key, wall_key) ? "loading…" : "no preview", A_GREY, wd - 1);
    y += irows + 1;
    putn(y++, x + 1, name, A_BOLD, wd - 1);
    Val v;
    if (level == 2 && value_of(it, &v)) { char l[300]; snapf(l, sizeof l, "now  %s", v.s); putn(++y, x + 1, l, A_GREY, wd - 1); }
    else if (level == 1) putn(++y, x + 1, "Enter to choose another", A_GREY, wd - 1);
    return 1;
}
/* ------------------------------------------------------------------ colour picker (2026-11-30)
 * Appearance › a colour + Enter opens this in the right-hand column instead of a separate window: a shade square
 * (saturation across, brightness down; two colour pixels per cell with ▀), a hue bar, old/new swatches with a text
 * sample, and the hex. Keys: arrows/hjkl move (HJKL fine), [ ] hue (with { } big steps), # type a hex, Enter apply
 * (lite-theme color ROLE HEX), Esc/Backspace cancel. Mouse: click or drag in the square / hue bar.
 * Drawn through lt.h's overlay (lt_ov), which can hold its own cursor moves and truecolour. */
static struct { int on, sid; const char *role, *label; double h, s, v; unsigned old; int hex; char hb[8]; int hn;
                int sx, sy, sw, sh, hx, hy, hw, gx, gy, gw; } pk;
static Str pk_ov;
/* live preview (2026-12-02): the colour is applied to the desktop while you move (lite-theme preview, one at a time,
 * the newest colour wins); Enter keeps it (lite-theme color), Esc/Backspace puts theme.conf back as it was when the
 * picker opened (pk_snap) and re-applies it (lite-theme live). Closing the window while picking also reverts. */
static Job pvjob; static char pv_sent[8]; static char *pk_snap;
static void pv_wait(void) {   /* let a running preview finish (it writes theme.conf + terminal colours) */
    while (pvjob.active) { struct pollfd pf = { pvjob.fd, POLLIN, 0 }; poll(&pf, 1, 200); job_read(&pvjob); }
}
static void pv_pump(void);
static void pk_revert(void) {
    if (!pk_snap) return;
    pv_wait();
    char p[1100]; snapf(p, sizeof p, "%s/.config/lite/theme.conf", HOME_);
    spit(p, pk_snap); free(pk_snap); pk_snap = NULL;
    free(RUN(0, 15000, NULL, "lite-theme", "live"));
    lt_theme_load();
    for (int s2 = 0; s2 < NS; s2++) for (int i = 0; i < S[s2].n; i++) if (S[s2].it[i].gid == G_TEXT) S[s2].it[i].t = 0;
}
static unsigned th_hex(const char *role) {   /* a colour of the active theme */
    char p[1100]; snapf(p, sizeof p, "%s/.config/lite/theme.conf", HOME_);
    char *t = slurp(p); unsigned c = 0; size_t rl = strlen(role);
    if (t) { for (char *l = strtok(t, "\n"); l; l = strtok(NULL, "\n")) if (!strncmp(l, role, rl) && l[rl] == '=') c = (unsigned)strtoul(l + rl + 1 + (l[rl + 1] == '#'), NULL, 16); free(t); }
    return c & 0xffffff;
}
static unsigned hsv_rgb(double h, double s, double v) {
    h = fmod(fmod(h, 360) + 360, 360) / 60; int i = (int)h; double f = h - i, p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f)), r, g, b;
    switch (i) { case 0: r = v; g = t; b = p; break; case 1: r = q; g = v; b = p; break; case 2: r = p; g = v; b = t; break;
                 case 3: r = p; g = q; b = v; break; case 4: r = t; g = p; b = v; break; default: r = v; g = p; b = q; }
    return (unsigned)(r * 255 + .5) << 16 | (unsigned)(g * 255 + .5) << 8 | (unsigned)(b * 255 + .5);
}
static void rgb_hsv(unsigned c, double *h, double *s, double *v) {
    double r = (c >> 16 & 255) / 255.0, g = (c >> 8 & 255) / 255.0, b = (c & 255) / 255.0;
    double mx = fmax(r, fmax(g, b)), mn = fmin(r, fmin(g, b)), d = mx - mn;
    *v = mx; *s = mx > 0 ? d / mx : 0;
    if (d <= 0) return;   /* grey: keep the hue we had */
    double hh = mx == r ? fmod((g - b) / d, 6) : mx == g ? (b - r) / d + 2 : (r - g) / d + 4;
    *h = fmod(hh * 60 + 360, 360);
}
static const char *pk_role(int sid, const char **label) {
    switch (sid) { case A_PICK_BG: *label = "Background"; return "bg"; case A_PICK_FG: *label = "Text"; return "fg";
                   case A_PICK_SOFT: *label = "Soft text"; return "soft"; case A_PICK_DIM: *label = "Dim"; return "dim";
                   case A_PICK_LINE: *label = "Lines"; return "line"; }
    return NULL;
}
static void picker_open(Item *it) {
    const char *lbl; const char *role = pk_role(it->sid, &lbl); if (!role) return;
    memset(&pk, 0, sizeof pk); pk.on = 1; pk.sid = it->sid; pk.role = role; pk.label = lbl;
    pk.old = th_hex(role); pk.h = 210; rgb_hsv(pk.old, &pk.h, &pk.s, &pk.v);
    char p[1100]; snapf(p, sizeof p, "%s/.config/lite/theme.conf", HOME_);
    free(pk_snap); pk_snap = slurp(p); snapf(pv_sent, sizeof pv_sent, "%06x", pk.old);
    wrs("\033[?1002h\033[?1006h"); tui_mouse = 1;   /* clicks + drags while the picker is open */
}
static void picker_close(void) { pk_revert(); pk.on = 0; wrs("\033[?1002l\033[?1006l"); tui_mouse = 0; }
static void ov_fgbg(Str *o, unsigned f, unsigned b) { sprintf_(o, "\033[0;38;2;%u;%u;%u;48;2;%u;%u;%u", f >> 16, f >> 8 & 255, f & 255, b >> 16, b >> 8 & 255, b & 255); sputs(o, "m"); }
static void picker_draw(int x, int wd, int top, int hgt) {
    unsigned nw = hsv_rgb(pk.h, pk.s, pk.v);
    char l[300]; int y = top + 1;
    snapf(l, sizeof l, "%s", pk.label); putn(y, x + 1, l, A_BOLD, wd - 1);
    if (pk.hex) snapf(l, sizeof l, "#%s_", pk.hb); else snapf(l, sizeof l, "#%06x", nw);
    putn(y, x + wd - 1 - (int)strlen(l), l, pk.hex ? A_REV : A_BOLD, (int)strlen(l));
    y += 2;
    int fw = wd - 2, fh = hgt - 15 < 12 ? (hgt - 15 < 4 ? 4 : hgt - 15) : 12;
    pk.sx = x + 1; pk.sy = y; pk.sw = fw; pk.sh = fh;
    pk_ov.n = 0; if (!pk_ov.s) { pk_ov.s = xmalloc(64); pk_ov.cap = 64; } pk_ov.s[0] = 0;
    /* shade square: saturation 0..1 left→right, brightness 1..0 top→bottom; marker at the current shade */
    int mc = (int)(pk.s * (fw - 1) + .5), mr = (int)((1 - pk.v) * (2 * fh - 1) + .5);
    for (int r = 0; r < fh; r++) {
        sprintf_(&pk_ov, "\033[%d;%dH", y + r + 1, pk.sx + 1);
        for (int c = 0; c < fw; c++) {
            double S = fw > 1 ? (double)c / (fw - 1) : 0, V1 = 1 - (2.0 * r) / (2 * fh - 1), V2 = 1 - (2.0 * r + 1) / (2 * fh - 1);
            unsigned a = hsv_rgb(pk.h, S, V1), b = hsv_rgb(pk.h, S, V2);
            if (c == mc && (mr == 2 * r || mr == 2 * r + 1)) { unsigned m = (mr == 2 * r ? V1 : V2) > .55 ? 0x000000 : 0xffffff; ov_fgbg(&pk_ov, m, mr == 2 * r ? a : b); sputs(&pk_ov, "◆"); }
            else { ov_fgbg(&pk_ov, a, b); sputs(&pk_ov, "▀"); }
        }
    }
    y += fh + 1;
    /* hue bar + marker */
    pk.hx = x + 1; pk.hy = y; pk.hw = fw;
    sprintf_(&pk_ov, "\033[%d;%dH", y + 1, pk.hx + 1);
    for (int c = 0; c < fw; c++) { unsigned a = hsv_rgb(fw > 1 ? 360.0 * c / (fw - 1) : 0, 1, 1); ov_fgbg(&pk_ov, a, a); sputs(&pk_ov, " "); }
    int hc = (int)(pk.h / 360 * (fw - 1) + .5); putn(y + 1, x + 1 + hc, "▲", 0, 1);
    y += 2;
    /* grey strip (2026-11-30): pure white → pure black in 11 steps, one click (w = white) */
    pk.gx = x + 1; pk.gy = y; pk.gw = fw;
    sprintf_(&pk_ov, "\033[%d;%dH", y + 1, pk.gx + 1);
    for (int c = 0; c < fw; c++) { int st = fw > 1 ? c * 11 / fw : 0; unsigned v = (unsigned)((10 - st) * 255 / 10.0 + .5), a = v << 16 | v << 8 | v; ov_fgbg(&pk_ov, a, a); sputs(&pk_ov, " "); }
    if (pk.s < .001) { int st = (int)((1 - pk.v) * 10 + .5); if (fabs(pk.v - (10 - st) / 10.0) < .002) { int c0 = (st * fw + 10) / 11; putn(y + 1, x + 1 + c0, "▲", 0, 1); } }
    y += 3;
    /* swatches: old | new, then a sample line with the new colour in place */
    putn(y, x + 1, "old", A_GREY, 3); putn(y, x + 1 + fw / 2, "new", A_GREY, 3);
    /* thin grey frame edges so a swatch the same colour as the background still shows */
    /* swatches sit at columns x+5 .. x+fw/2-2 (old) and x+fw/2+5 .. x+fw-2 (new) */
    putn(y, x + 4, "▕", A_GREY, 1); putn(y, x + fw / 2 - 1, "▏", A_GREY, 1);
    putn(y, x + fw / 2 + 4, "▕", A_GREY, 1); putn(y, x + fw - 1, "▏", A_GREY, 1);
    sprintf_(&pk_ov, "\033[%d;%dH", y + 1, x + 1 + 5); ov_fgbg(&pk_ov, pk.old, pk.old); for (int i = 0; i < fw / 2 - 6; i++) sputs(&pk_ov, " ");
    sprintf_(&pk_ov, "\033[%d;%dH", y + 1, x + 1 + fw / 2 + 5); ov_fgbg(&pk_ov, nw, nw); for (int i = 0; i < fw - fw / 2 - 6; i++) sputs(&pk_ov, " ");
    y += 1;
    unsigned sbg = th_hex("bg"), sfg = th_hex("fg");
    if (!strcmp(pk.role, "bg")) sbg = nw; else sfg = nw;
    sprintf_(&pk_ov, "\033[%d;%dH", y + 1, x + 2); ov_fgbg(&pk_ov, sfg, sbg);
    { char smp[200]; snapf(smp, sizeof smp, " The quick brown fox jumps over"); Str t = {0}; sputs(&t, smp); while ((int)u8len(t.s) < fw) sputs(&t, " "); char f[400]; fit(f, sizeof f, t.s, fw); sputs(&pk_ov, f); free(t.s); }
    sputs(&pk_ov, "\033[0m");
    y += 2;
    putn(y++, x + 1, "←↑↓→ shade (HJKL fine)", A_GREY, wd - 1);
    putn(y++, x + 1, "[ ] hue (hold = faster)  { } jump", A_GREY, wd - 1);
    putn(y++, x + 1, "type hex (ffffff)   w white   mouse", A_GREY, wd - 1);
    putn(y++, x + 1, "Enter keep   Esc revert", A_GREY, wd - 1);
    lt_ov = pk_ov.s; lt_ov_y = 0; lt_ov_x = 0;   /* the overlay carries its own positions */
}
static void picker_apply(void) {
    char hx[8]; snapf(hx, sizeof hx, "%06x", hsv_rgb(pk.h, pk.s, pk.v));
    pv_wait(); free(pk_snap); pk_snap = NULL;   /* keep it: no revert */
    free(RUN(0, 15000, NULL, "lite-theme", "color", (char *)pk.role, hx));
    lt_theme_load();
    for (int s2 = 0; s2 < NS; s2++) for (int i = 0; i < S[s2].n; i++) if (S[s2].it[i].gid == G_TEXT) S[s2].it[i].t = 0;
    snapf(msg, sizeof msg, "%s → #%s (Custom theme)", pk.label, hx);
    picker_close();
}
static void pv_pump(void) {   /* start a preview of the current colour if it changed and none is running */
    if (!pk.on || pvjob.active) return;
    char hx[8]; snapf(hx, sizeof hx, "%06x", hsv_rgb(pk.h, pk.s, pk.v));
    if (!strcmp(hx, pv_sent)) return;
    if (JOB(&pvjob, "lite-theme", "preview", (char *)pk.role, hx)) memcpy(pv_sent, hx, 8);
}
static void pk_atexit(void) { if (pk.on) pk_revert(); }
static void picker_key(int k) {
    double cs = pk.sw > 1 ? 1.0 / (pk.sw - 1) : .05, cv = pk.sh > 0 ? 1.0 / (2 * pk.sh - 1) : .05;
    if (pk.hex) {   /* typing a hex code */
        if (k < 128 && isxdigit(k) && pk.hn < 6) { pk.hb[pk.hn++] = (char)tolower(k); pk.hb[pk.hn] = 0; }
        else if (k == K_BS && pk.hn) pk.hb[--pk.hn] = 0;
        else if (k == K_ESC) { pk.hex = 0; return; }
        else if (k == K_ENTER && (pk.hn == 6 || pk.hn == 3)) {   /* Enter applies straight away; fff = ffffff */
            if (pk.hn == 3) { char e[7] = { pk.hb[0], pk.hb[0], pk.hb[1], pk.hb[1], pk.hb[2], pk.hb[2], 0 }; memcpy(pk.hb, e, 7); pk.hn = 6; }
            rgb_hsv((unsigned)strtoul(pk.hb, NULL, 16), &pk.h, &pk.s, &pk.v); pk.hex = 0; picker_apply(); return; }
        if (pk.hn == 6) rgb_hsv((unsigned)strtoul(pk.hb, NULL, 16), &pk.h, &pk.s, &pk.v);   /* live preview */
        return;
    }
    if (k == K_MOUSE) {
        if (!m_press || (m_btn & ~32) != 0) return;   /* left button press or drag only */
        if (m_y >= pk.sy && m_y < pk.sy + pk.sh && m_x >= pk.sx && m_x < pk.sx + pk.sw) {
            pk.s = pk.sw > 1 ? (double)(m_x - pk.sx) / (pk.sw - 1) : 0;
            pk.v = 1 - (double)(m_y - pk.sy) / (pk.sh > 1 ? pk.sh - 1 : 1);
        } else if (m_y == pk.gy && m_x >= pk.gx && m_x < pk.gx + pk.gw) { int st = pk.gw > 1 ? (m_x - pk.gx) * 11 / pk.gw : 0; pk.s = 0; pk.v = (10 - st) / 10.0; }
        else if (m_y == pk.hy && m_x >= pk.hx && m_x < pk.hx + pk.hw) pk.h = pk.hw > 1 ? 360.0 * (m_x - pk.hx) / (pk.hw - 1) : 0;
        return;
    }
    if (k < 128 && isxdigit(k)) { pk.hex = 1; pk.hb[0] = (char)tolower(k); pk.hb[1] = 0; pk.hn = 1; return; }   /* just start typing a hex */
    switch (k) {
    case K_LEFT: case 'h': pk.s -= cs; break;   case K_RIGHT: case 'l': pk.s += cs; break;
    case K_UP: case 'k': pk.v += cv; break;     case K_DOWN: case 'j': pk.v -= cv; break;
    case 'H': pk.s -= .01; break; case 'L': pk.s += .01; break; case 'K': pk.v += .01; break; case 'J': pk.v -= .01; break;
    case '[': case ']': {   /* held down it speeds up: 3° per step, growing to 24° (about 1 s for a full turn) */
        static long long last; static double step = 3; long long t = now_ms();
        step = t - last < 200 ? (step * 1.35 > 24 ? 24 : step * 1.35) : 3; last = t;
        pk.h += k == ']' ? step : -step; break; }
    case '{': pk.h -= 30; break; case '}': pk.h += 30; break;
    case '#': pk.hex = 1; pk.hn = 0; pk.hb[0] = 0; break;
    case 'w': pk.s = 0; pk.v = 1; break;
    case K_ENTER: picker_apply(); return;
    case K_ESC: case K_BS: picker_close(); return;
    }
    pk.s = pk.s < 0 ? 0 : pk.s > 1 ? 1 : pk.s; pk.v = pk.v < 0 ? 0 : pk.v > 1 ? 1 : pk.v; pk.h = fmod(pk.h + 360, 360);
}

static void preview_item(int x, int wd, int top, int hgt) {
    if (pk.on) { picker_draw(x, wd, top, hgt); return; }
    Item *it = item(); if (!it) return;
    if (it->gid == G_WALL && level >= 1 && wall_preview(it, x, wd, top, hgt)) return;
    if (level == 1 && (it->type == T_BOOL || it->type == T_ENUM || it->type == T_INT || it->type == T_FLOAT)) {
        int n = value_rows(it), idx = 0;
        for (int i = 0; i < n; i++) if (starts(rows[i].txt, "›")) idx = i;
        offs[2] = idx - hgt / 2 > 0 ? idx - hgt / 2 : 0;
        for (int i = 0; i < hgt && i + offs[2] < n; i++) {
            char l[400], f[400]; snapf(l, sizeof l, " %s", rows[i + offs[2]].txt); fit(f, sizeof f, l, wd);
            putn(top + i, x, f, rows[i + offs[2]].a, wd);
        }
        return;
    }
    int y = top, ww = wd - 2 < 10 ? 10 : wd - 2;
    putn(y++, x + 1, it->label, A_BOLD, wd - 1); y++;
    /* word-wrap the description */
    const char *d = it->desc;
    while (*d && y < top + hgt) {
        char line[512] = ""; int ll = 0;
        while (*d) {
            const char *e = d; while (*e && *e != ' ') e++;
            int wl = u8len_n(d, e - d);
            if (ll && ll + 1 + wl > ww) break;
            if (ll) { strcat(line, " "); ll++; }
            strncat(line, d, e - d); ll += wl;
            d = *e ? e + 1 : e;
        }
        putn(y++, x + 1, line, A_GREY, wd - 1);
    }
    Val v; char f[256];
    if (it->type == T_INFO) { y++; if (value_of(it, &v)) fmt(it, &v, f, sizeof f); else snapf(f, sizeof f, "…"); putn(y++, x + 1, f, A_BOLD, wd - 1); }
    if (it->type == T_ACTION) { y++; putn(y++, x + 1, "Enter to open", A_GREY, wd - 1); }
    if (level == 2) {
        int n = nvalues(it); Val s = curs[2] < n ? value_at(it, curs[2]) : (Val){0};
        value_of(it, &v); fmt(it, &v, f, sizeof f);
        char l[300]; y++; snapf(l, sizeof l, "now  %s", f); putn(y++, x + 1, l, 0, wd - 1);
        fmt(it, &s, f, sizeof f); snapf(l, sizeof l, "new  %s", f); putn(y++, x + 1, l, A_BOLD, wd - 1);
        if ((it->type == T_INT || it->type == T_FLOAT) && s.ok) {
            int bw = wd - 3 > 5 ? wd - 3 : 5, k = it->hi > it->lo ? (int)((s.n - it->lo) / (it->hi - it->lo) * bw + 0.5) : 0;
            Str b = {0}; rep(&b, "■", k); rep(&b, "·", bw - k); y++; putn(y++, x + 1, b.s, 0, wd - 1); free(b.s);
        }
    }
}
static const char *HELPK[][2] = { { "j k / ↓ ↑", "move" }, { "l / → / Enter", "open / pick" }, { "h / ← / Esc", "back" }, { "gg  G", "top / bottom" },
    { "Space", "toggle on/off" }, { "+  -", "change value in place" }, { "q", "quit" }, { "~ ?", "this help" } };
static void draw_help(void) {
    int nh = 8, bw = W - 4 < 44 ? W - 4 : 44, bh = nh + 4, y0 = (H - bh) / 2, x0 = (W - bw) / 2;
    Str t = {0};
    for (int y = 0; y < bh; y++) { t.n = 0; rep(&t, " ", bw); put(y0 + y, x0, t.s, 0); }
    t.n = 0; sputs(&t, "┌"); rep(&t, "─", bw - 2); sputs(&t, "┐"); put(y0, x0, t.s, A_GREY);
    t.n = 0; sputs(&t, "└"); rep(&t, "─", bw - 2); sputs(&t, "┘"); put(y0 + bh - 1, x0, t.s, A_GREY); free(t.s);
    for (int y = 1; y < bh - 1; y++) { put(y0 + y, x0, "│", A_GREY); put(y0 + y, x0 + bw - 1, "│", A_GREY); }
    put(y0, x0 + 2, " Keys ", A_BOLD);
    for (int i = 0; i < nh; i++) { char k[64]; fit(k, sizeof k, HELPK[i][0], 16); put(y0 + 2 + i, x0 + 3, k, A_BOLD); put(y0 + 2 + i, x0 + 19, HELPK[i][1], A_GREY); }
}
static void draw(void) {
    clr(); lt_ov = NULL;
    lt_theme_load();   /* the theme may change while we're open (colour picker, Theme item) */
    if (H < 10 || W < 50) { put(0, 0, "window too small", 0); flush(); return; }
    frame(NULL, NULL);
    const char *hint = " h/l move  ⏎ pick  ~ help  q quit ";
    char path[600]; Item *it = item();
    snapf(path, sizeof path, " System Preferences › %s%s%s ", S[curs[0]].name, level >= 1 && it ? " › " : "", level >= 1 && it ? it->label : "");
    putn(0, 2, path, A_BOLD, W - 4);
    put(H - 1, W - u8len(hint) - 2 > 2 ? W - u8len(hint) - 2 : 2, hint, A_GREY);
    if (msg[0]) { char m[300], c[300]; cut(c, sizeof c, msg, W - u8len(hint) - 8); snapf(m, sizeof m, " %s ", c); put(H - 1, 2, m, 0); }
    int top = 1, hgt = H - 2, inner = W - 2;
    int c1 = inner * 2 / 9 > 16 ? inner * 2 / 9 : 16, c2 = inner * 4 / 9 > 26 ? inner * 4 / 9 : 26, c3 = inner - c1 - c2 - 2;
    int x1 = 1, x2 = 1 + c1 + 1, x3 = x2 + c2 + 1;
    for (int y = top; y < top + hgt; y++) { put(y, x2 - 1, "│", A_GREY); put(y, x3 - 1, "│", A_GREY); }
    int n;
    if (level == 0) {
        Row sys = { "System", "", A_BOLD }; col(x1, c1, &sys, 1, 0, 2, 0, top, hgt);   /* uses offs[2] = 0 */
        n = sec_rows(); col(x2, c2, rows, n, curs[0], 0, 1, top, hgt);
        if (!strcmp(S[curs[0]].name, "About")) about(x3, c3, top, hgt);
        else { n = item_rows(curs[0]); col(x3, c3, rows, n, -1, 2, 0, top, hgt); }
    } else if (level == 1) {
        n = sec_rows(); col(x1, c1, rows, n, curs[0], 0, 0, top, hgt);
        n = item_rows(curs[0]); col(x2, c2, rows, n, curs[1], 1, 1, top, hgt);
        preview_item(x3, c3, top, hgt);
    } else {
        n = item_rows(curs[0]); col(x1, c1, rows, n, curs[1], 1, 0, top, hgt);
        n = value_rows(it); col(x2, c2, rows, n, curs[2], 2, 1, top, hgt);
        preview_item(x3, c3, top, hgt);
    }
    if (help) draw_help();
    flush();
}

/* ------------------------------------------------------------------ input */
static int count(void) { return level == 0 ? NS : level == 1 ? nitems() : item() ? nvalues(item()) : 0; }
static void move(int d, int absolute) {
    int n = count(); if (!n) return;
    int v = absolute >= 0 ? absolute : curs[level] + d;
    curs[level] = v < 0 ? 0 : v > n - 1 ? n - 1 : v;
    if (level == 0) { curs[1] = 0; offs[1] = 0; }
}
static void enter(void) {
    if (level == 0) { if (nitems()) level = 1; return; }
    Item *it = item(); if (!it) return;
    if (level == 1) {
        if (it->type == T_ACTION) { const char *lb; if (pk_role(it->sid, &lb)) picker_open(it); else action(it); return; }
        if (it->type == T_INFO) return;
        curs[2] = value_index(it); offs[2] = 0; level = 2;
    } else {
        if (nvalues(it)) { Val v = value_at(it, curs[2]); do_set(it, &v); }
        level = 1;
    }
}
static void step(int d) {
    Item *it = item(); if (!it || !(it->type == T_BOOL || it->type == T_ENUM || it->type == T_INT || it->type == T_FLOAT)) return;
    int n = nvalues(it); if (!n) return;
    int i = value_index(it) + d;
    if (it->type == T_INT || it->type == T_FLOAT) i = i < 0 ? 0 : i > n - 1 ? n - 1 : i; else i = ((i % n) + n) % n;
    Val v = value_at(it, i); do_set(it, &v);
}

int main(int argc, char **argv) {
    snapf(HOME_, sizeof HOME_, "%s", getenv("HOME") ? getenv("HOME") : "/");
    snapf(PREFS, sizeof PREFS, "%s/.config/lite/prefs.json", HOME_);
    snapf(WAYBAR, sizeof WAYBAR, "%s/.config/waybar/config.jsonc", HOME_);
    snapf(WAYBAR_CSS, sizeof WAYBAR_CSS, "%s/.config/waybar/style.css", HOME_);
    snapf(HYPRIDLE, sizeof HYPRIDLE, "%s/.config/hypr/hypridle.conf", HOME_);
    snapf(WALLS, sizeof WALLS, "%s/Pictures/Wallpapers", HOME_);
    snapf(EE_OUT, sizeof EE_OUT, "%s/.config/easyeffects/output", HOME_);
    snapf(EE_IN, sizeof EE_IN, "%s/.config/easyeffects/input", HOME_);
    setenv("LC_ALL", "C.UTF-8", 0);
    load_prefs();
    if (argc > 1 && !strcmp(argv[1], "--apply")) { apply_input(); apply_night(); apply_ws(); return 0; }
    build();
    if (argc > 1) for (int i = 0; i < NS; i++) if (!strcasecmp(S[i].name, argv[1])) { curs[0] = i; level = S[i].n ? 1 : 0; }
    tui_begin(0);
    int pending_g = 0;
    atexit(pk_atexit);
    for (;;) {
        pv_pump();
        draw();
        int k = tui_key(1000);
        if (k == K_NONE || k == K_JOB || k == K_RESIZE) continue;
        if (help) { help = 0; continue; }
        if (pk.on) {   /* handle every key already waiting before drawing again, so held keys never queue up */
            picker_key(k);
            for (int k2; pk.on && (k2 = tui_key(0)) != K_NONE; ) if (k2 != K_JOB && k2 != K_RESIZE) picker_key(k2);
            continue;
        }
        if (pending_g) { pending_g = 0; if (k == 'g') { move(0, 0); continue; } }
        if (k == 'q') return 0;
        else if (k == 'k' || k == K_UP) move(-1, -1);
        else if (k == 'j' || k == K_DOWN) move(1, -1);
        else if (k == 'l' || k == K_RIGHT || k == K_ENTER) enter();
        else if (k == 'h' || k == K_LEFT || k == K_ESC || k == K_BS || k == 127) { if (level > 0) level--; else if (k == K_ESC) return 0; }
        else if (k == 'g') pending_g = 1;
        else if (k == 'G') move(0, count() > 0 ? count() - 1 : 0);
        else if (k == ' ' && level == 1) {
            Item *it = item(); Val v;
            if (it && it->type == T_BOOL) { value_of(it, &v); v.n = !v.n; v.ok = 1; do_set(it, &v); }
            else if (it && it->type == T_ACTION) action(it);
        }
        else if ((k == '+' || k == '=' || k == 'L') && level == 1) step(1);
        else if ((k == '-' || k == '_' || k == 'H') && level == 1) step(-1);
        else if (k == '~' || k == '?') help = 1;
    }
}
