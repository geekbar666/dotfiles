/* litebar: the lite desktop's top bar, a small C replacement for waybar (2026-11-30).
 * Same layout, colours, font and clicks as ~/.config/waybar (config.jsonc + style.css).
 * Hover panels (2026-11-30), like waybar's tooltips: battery (% · time left, one line, like waybar), Wi-Fi (network, signal, IP), Bluetooth (connected devices), sound (output, volume),
 * clock (month calendar, today inverted), tray icons (app title).
 * Notifications (2026-11-30): litebar is the notification daemon (org.freedesktop.Notifications, replaces mako).
 * Pop-ups top-right, black cards with a real × (close), text only (no app icons); click the card = default action.
 * Every notification is also appended to ~/.local/state/lite/notifications.tsv for the bell (filled = unread,
 * hover = newest, click = notif-tui). DND = file ~/.local/state/lite/dnd. SIGUSR2 re-reads history + DND,
 * SIGRTMIN+1 dismisses all pop-ups (notif-tui does that when it opens).
 * Keep awake (2026-11-30): while ncspot plays (its IPC socket) to Bluetooth headphones (default sink bluez_output.*),
 * hold a logind inhibitor on handle-lid-switch + sleep, so closing the lid doesn't suspend; Hyprland turns the screen off.
 *   left : logo · app name · File Edit View Window Help      right: tray · wifi · bluetooth · sound · battery · clock
 * Libraries: wayland-client + wlr-layer-shell, fcft + pixman (shared with the foot server), sd-bus (libsystemd),
 * libpulse (volume, declared by hand below, no -dev package needed), libpng (tray icons from the icon theme).
 * Tray: own StatusNotifierWatcher + host. Icons as raw pixels (Electron apps) or PNG from the theme; SVG-only icons
 * show the app's first letter (no SVG library on purpose). Right-click menus open in menu-tui, like File/Edit.
 * Layer namespace is "waybar" so dsh (popup placement) and Hyprland layer rules keep working.
 * Settings shared with System Preferences (which edits the waybar files): clock format and battery % from
 * ~/.config/waybar/config.jsonc, font size from style.css. SIGUSR1 = show/hide (ds bar-toggle), SIGUSR2 = re-read them. */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <dirent.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>

#include <fcft/fcft.h>
#include <pixman.h>
#include <png.h>
#include <systemd/sd-bus.h>
#include <wayland-client.h>
#include "proto/wlr-layer-shell-unstable-v1.h"
#include "proto/cursor-shape-v1.h"
#include "proto/viewporter.h"

/* ---------------------------------------------------------------- look (from style.css) */
#define BAR_H     24   /* was 26; 24 = 2 rows of the 12px ASCII wallpaper grid (2026-11-30) */
#define FONT      "JetBrainsMono Nerd Font:pixelsize=%d:style=Medium"
/* colours come from the lite theme (~/.config/lite/theme.conf, lite-theme; 2026-11-30), re-read on SIGUSR2.
 * Defaults = the Black theme. bg = blacks, fg = whites, soft = secondary text, dim = frames, line = muted icons. */
static uint32_t th_bg = 0x000000, th_fg = 0xe6e6e6, th_soft = 0xb3b3b3, th_dim = 0x808080, th_line = 0x4d4d4d, th_bright = 0xffffff;
#define C_FG      th_fg
/* bar opacity (2026-12-02): "barOpacity" 0-100 in ~/.config/lite/prefs.json (System Preferences › Menu Bar), re-read on
 * SIGUSR2. Only the bar background goes see-through; text, icons and hover highlights stay solid. */
static int bar_alpha = 255;
/* auto-hide (2026-12-02): "barAutoHide" in prefs.json. The bar goes away (and gives its strip to the windows) while the
 * current workspace has a tiled window; floating ones (bar popups, file picker, dialogs) don't count. Super+Space
 * (SIGUSR1) still hides/shows it by hand on top of that. Checked on Hyprland window/workspace events. */
static int bar_autohide, tiled_here;
static void bar_update(void);
/* bar animation (2026-12-02, reworked): "barAnim" in prefs.json (Menu Bar › Animation), one of two:
 *   0 Window: switching from a desktop with a tiled window to one without slides the bar in sideways together with
 *     the workspace (Hyprland's workspaces animation: speed + bezier read from `hyprctl animations`), as if it were
 *     part of that desktop.
 *   1 Offset: the bar appears once that animation has finished (waits its duration, then shows).
 * Either way the bar disappears instantly when a tiled window takes the desktop (switch or window opened), and comes
 * back instantly (Window) or after the same wait (Offset) when the last tiled window closes. Hyprland's own layer
 * animation is off for the bar (layer rule in hyprland.lua), so they don't fight. */
enum { AN_NONE, AN_IN, AN_OUT };
static int anim;
/* where the picture is at the "fully away" end (pixels, signed), whether it fades, and the curve (0 Hyprland's bezier,
 * 1 linear, 2 smooth ease-in-out) */
static double anim_dx, anim_dy; static int anim_curve;
/* desktop switch while the bar is closing (2026-12-03): the close keeps playing and the bar also moves away with its
 * old desktop (Hyprland's workspaces motion), on top of it. desk_ms > 0 = active */
static double desk_dx, desk_dy; static int desk_fade, desk_ms; static long long desk_t0;
static long long anim_t0, pend_at; static int anim_ms;
static int ws_ms = 800; static double bz[4] = { 0, .75, .15, 1 };
/* Hyprland's workspaces style as motion: fraction of the screen width / height it moves, and whether it fades */
static double ws_dxf = 1, ws_dyf, scr_h = 1080, scr_w = 1920; static int ws_fade;
static int bar_anim, cur_ws, ws_mv, prev_ws;   /* bar_anim: 0 Window, 1 Offset */
/* "Bar presumed off" ("barPresumedOff"): a desktop you switch to counts as having no bar until the switch animation has
 * finished; nothing changes while it plays (an old bar stays up), then the bar is set for the new desktop at once. */
static int bar_presumed; static long long switch_until, next_poll;
/* presumed_hide: we switched desktops with "Bar presumed off" on, so the bar stays off here until something on this
 * desktop asks for it: the last tiled window closes or floats (tiled -> none), or Super+Space */
static int presumed_hide, prev_tiled;
/* appear animation (2026-12-02): how the bar shows up when it isn't sliding in with a desktop switch (Super+Space, the
 * last tiled window closing, start-up, after an Offset wait). "barAppear": 0 none, 1 fade, 2 slide down from the top
 * (like the bar popups); "barAppearMs" duration. Hyprland's default bezier. */
static int bar_appear = 2, bar_appear_ms = 250, bar_appear_lin, anim_fade;
/* "barPopHalf": with popups open, they and the bar each take half the close time, so the whole close lasts as long as
 * the bar closing alone */
static int bar_pop_half;
/* "popupCloseMs": how long a bar popup takes to slide up when it closes (dsh reads it too), 2026-12-03 */
static int pop_close_ms = 230, pop_used_ms;
#define POLL_MS 250   /* Hyprland 0.55 sends no event for floating <-> tiled, so auto-hide also re-checks this often */
static void bar_update_ex(int mv, int now_);
static double ease(double x);
/* the appear "slide" (2026-12-03: toward whichever screen edge the bar is on) */
static void appear_vec(void);
#define C_GREY    th_line
#define C_DIM     th_dim
#define TIP_DELAY 300   /* ms of hovering before the panel shows */
#define C_HOVER   0x1a1a1a
#define TRAY_ICON 15
#define TRAY_GAP  8

/* ---------------------------------------------------------------- libpulse (hand-declared, stable ABI) */
typedef struct pa_mainloop pa_mainloop;
typedef struct pa_mainloop_api pa_mainloop_api;
typedef struct pa_context pa_context;
typedef struct pa_operation pa_operation;
typedef struct { int format; uint32_t rate; uint8_t channels; } pa_sample_spec;
typedef struct { uint8_t channels; int map[32]; } pa_channel_map;
typedef struct { uint8_t channels; uint32_t values[32]; } pa_cvolume;
typedef struct { const char *name; uint32_t index; const char *description; pa_sample_spec sample_spec;
                 pa_channel_map channel_map; uint32_t owner_module; pa_cvolume volume; int mute; } pa_sink_info;
typedef struct { const char *user_name, *host_name, *server_version, *server_name; pa_sample_spec sample_spec;
                 const char *default_sink_name; } pa_server_info;
typedef int (*pa_poll_func)(struct pollfd *, unsigned long, int, void *);
pa_mainloop *pa_mainloop_new(void);
pa_mainloop_api *pa_mainloop_get_api(pa_mainloop *);
void pa_mainloop_set_poll_func(pa_mainloop *, pa_poll_func, void *);
int pa_mainloop_iterate(pa_mainloop *, int, int *);
pa_context *pa_context_new(pa_mainloop_api *, const char *);
int pa_context_connect(pa_context *, const char *, int, const void *);
void pa_context_disconnect(pa_context *);
void pa_context_unref(pa_context *);
void pa_context_set_state_callback(pa_context *, void (*)(pa_context *, void *), void *);
int pa_context_get_state(const pa_context *);
void pa_context_set_subscribe_callback(pa_context *, void (*)(pa_context *, int, uint32_t, void *), void *);
pa_operation *pa_context_subscribe(pa_context *, int, void (*)(pa_context *, int, void *), void *);
pa_operation *pa_context_get_server_info(pa_context *, void (*)(pa_context *, const pa_server_info *, void *), void *);
pa_operation *pa_context_get_sink_info_by_name(pa_context *, const char *,
                                               void (*)(pa_context *, const pa_sink_info *, int, void *), void *);
void pa_operation_unref(pa_operation *);
uint32_t pa_cvolume_avg(const pa_cvolume *);
enum { PA_READY = 4, PA_FAILED = 5, PA_TERMINATED = 6 };

/* ---------------------------------------------------------------- state */
static struct wl_display *dpy;
static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct zwlr_layer_shell_v1 *lshell;
static struct wl_seat *seat;
static struct wl_pointer *ptr;
static struct wp_cursor_shape_manager_v1 *cshape_mgr;
static struct wp_viewporter *vporter;
/* desktop click catcher (2026-11-30): an invisible full-screen layer surface on the BOTTOM layer, i.e. above
 * the wallpaper but below every window, so it only gets clicks on the empty desktop. A click there closes an
 * open bar popup (the popup watcher in dsh only sees clicks that focus another window). 1x1 transparent buffer
 * stretched by wp_viewporter: no full-screen buffer in RAM. */
static struct wl_surface *desk_surf;
static struct zwlr_layer_surface_v1 *desk_ls;
static struct wp_viewport *desk_vp;
static struct wl_buffer *desk_buf;
static int ptr_on_desk, desk_closed;
static struct wp_cursor_shape_device_v1 *cshape;
static struct wl_surface *surf;
static struct zwlr_layer_surface_v1 *lsurf;
static int bar_w, configured, visible = 1, need_draw = 1;
/* bar position (2026-12-03): "barPos" in prefs.json, 0 top, 1 bottom, 2 left, 3 right (System Preferences › Menu Bar ›
 * Position). Animation offsets (anim_dx/dy, desk_dx/dy) are in screen directions. */
static int bar_pos;
#define BAR_VERT (bar_pos >= 2)
/* on the left/right the bar is a column of upright letters, one under another (see draw_vert). bar_w is then the
 * screen height (the bar's length); areas, hover and clicks run along y. BAR_TH = thickness on whichever edge. */
static int vbar_w = BAR_H;
#define BAR_TH (BAR_VERT ? vbar_w : BAR_H)
#define BAR_LOGO "\uf306"   /* the logo glyph (top bar and side bar) */
static struct fcft_font *font;

typedef struct { struct wl_buffer *wb; pixman_image_t *img; void *data; size_t size; int w, busy; int h; } Buf;
static Buf bufs[2];

static sd_bus *sysbus, *userbus;
static pa_mainloop *pml;
static pa_context *pctx;
static int pa_dirty, sigfd = -1, hyfd = -1;
static long long pa_retry_at, hy_retry_at, next_clock, next_bat;

/* what the bar shows */
static char appname[128];
static enum { NET_WIFI, NET_ETH, NET_DOWN, NET_OFF } net = NET_DOWN;
static enum { BT_ON, BT_CONN, BT_OFF, BT_NONE } bt = BT_NONE;
static int vol = -1, muted; static char sink_desc[128];
static int bat_cap = -1; static char bat_status[32];
static char clock_text[64], clock_fmt[64] = "%a %d %b  %I:%M %p";
static int font_px = 13, bat_pct;
static int net_dirty = 1, bt_dirty = 1;
/* notification history (bell) */
static char notif_path[512], notif_seen_path[512];
static int notif_count, notif_unread, notif_dnd;   /* dnd = Do Not Disturb (bell with a slash) */

/* clickable areas from the last draw */
enum { A_LOGO, A_APP, A_FILE, A_EDIT, A_VIEW, A_WINDOW, A_HELP, A_TRAY, A_NET, A_BT, A_VOL, A_BAT, A_BELL, A_CLOCK };
typedef struct { int x0, x1, kind, idx; } Area;
static Area areas[64]; static int nareas;
static int ptr_x = -1, ptr_in, hover = -1;
static int ptr_on_np;   /* pointer is over the notification pop-ups, not the bar */
/* hover panel (battery details): its own layer surface under the bar, pointer passes through it */
static void tip_hide(void);
static int popup_open;   /* a bar menu/popup (ds-popup window) has focus: no hover panels */
static int tip_area = -1, tip_kind = -1, tip_x0, tip_x1; static long long tip_due, tip_refresh;
static struct wl_surface *tip_surf; static struct zwlr_layer_surface_v1 *tip_ls;
static int tip_configured, tip_w, tip_h, tip_dirty;
static struct wl_buffer *tip_wb; static void *tip_data; static size_t tip_size; static int tip_busy;
static double scroll_acc;

/* tray */
typedef struct {
    char *bus, *path, *sender, *id;
    char *menu; int item_is_menu, passive, attention;
    pixman_image_t *icon; char letter[8];
    sd_bus_slot *sig;
} Item;
static Item *items[32]; static int nitems;

/* tray menu in flight */
static int menu_fd = -1; static pid_t menu_pid; static char menu_out[1024]; static int menu_len;
typedef struct { char *label; int id; } MEntry;
static MEntry ments[64]; static int nments; static char *menu_bus, *menu_path;

static long long now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000LL + t.tv_nsec / 1000000; }
static char *xstrdup(const char *s) { return strdup(s ? s : ""); }

/* ---------------------------------------------------------------- spawning */
static void child_reset(void) {
    sigset_t s; sigemptyset(&s); sigprocmask(SIG_SETMASK, &s, NULL);
    signal(SIGPIPE, SIG_DFL); signal(SIGCHLD, SIG_DFL);
    setsid();
}
static void spawn(const char *cmd) {
    pid_t p = fork();
    if (p == 0) {
        child_reset();
        if (fork() == 0) {
            int fd = open("/dev/null", O_RDWR); dup2(fd, 0); dup2(fd, 1); dup2(fd, 2);
            execl("/bin/sh", "sh", "-c", cmd, (char *)NULL); _exit(127);
        }
        _exit(0);
    }
    if (p > 0) waitpid(p, NULL, 0);
}

/* ---------------------------------------------------------------- drawing */
static pixman_color_t col(uint32_t rgb) {
    return (pixman_color_t){ ((rgb >> 16) & 0xff) * 0x101, ((rgb >> 8) & 0xff) * 0x101, (rgb & 0xff) * 0x101, 0xffff };
}
static void fill(pixman_image_t *dst, int x, int y, int w, int h, uint32_t rgb) {
    pixman_color_t c = col(rgb);
    pixman_box32_t b = { x, y, x + w, y + h };
    pixman_image_fill_boxes(PIXMAN_OP_SRC, dst, &c, 1, &b);
}
static void fill_a(pixman_image_t *dst, int x, int y, int w, int h, uint32_t rgb, int a) {   /* premultiplied */
    pixman_color_t c = { ((rgb >> 16) & 0xff) * a / 255 * 0x101, ((rgb >> 8) & 0xff) * a / 255 * 0x101, (rgb & 0xff) * a / 255 * 0x101, a * 0x101 };
    pixman_box32_t b = { x, y, x + w, y + h };
    pixman_image_fill_boxes(PIXMAN_OP_SRC, dst, &c, 1, &b);
}
static int utf8_next(const char **s) {
    const unsigned char *p = (const unsigned char *)*s; int c = *p, n = 0;
    if (c < 0x80) n = 0; else if ((c & 0xe0) == 0xc0) { c &= 0x1f; n = 1; }
    else if ((c & 0xf0) == 0xe0) { c &= 0x0f; n = 2; } else { c &= 0x07; n = 3; }
    p++;
    for (int i = 0; i < n && (*p & 0xc0) == 0x80; i++, p++) c = (c << 6) | (*p & 0x3f);
    *s = (const char *)p; return c;
}
static int text_w(const char *s) {
    int w = 0;
    while (*s) { const struct fcft_glyph *g = fcft_rasterize_char_utf32(font, utf8_next(&s), FCFT_SUBPIXEL_NONE); if (g) w += g->advance.x; }
    return w;
}
static int text_at(pixman_image_t *dst, int x, int base, const char *s, uint32_t rgb) {
    pixman_color_t c = col(rgb);
    pixman_image_t *src = pixman_image_create_solid_fill(&c);
    while (*s) {
        const struct fcft_glyph *g = fcft_rasterize_char_utf32(font, utf8_next(&s), FCFT_SUBPIXEL_NONE);
        if (!g) continue;
        if (g->is_color_glyph)
            pixman_image_composite32(PIXMAN_OP_OVER, g->pix, NULL, dst, 0, 0, 0, 0, x + g->x, base - g->y, g->width, g->height);
        else
            pixman_image_composite32(PIXMAN_OP_OVER, src, g->pix, dst, 0, 0, 0, 0, x + g->x, base - g->y, g->width, g->height);
        x += g->advance.x;
    }
    pixman_image_unref(src);
    return x;
}
static int text(pixman_image_t *dst, int x, const char *s, uint32_t rgb) {
    return text_at(dst, x, (BAR_H + font->ascent - font->descent + 1) / 2, s, rgb);
}

static void buf_release(void *d, struct wl_buffer *wb) { (void)wb; ((Buf *)d)->busy = 0; }
static const struct wl_buffer_listener buf_lis = { buf_release };
static Buf *get_buf(int w, int h) {
    for (int i = 0; i < 2; i++) {
        Buf *b = &bufs[i];
        if (b->busy) continue;
        if (b->wb && b->w == w && b->h == h) return b;
        if (b->wb) { wl_buffer_destroy(b->wb); pixman_image_unref(b->img); munmap(b->data, b->size); b->wb = NULL; }
        int stride = w * 4; b->size = (size_t)stride * h; b->w = w; b->h = h;
        int fd = memfd_create("litebar", MFD_CLOEXEC);
        if (fd < 0 || ftruncate(fd, b->size) < 0) { perror("memfd"); exit(1); }
        b->data = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, b->size);
        b->wb = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);   /* alpha: barOpacity */
        wl_shm_pool_destroy(pool); close(fd);
        wl_buffer_add_listener(b->wb, &buf_lis, b);
        b->img = pixman_image_create_bits(PIXMAN_a8r8g8b8, w, h, b->data, stride);
        return b;
    }
    return NULL;
}

static const char *M_LABEL[] = { "File", "Edit", "View", "Window", "Help" };

static void add_area(int x0, int x1, int kind, int idx) {
    if (nareas < 64) areas[nareas++] = (Area){ x0, x1, kind, idx };
}
static int hoverable(int k) { return k <= A_HELP; }

/* module widths and contents; returns width. draw=0 only measures */
static const char *net_icon(void) { return net == NET_WIFI ? "\U000f05a9" : net == NET_ETH ? "\U000f0200" : "\U000f05aa"; }
static const char *bt_icon(void) { return bt == BT_CONN ? "\U000f00b1" : bt == BT_ON ? "\U000f00af" : "\U000f00b2"; }
static const char *vol_icon(void) {
    if (muted) return "\U000f075f";
    static const char *ic[] = { "\U000f057f", "\U000f0580", "\U000f057e" };
    int i = vol / (100 / 3); if (i > 2) i = 2; if (i < 0) i = 0; return ic[i];
}
static void bat_text(char *out, size_t n) {
    static const char *ic[] = { "", "", "", "", "" };
    int i = bat_cap / 20; if (i > 4) i = 4; if (i < 0) i = 0;
    int chg = !strcmp(bat_status, "Charging") || !strcmp(bat_status, "Not charging");
    char pct[16] = ""; if (bat_pct) snprintf(pct, sizeof pct, " %d%%", bat_cap);
    snprintf(out, n, "%s%s%s", ic[i], chg ? " " : "", pct);
}

static void draw_vert(pixman_image_t *img, int bw, int bh);
static void draw(void) {
    if (!configured || !surf || !bar_w) return;
    int bw = BAR_VERT ? vbar_w : bar_w, bh = BAR_VERT ? bar_w : BAR_H;
    Buf *b = get_buf(bw, bh);
    if (!b) { need_draw = 1; return; }   /* both busy: try again on release */
    need_draw = 0;
    pixman_image_t *img = b->img;
    fill_a(img, 0, 0, bw, bh, th_bg, bar_alpha);
    nareas = 0;
    if (BAR_VERT) { draw_vert(img, bw, bh); goto moved; }

    /* left */
    int x = 0, w;
    const char *logo = BAR_LOGO;
    w = 12 + text_w(logo) + 12;
    add_area(x, x + w, A_LOGO, 0);
    if (hover == nareas - 1) fill(img, x, 0, w, BAR_H, C_FG);
    text(img, x + 12, logo, hover == nareas - 1 ? th_bg : C_FG); x += w;
    if (*appname) {
        w = 4 + text_w(appname) + 10;
        add_area(x, x + w, A_APP, 0);
        if (hover == nareas - 1) fill(img, x, 0, w, BAR_H, C_FG);
        text(img, x + 4, appname, hover == nareas - 1 ? th_bg : C_FG); x += w;
    }
    for (int i = 0; i < 5; i++) {
        w = 8 + text_w(M_LABEL[i]) + 8;
        add_area(x, x + w, A_FILE + i, 0);
        if (hover == nareas - 1) fill(img, x, 0, w, BAR_H, C_FG);
        text(img, x + 8, M_LABEL[i], hover == nareas - 1 ? th_bg : C_FG); x += w;
    }

    /* right, from the edge inwards */
    x = bar_w;
    w = 9 + text_w(clock_text) + 12; x -= w; add_area(x, x + w, A_CLOCK, 0); text(img, x + 9, clock_text, C_FG);
    { const char *s = notif_dnd ? "\U000f009b" : notif_unread ? "\U000f009a" : "\U000f009c";   /* bell-off = DND, filled = unread, outline = all read */
      w = 9 + text_w(s) + 9; x -= w; add_area(x, x + w, A_BELL, 0); text(img, x + 9, s, C_FG); }   /* always white (2026-11-30) */
    if (bat_cap >= 0) {
        char bt_[32]; bat_text(bt_, sizeof bt_);
        w = 9 + text_w(bt_) + 9; x -= w; add_area(x, x + w, A_BAT, 0);
        uint32_t fg = C_FG;
        if (strcmp(bat_status, "Charging") && bat_cap <= 20) { fill(img, x, 0, w, BAR_H, bat_cap <= 10 ? th_bright : C_FG); fg = th_bg; }
        text(img, x + 9, bt_, fg);
    }
    if (vol >= 0) { const char *s = vol_icon(); w = 9 + text_w(s) + 9; x -= w; add_area(x, x + w, A_VOL, 0); text(img, x + 9, s, muted ? C_GREY : C_FG); }
    { const char *s = bt_icon(); w = 9 + text_w(s) + 9; x -= w; add_area(x, x + w, A_BT, 0); text(img, x + 9, s, bt >= BT_OFF ? C_GREY : C_FG); }
    { const char *s = net_icon(); w = 9 + text_w(s) + 9; x -= w; add_area(x, x + w, A_NET, 0); text(img, x + 9, s, net >= NET_DOWN ? C_GREY : C_FG); }
    int shown = 0;
    for (int i = 0; i < nitems; i++) if (!items[i]->passive) shown++;
    if (shown) {
        x -= 9;
        int yi = (BAR_H - TRAY_ICON) / 2, first = 1;
        for (int i = nitems - 1; i >= 0; i--) {
            Item *it = items[i];
            if (it->passive) continue;
            if (!first) x -= TRAY_GAP;
            first = 0; x -= TRAY_ICON;
            int ax0 = x - (TRAY_GAP / 2), ax1 = x + TRAY_ICON + TRAY_GAP / 2;
            add_area(ax0, ax1, A_TRAY, i);
            if (it->attention) fill(img, x - 2, yi - 2, TRAY_ICON + 4, TRAY_ICON + 4, C_FG);
            if (it->icon) pixman_image_composite32(PIXMAN_OP_OVER, it->icon, NULL, img, 0, 0, 0, 0, x, yi, TRAY_ICON, TRAY_ICON);
            else { int tw = text_w(it->letter); text(img, x + (TRAY_ICON - tw) / 2, it->letter, it->attention ? th_bg : C_FG); }
        }
        x -= 9;
    }

moved:
    if ((anim && anim_ms > 0) || desk_ms > 0) {   /* move / fade the finished picture; the uncovered part is see-through */
        double off = 0, dp = 0;
        if (anim && anim_ms > 0) {
            double p = (now_ms() - anim_t0) / (double)anim_ms; p = p < 0 ? 0 : p > 1 ? 1 : p;
            double e = anim_curve == 1 ? p : anim_curve == 2 ? p * p * (3 - 2 * p) : ease(p); off = anim == AN_IN ? 1 - e : e;
        }
        if (desk_ms > 0) { double p = (now_ms() - desk_t0) / (double)desk_ms; p = p < 0 ? 0 : p > 1 ? 1 : p; dp = ease(p); }
        uint32_t *px = (uint32_t *)b->data;
        double fy = off * anim_dy + dp * desk_dy, fx = off * anim_dx + dp * desk_dx;
        int dy = (int)(fy < 0 ? fy - .5 : fy + .5), dx = (int)(fx < 0 ? fx - .5 : fx + .5);
        if (dy > bh) dy = bh;
        if (dy < -bh) dy = -bh;
        if (dx > bw) dx = bw;
        if (dx < -bw) dx = -bw;
        size_t row = (size_t)bw * 4;
        if (dy < 0) { memmove(px, px + (size_t)(-dy) * bw, (size_t)(bh + dy) * row); memset(px + (size_t)(bh + dy) * bw, 0, (size_t)(-dy) * row); }
        else if (dy > 0) { memmove(px + (size_t)dy * bw, px, (size_t)(bh - dy) * row); memset(px, 0, (size_t)dy * row); }
        if (dx) for (int y = 0; y < bh; y++) {
            uint32_t *r = px + (size_t)y * bw;
            if (dx > 0) { memmove(r + dx, r, (size_t)(bw - dx) * 4); memset(r, 0, (size_t)dx * 4); }
            else { memmove(r, r - dx, (size_t)(bw + dx) * 4); memset(r + bw + dx, 0, (size_t)(-dx) * 4); }
        }
        if (anim_fade || (desk_ms > 0 && desk_fade)) {   /* premultiplied ARGB: scale every channel */
            double keep = (anim_fade ? 1 - off : 1) * (desk_ms > 0 && desk_fade ? 1 - dp : 1);
            unsigned f = (unsigned)(keep * 256 + .5); if (f > 256) f = 256;
            for (size_t i = 0, n = (size_t)bw * bh; i < n; i++) {
                uint32_t c = px[i];
                px[i] = (((c >> 24) * f >> 8) << 24) | ((((c >> 16) & 255) * f >> 8) << 16) | ((((c >> 8) & 255) * f >> 8) << 8) | ((c & 255) * f >> 8);
            }
        }
    }
    wl_surface_attach(surf, b->wb, 0, 0);
    wl_surface_damage_buffer(surf, 0, 0, bw, bh);
    wl_surface_commit(surf);
    b->busy = 1;
}

/* ---------------------------------------------------------------- the bar as a column (left/right, 2026-12-03) */
/* user: "make it upright… so it goes 1 letter at a time, not a word": as thick as the top bar (BAR_H), every label
 * runs down one upright letter per cell, each letter centred; icons take one cell. A space is a third of a cell. If
 * everything doesn't fit the screen height: the clock drops its date (time only), then the app name goes. */
static int vbar_width(void) { return BAR_H; }
#define VPAD 6   /* space above and below each item */
static int vcell(void) { return font->ascent + font->descent + 1; }
static int vlen(const char *s) {   /* height of s written downwards */
    int h = 0;
    for (const char *p = s; *p; ) { uint32_t c = utf8_next(&p); h += c == ' ' ? vcell() / 3 : vcell(); }
    return h;
}
static void vdraw(pixman_image_t *img, int bw, int y, const char *s, uint32_t rgb) {   /* s downwards from y */
    char one[8];
    for (const char *p = s; *p; ) {
        const char *q = p; uint32_t c = utf8_next(&p);
        if (c == ' ') { y += vcell() / 3; continue; }
        size_t n = p - q; if (n >= sizeof one) n = sizeof one - 1; memcpy(one, q, n); one[n] = 0;
        text_at(img, (bw - text_w(one)) / 2, y + font->ascent, one, rgb);
        y += vcell();
    }
}
/* one item at y (or ending at y when up = 1): area + hover + letters; returns the next free y */
static int vitem(pixman_image_t *img, int bw, int y, int up, const char *s, int kind, int idx, uint32_t rgb, uint32_t hl) {
    int h = VPAD + vlen(s) + VPAD, y0 = up ? y - h : y;
    add_area(y0, y0 + h, kind, idx);
    int hv = hoverable(kind) && hover == nareas - 1;
    if (hv || hl) fill(img, 0, y0, bw, h, hl ? hl : C_FG);
    vdraw(img, bw, y0 + VPAD, s, hv || hl ? th_bg : rgb);
    return up ? y0 : y0 + h;
}
static void appname_short(char *o, size_t n) {   /* at most 8 letters, then … */
    int k = 0; const char *p = appname;
    while (*p && k < 8) { utf8_next(&p); k++; }
    snprintf(o, n, "%.*s%s", (int)(p - appname), appname, *p ? "…" : "");
}
static void clock_time_only(char *o, size_t n) {   /* the clock from its first word with a ':' */
    char t[128]; snprintf(t, sizeof t, "%s", clock_text);
    char *c = strchr(t, ':'); char *st = c; while (st && st > t && st[-1] != ' ') st--;
    snprintf(o, n, "%s", st ? st : t);
}
static void draw_vert(pixman_image_t *img, int bw, int bh) {
    char app[64] = "", clk[128]; appname_short(app, sizeof app); snprintf(clk, sizeof clk, "%s", clock_text);
    /* how much room things take, to decide what to drop */
    int top = VPAD * 2 + vlen(BAR_LOGO);
    for (int i = 0; i < 5; i++) top += VPAD * 2 + vlen(M_LABEL[i]);
    int bot = VPAD * 2 + vlen(clk) + 6 * (VPAD * 2 + vcell());
    for (int i = 0; i < nitems; i++) if (!items[i]->passive) bot += BAR_H;
    int apph = *app ? VPAD * 2 + vlen(app) : 0;
    if (top + apph + bot > bh) { char t[128]; clock_time_only(t, sizeof t); bot -= vlen(clk) - vlen(t); snprintf(clk, sizeof clk, "%s", t); }
    if (top + apph + bot > bh) app[0] = 0;
    /* top: logo, app name, menus */
    int y = 0;
    y = vitem(img, bw, y, 0, BAR_LOGO, A_LOGO, 0, C_FG, 0);
    if (*app) y = vitem(img, bw, y, 0, app, A_APP, 0, C_FG, 0);
    for (int i = 0; i < 5; i++) y = vitem(img, bw, y, 0, M_LABEL[i], A_FILE + i, 0, C_FG, 0);
    /* bottom, from the end upwards: clock, bell, battery, volume, Bluetooth, network, tray */
    int e = bh;
    e = vitem(img, bw, e, 1, clk, A_CLOCK, 0, C_FG, 0);
    e = vitem(img, bw, e, 1, notif_dnd ? "\U000f009b" : notif_unread ? "\U000f009a" : "\U000f009c", A_BELL, 0, C_FG, 0);
    if (bat_cap >= 0) {
        char bt_[32]; bat_text(bt_, sizeof bt_);
        int low = strcmp(bat_status, "Charging") && bat_cap <= 20;
        e = vitem(img, bw, e, 1, bt_, A_BAT, 0, C_FG, low ? (uint32_t)(bat_cap <= 10 ? th_bright : C_FG) : 0u);
    }
    if (vol >= 0) e = vitem(img, bw, e, 1, vol_icon(), A_VOL, 0, muted ? C_GREY : C_FG, 0);
    e = vitem(img, bw, e, 1, bt_icon(), A_BT, 0, bt >= BT_OFF ? C_GREY : C_FG, 0);
    e = vitem(img, bw, e, 1, net_icon(), A_NET, 0, net >= NET_DOWN ? C_GREY : C_FG, 0);
    for (int i = nitems - 1; i >= 0; i--) {   /* tray icons, one cell each */
        Item *it = items[i];
        if (it->passive) continue;
        if (e - BAR_H < y) break;
        e -= BAR_H; add_area(e, e + BAR_H, A_TRAY, i);
        int xi = (bw - TRAY_ICON) / 2, yi = e + (BAR_H - TRAY_ICON) / 2;
        if (it->attention) fill(img, xi - 2, yi - 2, TRAY_ICON + 4, TRAY_ICON + 4, C_FG);
        if (it->icon) pixman_image_composite32(PIXMAN_OP_OVER, it->icon, NULL, img, 0, 0, 0, 0, xi, yi, TRAY_ICON, TRAY_ICON);
        else vdraw(img, bw, e + (BAR_H - vcell()) / 2, it->letter, it->attention ? th_bg : C_FG);
    }
}

/* ---------------------------------------------------------------- tray icons */
static pixman_image_t *scale_icon_sz(uint32_t *argb, int sw, int sh, int size) {
    pixman_image_t *src = pixman_image_create_bits(PIXMAN_a8r8g8b8, sw, sh, argb, sw * 4);
    pixman_image_t *dst = pixman_image_create_bits(PIXMAN_a8r8g8b8, size, size, NULL, size * 4);
    int big = sw > sh ? sw : sh;
    double f = (double)big / size;   /* source pixels per output pixel */
    int dw = (int)(sw / f + 0.5), dh = (int)(sh / f + 0.5);
    if (f != 1.0) {
        pixman_transform_t t;
        pixman_transform_init_scale(&t, pixman_double_to_fixed(f), pixman_double_to_fixed(f));
        pixman_image_set_transform(src, &t);
        int n; pixman_fixed_t *p = pixman_filter_create_separable_convolution(&n,
            pixman_double_to_fixed(f > 1 ? f : 1), pixman_double_to_fixed(f > 1 ? f : 1),
            PIXMAN_KERNEL_LINEAR, PIXMAN_KERNEL_LINEAR, PIXMAN_KERNEL_BOX, PIXMAN_KERNEL_BOX, 4, 4);
        pixman_image_set_filter(src, PIXMAN_FILTER_SEPARABLE_CONVOLUTION, p, n);
        free(p);
    }
    pixman_image_composite32(PIXMAN_OP_SRC, src, NULL, dst, 0, 0, 0, 0, (size - dw) / 2, (size - dh) / 2, dw, dh);
    pixman_image_unref(src);
    return dst;
}
static pixman_image_t *scale_icon(uint32_t *argb, int sw, int sh) { return scale_icon_sz(argb, sw, sh, TRAY_ICON); }
static void premul(uint32_t *px, size_t n) {
    for (size_t i = 0; i < n; i++) {
        uint32_t p = px[i], a = p >> 24;
        if (a == 255) continue;
        uint32_t r = ((p >> 16) & 0xff) * a / 255, g = ((p >> 8) & 0xff) * a / 255, b = (p & 0xff) * a / 255;
        px[i] = a << 24 | r << 16 | g << 8 | b;
    }
}
static pixman_image_t *load_png_sz(const char *path, int size) {
    png_image im; memset(&im, 0, sizeof im); im.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_file(&im, path)) return NULL;
    im.format = PNG_FORMAT_BGRA;   /* = native a8r8g8b8 on little endian */
    uint32_t *px = malloc(PNG_IMAGE_SIZE(im));
    if (!px || !png_image_finish_read(&im, NULL, px, 0, NULL)) { free(px); png_image_free(&im); return NULL; }
    premul(px, (size_t)im.width * im.height);
    pixman_image_t *r = scale_icon_sz(px, im.width, im.height, size);
    free(px);
    return r;
}
static pixman_image_t *load_png(const char *path) { return load_png_sz(path, TRAY_ICON); }
static int exists(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISREG(st.st_mode); }
/* find a PNG for an icon name: IconThemePath (recursively), the themes, pixmaps. Smallest size >= 16 wins. */
static int find_in_dir(const char *dir, const char *name, char *out, size_t n, int depth) {
    char p[1024]; snprintf(p, sizeof p, "%s/%s.png", dir, name);
    if (exists(p)) { snprintf(out, n, "%s", p); return 1; }
    if (depth <= 0) return 0;
    DIR *d = opendir(dir); if (!d) return 0;
    struct dirent *e; int found = 0;
    while (!found && (e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st; if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) found = find_in_dir(p, name, out, n, depth - 1);
    }
    closedir(d);
    return found;
}
static int icon_big;   /* 1: prefer 48px and up (notification icons) */
static int find_icon(const char *name, const char *theme_path, char *out, size_t n) {
    if (!name || !*name) return 0;
    if (name[0] == '/') { if (strstr(name, ".png") && exists(name)) { snprintf(out, n, "%s", name); return 1; } return 0; }
    if (theme_path && *theme_path && find_in_dir(theme_path, name, out, n, 4)) return 1;
    const char *home = getenv("HOME");
    char roots[4][512];
    snprintf(roots[0], 512, "%s/.local/share/icons", home);
    snprintf(roots[1], 512, "/usr/share/icons");
    snprintf(roots[2], 512, "%s/.local/share/flatpak/exports/share/icons", home);
    snprintf(roots[3], 512, "/var/lib/flatpak/exports/share/icons");
    static const char *themes[] = { "Adwaita", "hicolor" };
    static const char *small_first[] = { "16x16", "22x22", "24x24", "32x32", "48x48", "64x64", "128x128", "256x256", "512x512" };
    static const char *big_first[] = { "48x48", "64x64", "128x128", "256x256", "512x512", "32x32", "24x24", "22x22", "16x16" };
    const char **sizes = icon_big ? big_first : small_first;
    static const char *cats[] = { "apps", "status", "panel", "devices", "legacy", "actions" };
    char p[1024];
    for (int s = 0; s < 9; s++) for (int r = 0; r < 4; r++) for (int t = 0; t < 2; t++) for (int c = 0; c < 6; c++) {
        snprintf(p, sizeof p, "%s/%s/%s/%s/%s.png", roots[r], themes[t], sizes[s], cats[c], name);
        if (exists(p)) { snprintf(out, n, "%s", p); return 1; }
    }
    snprintf(p, sizeof p, "/usr/share/pixmaps/%s.png", name);
    if (exists(p)) { snprintf(out, n, "%s", p); return 1; }
    return 0;
}

/* ---------------------------------------------------------------- sd-bus helpers */
typedef int (*prop_fn)(sd_bus_message *m, const char *key, const char *sig, void *ud);
static int each_prop(sd_bus_message *m, prop_fn fn, void *ud) {
    int r = sd_bus_message_enter_container(m, 'a', "{sv}");
    if (r < 0) return r;
    while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
        const char *k, *sig;
        if (sd_bus_message_read(m, "s", &k) < 0) return -1;
        if (sd_bus_message_peek_type(m, NULL, &sig) < 0) return -1;
        if (!fn(m, k, sig, ud)) { if (sd_bus_message_skip(m, "v") < 0) return -1; }
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
    return 0;
}
/* read a variant's value of simple type into out (enter + read + exit) */
static int read_v(sd_bus_message *m, const char *sig, char type, void *out) {
    if (sig[0] != type || sig[1]) return 0;
    if (sd_bus_message_enter_container(m, 'v', sig) < 0) return 0;
    char t[2] = { type, 0 };
    sd_bus_message_read(m, t, out);
    sd_bus_message_exit_container(m);
    return 1;
}

/* ---------------------------------------------------------------- network (NetworkManager) */
typedef struct { int wifi_on; char type[64]; uint32_t state; } NetP;
static int net_prop(sd_bus_message *m, const char *k, const char *sig, void *ud) {
    NetP *p = ud;
    if (!strcmp(k, "WirelessEnabled")) return read_v(m, sig, 'b', &p->wifi_on);
    if (!strcmp(k, "State")) return read_v(m, sig, 'u', &p->state);
    if (!strcmp(k, "PrimaryConnectionType")) { const char *s = NULL; int r = read_v(m, sig, 's', &s); if (r && s) snprintf(p->type, sizeof p->type, "%s", s); return r; }
    return 0;
}
static int net_reply(sd_bus_message *m, void *ud, sd_bus_error *e) {
    (void)ud; (void)e;
    int old = net;
    if (sd_bus_message_is_method_error(m, NULL)) net = NET_DOWN;
    else {
        NetP p = { 1, "", 0 };
        each_prop(m, net_prop, &p);
        if (p.state >= 50 && !strcmp(p.type, "802-3-ethernet")) net = NET_ETH;
        else if (p.state >= 50) net = NET_WIFI;
        else if (!p.wifi_on) net = NET_OFF;
        else net = NET_DOWN;
    }
    if (old != (int)net) need_draw = 1;
    return 0;
}
static void net_query(void) {
    net_dirty = 0;
    sd_bus_call_method_async(sysbus, NULL, "org.freedesktop.NetworkManager", "/org/freedesktop/NetworkManager",
        "org.freedesktop.DBus.Properties", "GetAll", net_reply, NULL, "s", "org.freedesktop.NetworkManager");
}
static int net_sig(sd_bus_message *m, void *ud, sd_bus_error *e) { (void)m; (void)ud; (void)e; net_dirty = 1; return 0; }

/* ---------------------------------------------------------------- bluetooth (BlueZ) */
typedef struct { int powered, any_adapter, connected; } BtP;
static int bt_adapter_prop(sd_bus_message *m, const char *k, const char *sig, void *ud) {
    if (!strcmp(k, "Powered")) { int v = 0; int r = read_v(m, sig, 'b', &v); if (v) ((BtP *)ud)->powered = 1; return r; }
    return 0;
}
static int bt_dev_prop(sd_bus_message *m, const char *k, const char *sig, void *ud) {
    if (!strcmp(k, "Connected")) { int v = 0; int r = read_v(m, sig, 'b', &v); if (v) ((BtP *)ud)->connected = 1; return r; }
    return 0;
}
static int bt_reply(sd_bus_message *m, void *ud, sd_bus_error *e) {
    (void)ud; (void)e;
    BtP p = { 0, 0, 0 };
    if (!sd_bus_message_is_method_error(m, NULL) && sd_bus_message_enter_container(m, 'a', "{oa{sa{sv}}}") >= 0) {
        while (sd_bus_message_enter_container(m, 'e', "oa{sa{sv}}") > 0) {
            const char *path; sd_bus_message_read(m, "o", &path);
            sd_bus_message_enter_container(m, 'a', "{sa{sv}}");
            while (sd_bus_message_enter_container(m, 'e', "sa{sv}") > 0) {
                const char *iface; sd_bus_message_read(m, "s", &iface);
                if (!strcmp(iface, "org.bluez.Adapter1")) { p.any_adapter = 1; each_prop(m, bt_adapter_prop, &p); }
                else if (!strcmp(iface, "org.bluez.Device1")) each_prop(m, bt_dev_prop, &p);
                else sd_bus_message_skip(m, "a{sv}");
                sd_bus_message_exit_container(m);
            }
            sd_bus_message_exit_container(m);
            sd_bus_message_exit_container(m);
        }
        sd_bus_message_exit_container(m);
    }
    int old = bt;
    bt = !p.any_adapter ? BT_NONE : !p.powered ? BT_OFF : p.connected ? BT_CONN : BT_ON;
    if (old != (int)bt) need_draw = 1;
    return 0;
}
static void bt_query(void) {
    bt_dirty = 0;
    sd_bus_call_method_async(sysbus, NULL, "org.bluez", "/", "org.freedesktop.DBus.ObjectManager",
        "GetManagedObjects", bt_reply, NULL, "");
}
static int bt_sig(sd_bus_message *m, void *ud, sd_bus_error *e) { (void)m; (void)ud; (void)e; bt_dirty = 1; return 0; }

/* ---------------------------------------------------------------- volume (PipeWire via its PulseAudio side) */
static void sink_cb(pa_context *c, const pa_sink_info *i, int eol, void *ud) {
    (void)c; (void)ud;
    if (eol || !i) return;
    int v = (int)((pa_cvolume_avg(&i->volume) * 100.0) / 0x10000 + 0.5);
    if (i->description) snprintf(sink_desc, sizeof sink_desc, "%s", i->description);
    if (v != vol || i->mute != muted) { vol = v; muted = i->mute; need_draw = 1; }
}
static int bt_sink;   /* default output is Bluetooth (bluez_output.*) */
static void keepawake_update(void);
static void server_cb(pa_context *c, const pa_server_info *i, void *ud) {
    (void)ud;
    if (!i || !i->default_sink_name) return;
    int b = !strncmp(i->default_sink_name, "bluez_output.", 13);
    if (b != bt_sink) { bt_sink = b; keepawake_update(); }
    pa_operation *o = pa_context_get_sink_info_by_name(c, i->default_sink_name, sink_cb, NULL);
    if (o) pa_operation_unref(o);
}
static void sub_cb(pa_context *c, int t, uint32_t idx, void *ud) { (void)c; (void)t; (void)idx; (void)ud; pa_dirty = 1; }
static void pa_state_cb(pa_context *c, void *ud) {
    (void)ud;
    int s = pa_context_get_state(c);
    if (s == PA_READY) {
        pa_context_set_subscribe_callback(c, sub_cb, NULL);
        pa_operation *o = pa_context_subscribe(c, 0x0001 | 0x0080, NULL, NULL);   /* sinks + server (default sink) */
        if (o) pa_operation_unref(o);
        pa_dirty = 1;
    } else if (s == PA_FAILED || s == PA_TERMINATED) {
        pa_retry_at = now_ms() + 2000;
    }
}
static void pa_connect(void) {
    if (pctx) { pa_context_disconnect(pctx); pa_context_unref(pctx); }
    pctx = pa_context_new(pa_mainloop_get_api(pml), "litebar");
    pa_context_set_state_callback(pctx, pa_state_cb, NULL);
    if (pa_context_connect(pctx, NULL, 1 | 2, NULL) < 0) pa_retry_at = now_ms() + 2000;   /* NOAUTOSPAWN | NOFAIL */
}

/* ---------------------------------------------------------------- battery + clock */
static int read_file(const char *p, char *out, size_t n) {
    int fd = open(p, O_RDONLY | O_CLOEXEC); if (fd < 0) return 0;
    ssize_t r = read(fd, out, n - 1); close(fd);
    if (r <= 0) return 0;
    out[r] = 0; while (r > 0 && (out[r - 1] == '\n' || out[r - 1] == ' ')) out[--r] = 0;
    return 1;
}
static char bat_dir[256];
static void bat_update(void) {
    if (!*bat_dir) {
        DIR *d = opendir("/sys/class/power_supply");
        struct dirent *e;
        while (d && (e = readdir(d))) if (!strncmp(e->d_name, "BAT", 3)) { snprintf(bat_dir, sizeof bat_dir, "/sys/class/power_supply/%s", e->d_name); break; }
        if (d) closedir(d);
        if (!*bat_dir) return;
    }
    char p[300], v[64];
    snprintf(p, sizeof p, "%s/capacity", bat_dir);
    int cap = read_file(p, v, sizeof v) ? atoi(v) : -1;
    snprintf(p, sizeof p, "%s/status", bat_dir);
    if (!read_file(p, v, sizeof v)) v[0] = 0;
    if (cap != bat_cap || strcmp(v, bat_status)) { bat_cap = cap; snprintf(bat_status, sizeof bat_status, "%s", v); need_draw = 1; }
}
/* power draw samples for the time-left estimate (2026-11-30): once a second while discharging; the estimate uses the
 * highest draw of the last 6 s, so a quiet moment doesn't promise too much time */
#define PW_WINDOW_MS 6000
static struct { long long t, uw; } pw_s[16]; static int pw_n, pw_i;
static long long next_pw;
static long long bat_ll(const char *name) {
    char p[300], v[64]; snprintf(p, sizeof p, "%s/%s", bat_dir, name);
    return read_file(p, v, sizeof v) ? atoll(v) : -1;
}
static void pw_sample(void) {
    if (!*bat_dir || strcmp(bat_status, "Discharging")) { pw_n = 0; return; }
    long long pw = bat_ll("power_now");
    if (pw == -1) { long long c = bat_ll("current_now"), v = bat_ll("voltage_now"); if (c < 0) c = -c; pw = v > 0 ? c * (v / 1000) / 1000 : -1; }
    if (pw == -1) return;
    if (pw < 0) pw = -pw;   /* some batteries report discharge as negative */
    pw_s[pw_i].t = now_ms(); pw_s[pw_i].uw = pw; pw_i = (pw_i + 1) % 16; if (pw_n < 16) pw_n++;
}
static long long pw_max_recent(void) {   /* highest draw (µW) in the last PW_WINDOW_MS, -1 if none */
    long long now = now_ms(), m = -1;
    for (int i = 0; i < pw_n; i++) if (now - pw_s[i].t <= PW_WINDOW_MS && pw_s[i].uw > m) m = pw_s[i].uw;
    return m;
}
static void clock_update(void) {
    time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
    char s[64]; strftime(s, sizeof s, clock_fmt, &tm);
    if (strcmp(s, clock_text)) { snprintf(clock_text, sizeof clock_text, "%s", s); need_draw = 1; }
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
    long long to_sec = 1000 - ts.tv_nsec / 1000000 + 20;
    next_clock = now_ms() + (strstr(clock_fmt, "%S") ? to_sec : (59 - tm.tm_sec) * 1000LL + to_sec);
}

/* ---------------------------------------------------------------- settings (from the waybar files) */
static char *slurp(const char *path) {
    FILE *f = fopen(path, "re"); if (!f) return NULL;
    char *b = NULL; size_t n = 0; FILE *m = open_memstream(&b, &n);
    char tmp[4096]; size_t k;
    while ((k = fread(tmp, 1, sizeof tmp, f)) > 0) fwrite(tmp, 1, k, m);
    fclose(f); fclose(m); return b;
}
/* value of "key": "..." inside the block that starts with "block": { */
static int json_get(const char *txt, const char *block, const char *key, char *out, size_t n) {
    char pat[64]; snprintf(pat, sizeof pat, "\"%s\": {", block);
    const char *b = strstr(txt, pat); if (!b) return 0;
    const char *e = strstr(b, "\n    }");
    snprintf(pat, sizeof pat, "\"%s\": \"", key);
    const char *k = strstr(b, pat); if (!k || (e && k > e)) return 0;
    k += strlen(pat);
    const char *q = strchr(k, '"'); if (!q) return 0;
    snprintf(out, n, "%.*s", (int)(q - k), k);
    return 1;
}
static void font_load(void) {
    char name[128]; snprintf(name, sizeof name, FONT, font_px);
    const char *names[] = { name };
    struct fcft_font *f = fcft_from_name(1, names, NULL);
    if (f) { if (font) fcft_destroy(font); font = f; }
}
static void theme_load(void) {
    char path[1024]; snprintf(path, sizeof path, "%s/.config/lite/theme.conf", getenv("HOME"));
    char *t = slurp(path); if (!t) return;
    int has_bright = 0;
    for (char *l = strtok(t, "\n"); l; l = strtok(NULL, "\n")) {
        char *eq = strchr(l, '='); if (!eq) continue; *eq = 0;
        char *v = eq + 1; if (*v == '#') v++;
        if (strlen(v) < 6) continue;
        uint32_t c = (uint32_t)strtoul(v, NULL, 16) & 0xffffff;
        if (!strcmp(l, "bg")) th_bg = c; else if (!strcmp(l, "fg")) th_fg = c; else if (!strcmp(l, "soft")) th_soft = c;
        else if (!strcmp(l, "dim")) th_dim = c; else if (!strcmp(l, "line")) th_line = c;
        else if (!strcmp(l, "bright")) { th_bright = c; has_bright = 1; }
    }
    if (!has_bright) th_bright = th_fg;
    free(t);
}
static void settings_load(void) {
    char path[1024], v[128]; const char *home = getenv("HOME");
    snprintf(path, sizeof path, "%s/.config/waybar/config.jsonc", home);
    char *t = slurp(path);
    if (t) {
        if (json_get(t, "clock", "format", v, sizeof v) && !strncmp(v, "{:", 2)) {
            size_t l = strlen(v); if (l > 3 && v[l - 1] == '}') { v[l - 1] = 0; snprintf(clock_fmt, sizeof clock_fmt, "%s", v + 2); }
        }
        bat_pct = json_get(t, "battery", "format", v, sizeof v) && strstr(v, "{capacity}");
        free(t);
    }
    snprintf(path, sizeof path, "%s/.config/waybar/style.css", home);
    int px = font_px;
    if ((t = slurp(path))) {
        for (char *p = t; (p = strchr(p, '*')); p++) {   /* first `* { ... font-size: Npx` */
            char *q = p + 1; while (*q == ' ' || *q == '\t' || *q == '\n') q++;
            if (*q != '{') continue;
            char *end = strchr(q, '}'), *f = strstr(q, "font-size:");
            if (!f || (end && f > end)) continue;
            px = atoi(f + 10); break;
        }
        free(t);
    }
    snprintf(path, sizeof path, "%s/.config/lite/prefs.json", home);
    bar_alpha = 255; bar_autohide = 0;
    if ((t = slurp(path))) {
        char *o = strstr(t, "\"barOpacity\":");
        if (o) { int pc = atoi(o + 13); pc = pc < 0 ? 0 : pc > 100 ? 100 : pc; bar_alpha = pc * 255 / 100; }
        if ((o = strstr(t, "\"barAutoHide\":"))) { o += 14; while (*o == ' ') o++; bar_autohide = !strncmp(o, "true", 4); }
        bar_anim = 0; bar_presumed = 0; bar_pos = 0;
        if ((o = strstr(t, "\"barPos\":"))) { int v = atoi(o + 9); bar_pos = v < 0 || v > 3 ? 0 : v; }
        if ((o = strstr(t, "\"barAnim\":"))) bar_anim = atoi(o + 10) == 1;
        if ((o = strstr(t, "\"barPresumedOff\":"))) { o += 17; while (*o == ' ') o++; bar_presumed = !strncmp(o, "true", 4); }
        bar_appear = 2; bar_appear_ms = 250;
        if ((o = strstr(t, "\"barAppear\":"))) { int v = atoi(o + 12); bar_appear = v < 0 || v > 2 ? 2 : v; }
        if ((o = strstr(t, "\"barAppearMs\":"))) { int v = atoi(o + 14); bar_appear_ms = v < 0 ? 0 : v > 3000 ? 3000 : v; }
        bar_appear_lin = (o = strstr(t, "\"barAppearCurve\":")) && atoi(o + 17) == 1;
        bar_pop_half = (o = strstr(t, "\"barPopHalf\":")) && (o += 13, strncmp(o + strspn(o, " "), "true", 4) == 0);
        pop_close_ms = 230;
        if ((o = strstr(t, "\"popupCloseMs\":"))) { int v = atoi(o + 15); pop_close_ms = v < 0 ? 0 : v > 3000 ? 3000 : v; }
        free(t);
    }
    if (px >= 8 && px <= 40 && (px != font_px || !font)) { font_px = px; font_load(); }
    clock_text[0] = 0; clock_update(); need_draw = 1;
}

/* ---------------------------------------------------------------- app name (Hyprland), like bar-appname */
static const char *pretty(const char *c) {
    static const struct { const char *a, *b; } map[] = {
        { "foot", "Terminal" }, { "footclient", "Terminal" }, { "kitty", "Terminal" }, { "yazi", "Files" },
        { "macshell-settings", "Settings" }, { "helium", "Helium" }, { "net.imput.helium", "Helium" },
        { "google-chrome", "Chrome" }, { "firefox-esr", "Firefox" }, { "org.kde.dolphin", "Dolphin" },
        { "obsidian", "Obsidian" }, { "md.obsidian.Obsidian", "Obsidian" }, { "code", "Code" },
        { "vesktop", "Discord" }, { "steam", "Steam" }, { "org.telegram.desktop", "Telegram" },
    };
    for (size_t i = 0; i < sizeof map / sizeof *map; i++) if (!strcmp(c, map[i].a)) return map[i].b;
    if (!strncmp(c, "libreoffice-", 12)) return "LibreOffice";
    return c;
}
static void set_app(const char *cls) {
    if (!strcmp(cls, "ds-popup") || !strcmp(cls, "file-picker")) return;
    const char *n = pretty(cls);
    if (strcmp(n, appname)) { snprintf(appname, sizeof appname, "%s", n); need_draw = 1; }
}
static int hypr_sock(const char *name) {
    const char *rt = getenv("XDG_RUNTIME_DIR"), *sig = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    if (!rt || !sig) return -1;
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "%s/hypr/%s/%s", rt, sig, name);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0) { close(fd); return -1; }
    return fd;
}
static void hypr_init(void) {
    int fd = hypr_sock(".socket.sock");
    if (fd >= 0) {
        if (write(fd, "activewindow", 12) == 12) {
            char buf[8192]; size_t n = 0; ssize_t r;
            while (n < sizeof buf - 1 && (r = read(fd, buf + n, sizeof buf - 1 - n)) > 0) n += r;
            buf[n] = 0;
            char *c = strstr(buf, "\n\tclass: ");
            if (c) { c += 9; char *e = strchr(c, '\n'); if (e) *e = 0; set_app(c); }
            else set_app("");
        }
        close(fd);
    }
    hyfd = hypr_sock(".socket2.sock");
    if (hyfd < 0) hy_retry_at = now_ms() + 1000;
}
static char *hypr_ask(const char *cmd) {   /* request on Hyprland's command socket; malloc'd reply or NULL */
    int fd = hypr_sock(".socket.sock"); if (fd < 0) return NULL;
    if (write(fd, cmd, strlen(cmd)) != (ssize_t)strlen(cmd)) { close(fd); return NULL; }
    size_t cap = 65536, n = 0; char *b = malloc(cap); ssize_t r;
    while ((r = read(fd, b + n, cap - 1 - n)) > 0) { n += r; if (n + 1 >= cap) b = realloc(b, cap *= 2); }
    close(fd); b[n] = 0; return b;
}
static void tiled_check(void) {
    if (!bar_autohide) { tiled_here = 0; return; }
    char *ws = hypr_ask("j/activeworkspace"), *cl = ws ? hypr_ask("j/clients") : NULL;
    int t = 0;
    if (ws && cl) {
        char *p = strstr(ws, "\"id\":"); int id = p ? atoi(p + 5) : 0;
        /* a desktop switch, whatever order Hyprland's events come in (activewindow arrives before workspacev2) */
        if (id > 0 && cur_ws > 0 && id != cur_ws) { ws_mv = id > cur_ws ? -1 : 1; prev_ws = cur_ws; }
        if (id > 0) cur_ws = id;
        for (char *c = strstr(cl, "\"address\":"); c; ) {
            char *nx = strstr(c + 1, "\"address\":"), save = 0;
            if (nx) { save = *nx; *nx = 0; }
            char *w = strstr(c, "\"workspace\":"), *wi = w ? strstr(w, "\"id\":") : NULL;
            if (wi && atoi(wi + 5) == id && strstr(c, "\"floating\": false") && strstr(c, "\"mapped\": true") && strstr(c, "\"hidden\": false")) t = 1;
            if (nx) *nx = save;
            if (t) break;
            c = nx;
        }
    }
    free(ws); free(cl); tiled_here = t;
    if (getenv("LITEBAR_DEBUG")) fprintf(stderr, "tiled_check: autohide=%d tiled=%d surf=%p visible=%d\n", bar_autohide, t, (void *)surf, visible);
}
/* Hyprland's workspace animation: duration (speed x 100 ms), bezier, and whether it slides sideways */
static double bz_coord(double t, double a, double b) { double u = 1 - t; return 3 * u * u * t * a + 3 * u * t * t * b + t * t * t; }
static double ease(double x) {
    if (x <= 0) return 0;
    if (x >= 1) return 1;
    double lo = 0, hi = 1, t = x;
    for (int i = 0; i < 30; i++) { t = (lo + hi) / 2; if (bz_coord(t, bz[0], bz[2]) < x) lo = t; else hi = t; }
    return bz_coord(t, bz[1], bz[3]);
}
static const char *anim_field(const char *blk, const char *key, char *out, size_t n) {
    char pat[32]; snprintf(pat, sizeof pat, "\t\t%s: ", key);
    const char *k = strstr(blk, pat), *end = strstr(blk + 1, "\tname: ");
    if (!k || (end && k > end)) { *out = 0; return NULL; }
    k += strlen(pat); size_t l = strcspn(k, "\n"); if (l >= n) l = n - 1; memcpy(out, k, l); out[l] = 0; return out;
}
static void anim_load(void) {
    char *a = hypr_ask("animations"); if (!a) return;
    char v[64], bzn[64] = "default";
    const char *blk = strstr(a, "\tname: workspaces\n");
    if (blk && anim_field(blk, "overriden", v, sizeof v) && atoi(v) == 0) blk = strstr(a, "\tname: global\n");
    if (blk) {
        if (anim_field(blk, "enabled", v, sizeof v) && atoi(v) == 0) ws_ms = 0;
        else if (anim_field(blk, "speed", v, sizeof v)) ws_ms = (int)(atof(v) * 100);
        /* style: slide | slidevert | fade | slidefade N% | slidefadevert N% (empty = slide) */
        ws_dxf = 1; ws_dyf = 0; ws_fade = 0;
        if (anim_field(blk, "style", v, sizeof v) && *v) {
            char *pc = strchr(v, '%'); double fr = 1;
            if (pc) { char *q = pc; while (q > v && (isdigit((unsigned char)q[-1]) || q[-1] == '.')) q--; fr = atof(q) / 100; }
            int vert = strstr(v, "vert") != NULL;
            if (!strncmp(v, "fade", 4)) { ws_dxf = 0; ws_fade = 1; }
            else if (!strncmp(v, "slidefade", 9)) { ws_dxf = vert ? 0 : fr; ws_dyf = vert ? fr : 0; ws_fade = 1; }
            else if (vert) { ws_dxf = 0; ws_dyf = 1; }
        }
        if (anim_field(blk, "bezier", v, sizeof v) && *v) snprintf(bzn, sizeof bzn, "%s", v);
    }
    char pat[96]; snprintf(pat, sizeof pat, "\tname: %s\n\t\tX0: ", bzn);
    const char *b = strstr(a, "beziers:"); b = b ? strstr(b, pat) : NULL;
    if (b) { b += strlen(pat) - 6; double q[4]; const char *keys[] = { "X0: ", "Y0: ", "X1: ", "Y1: " }; int ok = 1;
             for (int i = 0; i < 4; i++) { const char *k = strstr(b, keys[i]); if (!k) { ok = 0; break; } q[i] = atof(k + 4); }
             if (ok) memcpy(bz, q, sizeof q); }
    free(a);
    if ((a = hypr_ask("j/monitors"))) {   /* logical screen height, for vertical desktop slides */
        char *h = strstr(a, "\"height\":"), *sc = strstr(a, "\"scale\":"), *wd = strstr(a, "\"width\":");
        double hh = h ? atof(h + 9) : 0, ss = sc ? atof(sc + 8) : 1, ww = wd ? atof(wd + 8) : 0;
        if (hh > 0) scr_h = hh / (ss > 0 ? ss : 1);
        if (ww > 0) scr_w = ww / (ss > 0 ? ss : 1);
        free(a);
    }
    if (getenv("LITEBAR_DEBUG")) fprintf(stderr, "anim_load: ws_ms=%d dx=%.2f dy=%.2f fade=%d scr_h=%.0f bezier=%.2f,%.2f,%.2f,%.2f\n", ws_ms, ws_dxf, ws_dyf, ws_fade, scr_h, bz[0], bz[1], bz[2], bz[3]);
}
static void bar_recheck(void) {
    ws_mv = 0; tiled_check(); int mv = ws_mv; ws_mv = 0;
    if (mv) presumed_hide = bar_presumed;
    else if (prev_tiled && !tiled_here) presumed_hide = 0;
    prev_tiled = tiled_here;
    bar_update_ex(mv, 0);
}
static char hybuf[8192]; static size_t hylen;
static void hypr_read(void) {
    ssize_t r = read(hyfd, hybuf + hylen, sizeof hybuf - 1 - hylen);
    if (r <= 0) { close(hyfd); hyfd = -1; hylen = 0; hy_retry_at = now_ms() + 1000; return; }
    hylen += r; hybuf[hylen] = 0;
    char *s = hybuf, *nl; int recheck = 0;
    while ((nl = strchr(s, '\n'))) {
        *nl = 0;
        static const char *const ev[] = { "openwindow>>", "closewindow>>", "movewindow", "workspace", "focusedmon", "changefloatingmode>>", "activewindow>>", "activespecial", NULL };
        for (int i = 0; ev[i]; i++) if (!strncmp(s, ev[i], strlen(ev[i]))) recheck = 1;
        if (!strncmp(s, "activewindow>>", 14)) {
            char *c = s + 14, *comma = strchr(c, ','); if (comma) *comma = 0;
            popup_open = !strcmp(c, "ds-popup");
            if (popup_open) { tip_hide(); tip_kind = -1; }
            set_app(c);
        }
        s = nl + 1;
    }
    hylen = strlen(s); memmove(hybuf, s, hylen);
    if (hylen >= sizeof hybuf - 1) hylen = 0;
    if (recheck && bar_autohide) bar_recheck();
}

/* ---------------------------------------------------------------- tray: items */
static void item_free(Item *it) {
    if (it->sig) sd_bus_slot_unref(it->sig);
    if (it->icon) pixman_image_unref(it->icon);
    free(it->bus); free(it->path); free(it->sender); free(it->id); free(it->menu); free(it);
}
typedef struct {
    char *icon_name, *att_name, *theme_path, *title, *id, *status, *menu; int is_menu;
    uint32_t *pix, *att_pix; int pw, ph, aw, ah;
} ItemP;
/* pick the pixmap closest to (and not smaller than) the bar size from a(iiay) */
static int read_pixmaps(sd_bus_message *m, uint32_t **out, int *ow, int *oh) {
    if (sd_bus_message_enter_container(m, 'v', "a(iiay)") < 0) return 0;
    sd_bus_message_enter_container(m, 'a', "(iiay)");
    while (sd_bus_message_enter_container(m, 'r', "iiay") > 0) {
        int32_t w, h; const void *d; size_t n;
        sd_bus_message_read(m, "ii", &w, &h);
        sd_bus_message_read_array(m, 'y', &d, &n);
        sd_bus_message_exit_container(m);
        if (w <= 0 || h <= 0 || n < (size_t)w * h * 4) continue;
        int better = !*out || (*ow < TRAY_ICON ? w > *ow : (w >= TRAY_ICON && w < *ow));
        if (!better) continue;
        free(*out); *out = malloc((size_t)w * h * 4); *ow = w; *oh = h;
        const uint8_t *b = d;
        for (int i = 0; i < w * h; i++) (*out)[i] = (uint32_t)b[4*i] << 24 | b[4*i+1] << 16 | b[4*i+2] << 8 | b[4*i+3];
    }
    sd_bus_message_exit_container(m);
    sd_bus_message_exit_container(m);
    return 1;
}
static int item_prop(sd_bus_message *m, const char *k, const char *sig, void *ud) {
    ItemP *p = ud; const char *s = NULL; int r;
#define STR(name, field) if (!strcmp(k, name)) { r = read_v(m, sig, sig[0] == 'o' ? 'o' : 's', &s); if (r && s) { free(p->field); p->field = strdup(s); } return r; }
    STR("IconName", icon_name) STR("AttentionIconName", att_name) STR("IconThemePath", theme_path)
    STR("Title", title) STR("Id", id) STR("Status", status) STR("Menu", menu)
#undef STR
    if (!strcmp(k, "ItemIsMenu")) return read_v(m, sig, 'b', &p->is_menu);
    if (!strcmp(k, "IconPixmap") && !strcmp(sig, "a(iiay)")) return read_pixmaps(m, &p->pix, &p->pw, &p->ph);
    if (!strcmp(k, "AttentionIconPixmap") && !strcmp(sig, "a(iiay)")) return read_pixmaps(m, &p->att_pix, &p->aw, &p->ah);
    return 0;
}
static int item_reply(sd_bus_message *m, void *ud, sd_bus_error *e) {
    (void)e;
    Item *it = ud;
    int alive = 0;
    for (int i = 0; i < nitems; i++) if (items[i] == it) alive = 1;
    if (!alive || sd_bus_message_is_method_error(m, NULL)) return 0;
    ItemP p; memset(&p, 0, sizeof p);
    each_prop(m, item_prop, &p);
    it->passive = p.status && !strcmp(p.status, "Passive");
    it->attention = p.status && !strcmp(p.status, "NeedsAttention");
    it->item_is_menu = p.is_menu;
    free(it->menu); it->menu = p.menu && strcmp(p.menu, "/") ? strdup(p.menu) : NULL;
    free(it->id); it->id = xstrdup(p.title && *p.title ? p.title : p.id);
    pixman_image_t *icon = NULL; char path[1024];
    const char *name = it->attention && p.att_name && *p.att_name ? p.att_name : p.icon_name;
    if (it->attention && p.att_pix) { premul(p.att_pix, (size_t)p.aw * p.ah); icon = scale_icon(p.att_pix, p.aw, p.ah); }
    if (!icon && name && *name && find_icon(name, p.theme_path, path, sizeof path)) icon = load_png(path);
    if (!icon && p.pix) { premul(p.pix, (size_t)p.pw * p.ph); icon = scale_icon(p.pix, p.pw, p.ph); }
    if (it->icon) pixman_image_unref(it->icon);
    it->icon = icon;
    const char *l = it->id && *it->id ? it->id : "?"; const char *q = l; utf8_next(&q);
    snprintf(it->letter, sizeof it->letter, "%.*s", (int)(q - l), l);
    if (it->letter[0] >= 'a' && it->letter[0] <= 'z') it->letter[0] -= 32;
    free(p.icon_name); free(p.att_name); free(p.theme_path); free(p.title); free(p.id); free(p.status); free(p.menu);
    free(p.pix); free(p.att_pix);
    need_draw = 1;
    return 0;
}
static void item_query(Item *it) {
    sd_bus_call_method_async(userbus, NULL, it->bus, it->path, "org.freedesktop.DBus.Properties", "GetAll",
        item_reply, it, "s", "org.kde.StatusNotifierItem");
}
static int item_sig(sd_bus_message *m, void *ud, sd_bus_error *e) { (void)m; (void)e; item_query(ud); return 0; }

static void watcher_emit(const char *signal, const char *arg) {
    if (arg) sd_bus_emit_signal(userbus, "/StatusNotifierWatcher", "org.kde.StatusNotifierWatcher", signal, "s", arg);
    else sd_bus_emit_signal(userbus, "/StatusNotifierWatcher", "org.kde.StatusNotifierWatcher", signal, "");
}
static void item_remove(int i) {
    char full[1024]; snprintf(full, sizeof full, "%s%s", items[i]->bus, items[i]->path);
    item_free(items[i]);
    memmove(items + i, items + i + 1, (nitems - i - 1) * sizeof *items); nitems--;
    watcher_emit("StatusNotifierItemUnregistered", full);
    need_draw = 1;
}
static int m_reg_item(sd_bus_message *m, void *ud, sd_bus_error *e) {
    (void)ud; (void)e;
    const char *svc; if (sd_bus_message_read(m, "s", &svc) < 0) return -EINVAL;
    const char *sender = sd_bus_message_get_sender(m);
    const char *bus = svc[0] == '/' ? sender : svc, *path = svc[0] == '/' ? svc : "/StatusNotifierItem";
    for (int i = 0; i < nitems; i++) if (!strcmp(items[i]->bus, bus) && !strcmp(items[i]->path, path)) return sd_bus_reply_method_return(m, "");
    if (nitems < 32) {
        Item *it = calloc(1, sizeof *it);
        it->bus = strdup(bus); it->path = strdup(path); it->sender = xstrdup(sender); it->id = strdup("");
        strcpy(it->letter, "?");
        it->passive = 1;   /* hidden until its properties arrive */
        items[nitems++] = it;
        sd_bus_match_signal(userbus, &it->sig, bus, path, "org.kde.StatusNotifierItem", NULL, item_sig, it);
        item_query(it);
        char full[1024]; snprintf(full, sizeof full, "%s%s", bus, path);
        watcher_emit("StatusNotifierItemRegistered", full);
    }
    return sd_bus_reply_method_return(m, "");
}
static int m_reg_host(sd_bus_message *m, void *ud, sd_bus_error *e) { (void)ud; (void)e; return sd_bus_reply_method_return(m, ""); }
static int p_items(sd_bus *b, const char *path, const char *iface, const char *prop, sd_bus_message *r, void *ud, sd_bus_error *e) {
    (void)b; (void)path; (void)iface; (void)prop; (void)ud; (void)e;
    sd_bus_message_open_container(r, 'a', "s");
    for (int i = 0; i < nitems; i++) { char full[1024]; snprintf(full, sizeof full, "%s%s", items[i]->bus, items[i]->path); sd_bus_message_append(r, "s", full); }
    return sd_bus_message_close_container(r);
}
static int p_true(sd_bus *b, const char *path, const char *iface, const char *prop, sd_bus_message *r, void *ud, sd_bus_error *e) {
    (void)b; (void)path; (void)iface; (void)prop; (void)ud; (void)e; return sd_bus_message_append(r, "b", 1);
}
static int p_ver(sd_bus *b, const char *path, const char *iface, const char *prop, sd_bus_message *r, void *ud, sd_bus_error *e) {
    (void)b; (void)path; (void)iface; (void)prop; (void)ud; (void)e; return sd_bus_message_append(r, "i", 0);
}
static const sd_bus_vtable watcher_vt[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("RegisterStatusNotifierItem", "s", "", m_reg_item, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RegisterStatusNotifierHost", "s", "", m_reg_host, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("RegisteredStatusNotifierItems", "as", p_items, 0, 0),
    SD_BUS_PROPERTY("IsStatusNotifierHostRegistered", "b", p_true, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("ProtocolVersion", "i", p_ver, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_SIGNAL("StatusNotifierItemRegistered", "s", 0),
    SD_BUS_SIGNAL("StatusNotifierItemUnregistered", "s", 0),
    SD_BUS_SIGNAL("StatusNotifierHostRegistered", "", 0),
    SD_BUS_VTABLE_END
};
static int name_owner_changed(sd_bus_message *m, void *ud, sd_bus_error *e) {
    (void)ud; (void)e;
    const char *name, *old, *new_;
    if (sd_bus_message_read(m, "sss", &name, &old, &new_) < 0 || *new_) return 0;
    for (int i = nitems - 1; i >= 0; i--)
        if (!strcmp(items[i]->bus, name) || !strcmp(items[i]->sender, name)) item_remove(i);
    return 0;
}

/* ---------------------------------------------------------------- tray: clicks and menus */
static char *clean_label(const char *s) {   /* drop _ mnemonics ("__" = "_"), "|" would split menu-tui's shortcut */
    char *o = malloc(strlen(s) * 1 + 1), *d = o;
    for (; *s; s++) {
        if (*s == '_') { if (s[1] == '_') { *d++ = '_'; s++; } continue; }
        *d++ = *s == '|' ? '/' : *s;
    }
    *d = 0; return o;
}
static void ments_clear(void) { for (int i = 0; i < nments; i++) free(ments[i].label); nments = 0; }
static void ments_add(const char *label, int id) {
    if (nments >= 62) return;
    if (!label) { if (!nments || !ments[nments - 1].label) return; }   /* no leading/double separators */
    ments[nments].label = label ? strdup(label) : NULL; ments[nments].id = id; nments++;
}
typedef struct { char *label; int visible, enabled, sep, toggle, checked, submenu; } MProps;
static int menu_prop(sd_bus_message *m, const char *k, const char *sig, void *ud) {
    MProps *p = ud; const char *s = NULL; int v, r;
    if (!strcmp(k, "label")) { r = read_v(m, sig, 's', &s); if (r && s) { free(p->label); p->label = clean_label(s); } return r; }
    if (!strcmp(k, "type")) { r = read_v(m, sig, 's', &s); if (r && s) p->sep = !strcmp(s, "separator"); return r; }
    if (!strcmp(k, "visible")) return read_v(m, sig, 'b', &p->visible);
    if (!strcmp(k, "enabled")) return read_v(m, sig, 'b', &p->enabled);
    if (!strcmp(k, "toggle-type")) { r = read_v(m, sig, 's', &s); if (r && s) p->toggle = *s != 0; return r; }
    if (!strcmp(k, "toggle-state")) { v = 0; r = read_v(m, sig, 'i', &v); if (r) p->checked = v == 1; return r; }
    if (!strcmp(k, "children-display")) { r = read_v(m, sig, 's', &s); if (r && s) p->submenu = !strcmp(s, "submenu"); return r; }
    return 0;
}
/* one layout node: (ia{sv}av); children are variants holding the same struct */
static void menu_node(sd_bus_message *m, const char *prefix, int depth) {
    int32_t id; sd_bus_message_read(m, "i", &id);
    MProps p = { NULL, 1, 1, 0, 0, 0, 0 };
    each_prop(m, menu_prop, &p);
    char label[512] = "";
    if (depth > 0 && p.visible) {
        if (p.sep) ments_add(NULL, 0);
        else {
            snprintf(label, sizeof label, "%s%s%s", prefix, p.toggle && p.checked ? "✓ " : "", p.label ? p.label : "");
            if (!p.submenu) ments_add(label, p.enabled ? id : -1);
        }
    }
    sd_bus_message_enter_container(m, 'a', "v");
    char sub[512];
    snprintf(sub, sizeof sub, "%s", depth > 0 && p.label ? p.label : "");
    if (*sub) strncat(sub, " › ", sizeof sub - strlen(sub) - 1);
    while (sd_bus_message_enter_container(m, 'v', "(ia{sv}av)") > 0) {
        sd_bus_message_enter_container(m, 'r', "ia{sv}av");
        if (p.visible && depth < 3) menu_node(m, depth > 0 ? sub : prefix, depth + 1);
        else sd_bus_message_skip(m, "ia{sv}av");
        sd_bus_message_exit_container(m);
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
    free(p.label);
}
static void menu_show(const char *popup_name) {
    while (nments && !ments[nments - 1].label) { nments--; }
    if (!nments || menu_fd >= 0) return;
    int w = 22;
    for (int i = 0; i < nments; i++) if (ments[i].label) {
        int n = 0; const char *s = ments[i].label; while (*s) { utf8_next(&s); n++; }
        if (n + 6 > w) w = n + 6;
    }
    char size[32]; snprintf(size, sizeof size, "%dx%d", w, nments + 2);
    int fds[2]; if (pipe2(fds, O_CLOEXEC) < 0) return;
    pid_t p = fork();
    if (p == 0) {
        child_reset();
        dup2(fds[1], 1);
        int dn = open("/dev/null", O_RDWR); dup2(dn, 0); dup2(dn, 2);
        const char *argv[80]; int a = 0;
        argv[a++] = "sh"; argv[a++] = "-c";
        argv[a++] = "n=$1 s=$2; shift 2; o=$(mktemp \"${XDG_RUNTIME_DIR:-/tmp}/litebar-menu.XXXXXX\") || exit 1; "
                    "POPUP_NAME=$n dsh popup \"$s\" menu-tui \"$o\" \"$@\"; cat \"$o\"; rm -f \"$o\"";
        argv[a++] = "litebar-menu"; argv[a++] = popup_name; argv[a++] = size;
        for (int i = 0; i < nments; i++) argv[a++] = ments[i].label ? ments[i].label : "-";
        argv[a] = NULL;
        execv("/bin/sh", (char **)argv); _exit(127);
    }
    close(fds[1]);
    if (p < 0) { close(fds[0]); return; }
    menu_fd = fds[0]; menu_pid = p; menu_len = 0;
}
static int layout_reply(sd_bus_message *m, void *ud, sd_bus_error *e) {
    (void)e;
    char *name = ud;
    ments_clear();
    if (!sd_bus_message_is_method_error(m, NULL)) {
        uint32_t rev; sd_bus_message_read(m, "u", &rev);
        if (sd_bus_message_enter_container(m, 'r', "ia{sv}av") > 0) { menu_node(m, "", 0); sd_bus_message_exit_container(m); }
    }
    menu_show(name);
    free(name);
    return 0;
}
static void tray_menu(Item *it, int idx) {
    if (!it->menu) return;
    free(menu_bus); free(menu_path); menu_bus = strdup(it->bus); menu_path = strdup(it->menu);
    sd_bus_call_method_async(userbus, NULL, it->bus, it->menu, "com.canonical.dbusmenu", "AboutToShow", NULL, NULL, "i", 0);
    char *name; if (asprintf(&name, "menu-tray-%d", idx) < 0) return;
    sd_bus_call_method_async(userbus, NULL, it->bus, it->menu, "com.canonical.dbusmenu", "GetLayout",
        layout_reply, name, "iias", 0, -1, 0);
}
static void menu_done(void) {
    close(menu_fd); menu_fd = -1;
    waitpid(menu_pid, NULL, 0);
    menu_out[menu_len] = 0;
    char *nl = strchr(menu_out, '\n'); if (nl) *nl = 0;
    if (!*menu_out || !menu_bus) return;
    for (int i = 0; i < nments; i++) if (ments[i].label && !strcmp(ments[i].label, menu_out)) {
        if (ments[i].id >= 0)
            sd_bus_call_method_async(userbus, NULL, menu_bus, menu_path, "com.canonical.dbusmenu", "Event", NULL, NULL,
                "isvu", ments[i].id, "clicked", "i", 0, (uint32_t)time(NULL));
        break;
    }
}
typedef struct { Item *it; int idx; } Act;
static int activate_reply(sd_bus_message *m, void *ud, sd_bus_error *e) {
    (void)e;
    Act *a = ud;
    int alive = 0;
    for (int i = 0; i < nitems; i++) if (items[i] == a->it) alive = 1;
    if (alive && sd_bus_message_is_method_error(m, NULL)) tray_menu(a->it, a->idx);   /* no Activate: show the menu */
    free(a);
    return 0;
}
static void tray_click(int idx, uint32_t button) {
    if (idx < 0 || idx >= nitems) return;
    Item *it = items[idx];
    if (button == 0x111 /* BTN_RIGHT */ || (button == 0x110 && it->item_is_menu)) { tray_menu(it, idx); return; }
    if (button == 0x110) {
        Act *a = malloc(sizeof *a); a->it = it; a->idx = idx;
        sd_bus_call_method_async(userbus, NULL, it->bus, it->path, "org.kde.StatusNotifierItem", "Activate",
            activate_reply, a, "ii", ptr_x, BAR_H);
    } else if (button == 0x112) {
        sd_bus_call_method_async(userbus, NULL, it->bus, it->path, "org.kde.StatusNotifierItem", "SecondaryActivate",
            NULL, NULL, "ii", ptr_x, BAR_H);
    }
}

/* ---------------------------------------------------------------- clicks */
static void close_popups(void) { if (popup_open) spawn("dsh close"); }
static void click(uint32_t button) {
    int L = button == 0x110, R = button == 0x111;
    /* clicks that open a popup leave it to dsh (it toggles/replaces); every other click on the bar,
     * including empty bar space, closes an open popup (2026-11-30) */
    int opens = 0;
    for (int i = 0; i < nareas; i++) {
        if (ptr_x < areas[i].x0 || ptr_x >= areas[i].x1) continue;
        switch (areas[i].kind) {
        case A_LOGO: case A_APP: case A_FILE: case A_EDIT: case A_VIEW: case A_WINDOW: case A_HELP:
            opens = L || (areas[i].kind == A_LOGO && R); break;
        case A_NET: case A_VOL: opens = L; break;
        case A_BT: case A_BAT: case A_CLOCK: case A_BELL: opens = L; break;
        case A_TRAY: opens = 1; break;   /* activate or its menu: an app window/menu takes focus anyway */
        }
        break;
    }
    if (!opens) close_popups();
    for (int i = 0; i < nareas; i++) {
        Area *a = &areas[i];
        if (ptr_x < a->x0 || ptr_x >= a->x1) continue;
        switch (a->kind) {
        case A_LOGO:   if (L) spawn("ds prefs"); else if (R) spawn("ds power"); break;
        case A_APP:    if (L) spawn("ds appmenu app"); break;
        case A_FILE:   if (L) spawn("ds appmenu file"); break;
        case A_EDIT:   if (L) spawn("ds appmenu edit"); break;
        case A_VIEW:   if (L) spawn("ds appmenu view"); break;
        case A_WINDOW: if (L) spawn("ds appmenu window"); break;
        case A_HELP:   if (L) spawn("ds appmenu help"); break;
        case A_NET:    if (L) spawn("ds wifi"); else if (R) spawn("toggle-wifi"); break;
        case A_BT:     if (L) spawn("ds bluetooth"); break;
        case A_VOL:    if (L) spawn("ds sound"); else if (R) spawn("wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle"); break;
        case A_BAT:    if (L) spawn("ds power-mode"); break;
        case A_CLOCK:  if (L) spawn("ds calendar"); break;
        case A_BELL:   if (L) spawn("ds notifications"); break;
        case A_TRAY:   tray_click(a->idx, button); break;
        }
        return;
    }
}
static void scroll(int dir) {
    for (int i = 0; i < nareas; i++)
        if (areas[i].kind == A_VOL && ptr_x >= areas[i].x0 && ptr_x < areas[i].x1)
            spawn(dir < 0 ? "wpctl set-volume -l 1.5 @DEFAULT_AUDIO_SINK@ 5%+" : "wpctl set-volume @DEFAULT_AUDIO_SINK@ 5%-");
}
/* ---------------------------------------------------------------- notification history */
static void notif_clean(char *s) { for (; *s; s++) if (*s == '\t' || *s == '\n' || *s == '\r') *s = ' '; }
static void notif_load(void) {   /* count entries and unread ones (newer than the .seen time) */
    char v[64]; long long seen = 0;
    if (read_file(notif_seen_path, v, sizeof v)) seen = atoll(v);
    int c = 0, u = 0; FILE *f = fopen(notif_path, "r"); char line[4096];
    while (f && fgets(line, sizeof line, f)) { if (line[0] == '\n') continue; c++; if (atoll(line) > seen) u++; }
    if (f) fclose(f);
    if (c != notif_count || u != notif_unread) { notif_count = c; notif_unread = u; need_draw = 1; }
}
static char dnd_path[512];
static void dnd_load(void) {   /* Do Not Disturb = the file ~/.local/state/lite/dnd exists */
    int d = access(dnd_path, F_OK) == 0;
    if (d != notif_dnd) { notif_dnd = d; need_draw = 1; }
}
static void notif_record(const char *app, const char *sum, const char *body) {
    char a[128], su[512], bo[1024];
    snprintf(a, sizeof a, "%s", app ? app : ""); snprintf(su, sizeof su, "%s", sum ? sum : ""); snprintf(bo, sizeof bo, "%s", body ? body : "");
    notif_clean(a); notif_clean(su); notif_clean(bo);
    if (!*su && !*bo) return;
    FILE *f = fopen(notif_path, "a"); if (!f) return;
    fprintf(f, "%lld\t%s\t%s\t%s\n", (long long)time(NULL), a, su, bo);
    fclose(f);
    if (notif_count + 1 > 200) {   /* keep the newest 100 */
        char *all = slurp(notif_path);
        if (all) {
            int n = 0; for (char *q = all; *q; q++) if (*q == '\n') n++;
            char *q = all; for (int skip = n - 100; skip > 0 && q; skip--) { q = strchr(q, '\n'); if (q) q++; }
            if (q) { char tmp[600]; snprintf(tmp, sizeof tmp, "%s.tmp", notif_path); FILE *o = fopen(tmp, "w"); if (o) { fputs(q, o); fclose(o); rename(tmp, notif_path); } }
            free(all);
        }
    }
    notif_load();
}
static void notif_init(void) {
    const char *h = getenv("HOME"); if (!h) h = "/tmp";
    char dir[400]; snprintf(dir, sizeof dir, "%s/.local/state", h); mkdir(dir, 0755);
    snprintf(dir, sizeof dir, "%s/.local/state/lite", h); mkdir(dir, 0755);
    snprintf(notif_path, sizeof notif_path, "%s/notifications.tsv", dir);
    snprintf(notif_seen_path, sizeof notif_seen_path, "%s/notifications.seen", dir);
    snprintf(dnd_path, sizeof dnd_path, "%s/dnd", dir);
    notif_load();
}

/* ---------------------------------------------------------------- keep awake while Spotify plays on BT headphones */
static int ncs_fd = -1, ncs_playing, inh_fd = -1; static long long ncs_retry_at;
static char ncs_buf[16384]; static size_t ncs_len;
static void keepawake_update(void) {
    int want = ncs_playing && bt_sink;
    if (want && inh_fd < 0 && sysbus) {
        sd_bus_error e = SD_BUS_ERROR_NULL; sd_bus_message *r = NULL;
        if (sd_bus_call_method(sysbus, "org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager", "Inhibit",
                &e, &r, "ssss", "handle-lid-switch:sleep", "litebar", "Spotify playing on Bluetooth headphones", "block") >= 0) {
            int fd = -1;
            if (sd_bus_message_read(r, "h", &fd) >= 0 && fd >= 0) inh_fd = fcntl(fd, F_DUPFD_CLOEXEC, 3);
        } else fprintf(stderr, "litebar: inhibit: %s\n", e.message ? e.message : "failed");
        sd_bus_message_unref(r); sd_bus_error_free(&e);
    } else if (!want && inh_fd >= 0) { close(inh_fd); inh_fd = -1; }
}
static void ncs_connect(void) {   /* ncspot's IPC socket: sends a JSON status line now and on every change */
    ncs_retry_at = 0;
    const char *rt = getenv("XDG_RUNTIME_DIR");
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "%s/ncspot/ncspot.sock", rt ? rt : "/run/user/1000");
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof a) < 0) { if (fd >= 0) close(fd); ncs_retry_at = now_ms() + 5000; return; }
    ncs_fd = fd; ncs_len = 0;
}
static void ncs_read(void) {
    ssize_t r = read(ncs_fd, ncs_buf + ncs_len, sizeof ncs_buf - 1 - ncs_len);
    if (r == 0 || (r < 0 && errno != EAGAIN && errno != EINTR)) {   /* ncspot quit */
        close(ncs_fd); ncs_fd = -1; ncs_retry_at = now_ms() + 5000;
        if (ncs_playing) { ncs_playing = 0; keepawake_update(); }
        return;
    }
    if (r < 0) return;
    ncs_len += r; ncs_buf[ncs_len] = 0;
    char *s = ncs_buf, *nl;
    while ((nl = strchr(s, '\n'))) {
        *nl = 0;
        int p = !strncmp(s, "{\"mode\":{\"Playing\"", 18);
        if (p != ncs_playing) { ncs_playing = p; keepawake_update(); }
        s = nl + 1;
    }
    ncs_len = strlen(s); memmove(ncs_buf, s, ncs_len);
    if (ncs_len >= sizeof ncs_buf - 1) ncs_len = 0;
}

/* ---------------------------------------------------------------- notification pop-ups (replaces mako) */
#define NP_W 360
#define NP_PX 14          /* padding left/right */
#define NP_PY 12          /* padding top/bottom */
#define NP_GAP 10
#define NP_ICON 40
#define NP_MAX 4          /* visible at once; the rest wait */
#define NP_TIMEOUT 5000
#define NP_X "\U000f0156"   /* nf-md-close: the pop-up's × */
typedef struct { char *s; int bold, dim; } NLine;
typedef struct {
    uint32_t id; char app[128];
    NLine lines[8]; int nlines;
    int has_default, critical, h;
    long long expire;     /* 0 = never */
    pixman_image_t *icon;
} Pop;
static Pop *pops[64]; static int npops;   /* newest first */
static uint32_t np_next_id = 1;
static struct wl_surface *np_surf; static struct zwlr_layer_surface_v1 *np_ls;
static int np_configured, np_w, np_h, np_dirty, np_busy;
static struct wl_buffer *np_wb; static void *np_data; static size_t np_size;
static int np_in, np_px, np_py, np_hover = -1, np_xhover = -1;
static struct fcft_font *font_bold;
static void bold_load(void) {
    if (font_bold) return;
    char nm[128]; snprintf(nm, sizeof nm, "JetBrainsMono Nerd Font:pixelsize=%d:style=Bold", font_px);
    const char *names[] = { nm };
    font_bold = fcft_from_name(1, names, NULL);
}
static int np_lh(void) { return font->height + 3; }

/* body text: drop markup tags, decode the common entities */
static void strip_markup(const char *in, char *out, size_t n) {
    size_t k = 0;
    for (const char *p = in; *p && k < n - 1; ) {
        if (*p == '<') { const char *e = strchr(p, '>'); if (e) { p = e + 1; continue; } }
        if (*p == '&') {
            static const struct { const char *e, *c; } ent[] = { { "&amp;", "&" }, { "&lt;", "<" }, { "&gt;", ">" }, { "&quot;", "\"" }, { "&apos;", "'" }, { "&#39;", "'" }, { "&nbsp;", " " } };
            int hit = 0;
            for (size_t i = 0; i < sizeof ent / sizeof *ent; i++) { size_t l = strlen(ent[i].e); if (!strncmp(p, ent[i].e, l)) { out[k++] = ent[i].c[0]; p += l; hit = 1; break; } }
            if (hit) continue;
        }
        out[k++] = *p++;
    }
    out[k] = 0;
}
/* word-wrap s into pop lines of at most maxw px, up to maxl lines (the last ends in … if cut) */
static void np_wrap(Pop *pp, const char *s, int maxw, int maxl, int bold, int dim) {
    struct fcft_font *save = font; if (bold && font_bold) font = font_bold;
    char para[2048]; snprintf(para, sizeof para, "%s", s);
    char *rest = para, *pl; int used = 0;
    while ((pl = strsep(&rest, "\n")) && used < maxl && pp->nlines < 8) {
        char cur[1024] = ""; const char *p = pl;
        while (*p == ' ') p++;
        if (!*p) continue;
        while (*p && used < maxl) {
            const char *we = p; while (*we && *we != ' ') we++;
            char trial[1024]; snprintf(trial, sizeof trial, "%s%s%.*s", cur, *cur ? " " : "", (int)(we - p), p);
            if (text_w(trial) <= maxw) { snprintf(cur, sizeof cur, "%s", trial); p = we; while (*p == ' ') p++; continue; }
            if (!*cur) {   /* one word longer than the line: cut it by characters */
                size_t k = 0; const char *q = p;
                while (q < we) { int l = 1; while ((((unsigned char)q[l]) & 0xC0) == 0x80) l++; char t2[1024]; snprintf(t2, sizeof t2, "%.*s", (int)(k + l), p); if (text_w(t2) > maxw) break; k += l; q += l; }
                if (!k) k = 1;
                snprintf(cur, sizeof cur, "%.*s", (int)k, p); p += k;
            }
            if (used == maxl - 1 && *p) break;   /* last allowed line and text left: ellipsis below */
            pp->lines[pp->nlines++] = (NLine){ strdup(cur), bold, dim }; used++; cur[0] = 0;
            if (pp->nlines >= 8) break;
        }
        if (*cur && used < maxl && pp->nlines < 8) {
            if (*p) {   /* cut: make room for … */
                char t[1024]; snprintf(t, sizeof t, "%s…", cur);
                while (text_w(t) > maxw && strlen(cur) > 0) { size_t L = strlen(cur); do L--; while (L > 0 && (((unsigned char)cur[L]) & 0xC0) == 0x80); cur[L] = 0; snprintf(t, sizeof t, "%s…", cur); }
                snprintf(cur, sizeof cur, "%s", t);
            }
            pp->lines[pp->nlines++] = (NLine){ strdup(cur), bold, dim }; used++;
        }
    }
    font = save;
}
static void np_free(Pop *pp) {
    for (int i = 0; i < pp->nlines; i++) free(pp->lines[i].s);
    if (pp->icon) pixman_image_unref(pp->icon);
    free(pp);
}
static int np_text_x(Pop *pp) { return NP_PX + (pp->icon ? NP_ICON + 12 : 0); }
static void np_layout(Pop *pp, const char *sum, const char *body) {
    for (int i = 0; i < pp->nlines; i++) free(pp->lines[i].s);
    pp->nlines = 0;
    bold_load();
    int maxw = NP_W - np_text_x(pp) - NP_PX - text_w(NP_X) - 10;
    char b[2048];
    if (sum && *sum) { strip_markup(sum, b, sizeof b); np_wrap(pp, b, maxw, 2, 1, 0); }
    if (body && *body) { strip_markup(body, b, sizeof b); np_wrap(pp, b, maxw, 4, 0, 1); }
    if (!pp->nlines) pp->lines[pp->nlines++] = (NLine){ strdup(pp->app[0] ? pp->app : "Notification"), 1, 0 };
    int th = pp->nlines * np_lh(), ih = pp->icon ? NP_ICON : 0;
    pp->h = 2 + 2 * NP_PY + (th > ih ? th : ih);
}
static void np_emit_closed(uint32_t id, uint32_t reason) {
    if (userbus) sd_bus_emit_signal(userbus, "/org/freedesktop/Notifications", "org.freedesktop.Notifications", "NotificationClosed", "uu", id, reason);
}
static void np_update(void);
static void np_remove(int i, uint32_t reason) {   /* reason: 1 expired, 2 dismissed, 3 closed by app */
    if (i < 0 || i >= npops) return;
    uint32_t id = pops[i]->id;
    np_free(pops[i]);
    memmove(&pops[i], &pops[i + 1], (npops - i - 1) * sizeof *pops); npops--;
    np_hover = np_xhover = -1;
    np_emit_closed(id, reason);
    np_update();
}
static void np_close_all(uint32_t reason) { while (npops) np_remove(0, reason); }
static int np_visible(void) { return npops < NP_MAX ? npops : NP_MAX; }
static long long np_next_expire(void) {
    long long m = 0;
    for (int i = 0; i < np_visible(); i++) if (pops[i]->expire && i != np_hover && (!m || pops[i]->expire < m)) m = pops[i]->expire;
    return m;
}
static void np_expire(long long now) {
    for (int i = np_visible() - 1; i >= 0; i--) if (pops[i]->expire && i != np_hover && now >= pops[i]->expire) np_remove(i, 1);
}

/* surface */
static void np_free_buf(void) { if (np_wb) { wl_buffer_destroy(np_wb); munmap(np_data, np_size); np_wb = NULL; } }
static void np_release(void *d, struct wl_buffer *wb) { (void)d; (void)wb; np_busy = 0; }
static const struct wl_buffer_listener np_buf_lis = { np_release };
static void np_configure(void *d, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h) {
    (void)d; (void)w; (void)h; zwlr_layer_surface_v1_ack_configure(l, serial); np_configured = 1; np_dirty = 1;
}
static void np_destroy(void) {
    if (!np_surf) return;
    zwlr_layer_surface_v1_destroy(np_ls); wl_surface_destroy(np_surf);
    np_ls = NULL; np_surf = NULL; np_configured = 0; np_busy = 0; np_dirty = 0; np_w = np_h = 0; np_free_buf();
    np_in = 0; np_hover = np_xhover = -1; ptr_on_np = 0;
}
static void np_closed(void *d, struct zwlr_layer_surface_v1 *l) { (void)d; (void)l; np_destroy(); np_dirty = 1; }
static const struct zwlr_layer_surface_v1_listener np_lis = { np_configure, np_closed };
static int np_total_h(void) {
    int h = 0; for (int i = 0; i < np_visible(); i++) h += pops[i]->h + (i ? NP_GAP : 0);
    return h;
}
static void np_update(void) {   /* (re)create / resize / drop the surface after a change */
    if (!np_visible() || !comp || !lshell) { np_destroy(); return; }
    if (!np_surf) {
        np_surf = wl_compositor_create_surface(comp);
        np_ls = zwlr_layer_shell_v1_get_layer_surface(lshell, np_surf, NULL, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "notifications");
        zwlr_layer_surface_v1_add_listener(np_ls, &np_lis, NULL);
        zwlr_layer_surface_v1_set_anchor(np_ls, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        zwlr_layer_surface_v1_set_margin(np_ls, 10 + (bar_autohide && surf && bar_pos == 0 ? BAR_H : 0), 10 + (bar_autohide && surf && bar_pos == 3 ? BAR_TH : 0), 0, 0);   /* auto-hide: the bar reserves no strip */   /* below the bar (its exclusive zone), like mako's margin=10 */
        np_configured = 0; np_busy = 0; np_w = np_h = 0;
    }
    int h = np_total_h();
    if (h != np_h || np_w != NP_W) {
        zwlr_layer_surface_v1_set_size(np_ls, NP_W, h);
        np_w = NP_W; np_h = h; np_configured = 0;
        wl_surface_commit(np_surf);
        return;
    }
    np_dirty = 1;
}
static void np_draw(void) {
    if (!np_surf || !np_configured || np_busy) { np_dirty = 1; return; }
    np_dirty = 0;
    int w = np_w, h = np_h; if (!h) return;
    np_free_buf();
    int stride = w * 4; np_size = (size_t)stride * h;
    int fd = memfd_create("litebar-notif", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, np_size) < 0) { if (fd >= 0) close(fd); return; }
    np_data = mmap(NULL, np_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, np_size);
    np_wb = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool); close(fd);
    wl_buffer_add_listener(np_wb, &np_buf_lis, NULL);
    memset(np_data, 0, np_size);   /* see-through between the cards */
    pixman_image_t *img = pixman_image_create_bits(PIXMAN_a8r8g8b8, w, h, np_data, stride);
    struct wl_region *reg = wl_compositor_create_region(comp);   /* only the cards take the pointer */
    int y = 0, lh = np_lh(), tb = (lh + font->ascent - font->descent + 1) / 2;
    bold_load();
    for (int i = 0; i < np_visible(); i++) {
        Pop *pp = pops[i]; int ch = pp->h;
        wl_region_add(reg, 0, y, w, ch);
        fill(img, 0, y, w, ch, pp->critical ? C_FG : i == np_hover ? C_DIM : th_line);   /* 1 px frame, brighter on hover */
        fill(img, 1, y + 1, w - 2, ch - 2, th_bg);
        if (pp->icon) pixman_image_composite32(PIXMAN_OP_OVER, pp->icon, NULL, img, 0, 0, 0, 0, NP_PX, y + 1 + NP_PY, NP_ICON, NP_ICON);
        int tx = np_text_x(pp), ty = y + 1 + NP_PY;
        for (int l = 0; l < pp->nlines; l++) {
            struct fcft_font *save = font; if (pp->lines[l].bold && font_bold) font = font_bold;
            text_at(img, tx, ty + l * lh + tb, pp->lines[l].s, pp->lines[l].dim ? th_soft : C_FG);
            font = save;
        }
        /* × top-right: grey, white block with a black × while hovered */
        int xw = text_w(NP_X), xx = w - NP_PX - xw, xy = ty;
        if (i == np_xhover) { fill(img, xx - 4, xy, xw + 8, lh, C_FG); text_at(img, xx, xy + tb, NP_X, th_bg); }
        else text_at(img, xx, xy + tb, NP_X, i == np_hover ? C_FG : C_DIM);
        y += ch + NP_GAP;
    }
    pixman_image_unref(img);
    wl_surface_set_input_region(np_surf, reg); wl_region_destroy(reg);
    wl_surface_attach(np_surf, np_wb, 0, 0);
    wl_surface_damage_buffer(np_surf, 0, 0, w, h);
    wl_surface_commit(np_surf);
    np_busy = 1;
}
/* pointer over the pop-ups: which card, and is it on the × */
static void np_pointer(int in, int x, int y) {
    np_in = in; np_px = x; np_py = y;
    int hov = -1, xh = -1, cy = 0, lh = np_lh();
    if (in) for (int i = 0; i < np_visible(); i++) {
        int ch = pops[i]->h;
        if (y >= cy && y < cy + ch) {
            hov = i;
            int xw = text_w(NP_X), xx = np_w - NP_PX - xw, ty = cy + 1 + NP_PY;
            if (x >= xx - 10 && x <= xx + xw + 10 && y >= ty - 6 && y <= ty + lh + 6) xh = i;
        }
        cy += ch + NP_GAP;
    }
    if (hov != np_hover && np_hover >= 0 && np_hover < npops && pops[np_hover]->expire) {   /* left a card: give it a moment */
        long long t = now_ms() + 2000; if (pops[np_hover]->expire < t) pops[np_hover]->expire = t;
    }
    if (hov != np_hover || xh != np_xhover) { np_hover = hov; np_xhover = xh; np_dirty = 1; }
}
static void np_click(uint32_t button) {
    int i = np_hover; if (i < 0 || i >= npops) return;
    Pop *pp = pops[i];
    if (button == 0x110 && np_xhover != i && pp->has_default && userbus)   /* card: open it (default action) */
        sd_bus_emit_signal(userbus, "/org/freedesktop/Notifications", "org.freedesktop.Notifications", "ActionInvoked", "us", pp->id, "default");
    np_remove(i, 2);   /* × , right click, or after the action: dismiss */
}

/* D-Bus: org.freedesktop.Notifications */
static pixman_image_t *np_icon_from_data(sd_bus_message *m) {   /* hint image-data (iiibiiay), already inside the variant */
    int32_t w, h, rs, bps, ch; int alpha; const void *data; size_t n;
    if (sd_bus_message_enter_container(m, 'r', "iiibiiay") < 0) return NULL;
    pixman_image_t *img = NULL;
    if (sd_bus_message_read(m, "iiibii", &w, &h, &rs, &alpha, &bps, &ch) >= 0 && sd_bus_message_read_array(m, 'y', &data, &n) >= 0
        && w > 0 && h > 0 && w <= 2048 && h <= 2048 && bps == 8 && (ch == 3 || ch == 4) && (size_t)rs * (h - 1) + (size_t)w * ch <= n) {
        uint32_t *px = malloc((size_t)w * h * 4);
        for (int yy = 0; yy < h; yy++) for (int xx = 0; xx < w; xx++) {
            const uint8_t *s = (const uint8_t *)data + (size_t)yy * rs + (size_t)xx * ch;
            uint32_t a = ch == 4 ? s[3] : 255;
            px[(size_t)yy * w + xx] = a << 24 | (s[0] * a / 255) << 16 | (s[1] * a / 255) << 8 | (s[2] * a / 255);
        }
        img = scale_icon_sz(px, w, h, NP_ICON); free(px);
    }
    sd_bus_message_exit_container(m);
    return img;
}
static pixman_image_t *np_icon_from_name(const char *name) {
    if (!name || !*name) return NULL;
    if (!strncmp(name, "file://", 7)) name += 7;
    char path[1024];
    icon_big = 1; int ok = find_icon(name, NULL, path, sizeof path); icon_big = 0;
    return ok ? load_png_sz(path, NP_ICON) : NULL;
}
static int m_notify(sd_bus_message *m, void *ud, sd_bus_error *e) {
    (void)ud; (void)e;
    const char *app = "", *icon = "", *sum = "", *body = ""; uint32_t rid = 0; int32_t timeout = -1;
    if (sd_bus_message_read(m, "susss", &app, &rid, &icon, &sum, &body) < 0) return sd_bus_reply_method_return(m, "u", 0);
    char appb[128], sumb[1024], bodyb[2048], iconb[512];
    snprintf(appb, sizeof appb, "%s", app ? app : ""); snprintf(sumb, sizeof sumb, "%s", sum ? sum : "");
    snprintf(bodyb, sizeof bodyb, "%s", body ? body : ""); snprintf(iconb, sizeof iconb, "%s", icon ? icon : "");
    int has_default = 0;
    if (sd_bus_message_enter_container(m, 'a', "s") >= 0) {
        const char *k; int idx = 0;
        while (sd_bus_message_read(m, "s", &k) > 0) { if (idx % 2 == 0 && k && !strcmp(k, "default")) has_default = 1; idx++; }
        sd_bus_message_exit_container(m);
    }
    uint8_t urgency = 1; pixman_image_t *img = NULL; char ipath[512] = "";
    if (sd_bus_message_enter_container(m, 'a', "{sv}") >= 0) {
        while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
            const char *k = NULL; sd_bus_message_read(m, "s", &k);
            if (k && !strcmp(k, "urgency")) { if (sd_bus_message_enter_container(m, 'v', "y") >= 0) { sd_bus_message_read(m, "y", &urgency); sd_bus_message_exit_container(m); } else sd_bus_message_skip(m, "v"); }
            /* image-data hints are skipped: no icons on the pop-ups */
            else if (k && (!strcmp(k, "image-path") || !strcmp(k, "image_path"))) {
                const char *v = NULL; if (sd_bus_message_enter_container(m, 'v', "s") >= 0) { sd_bus_message_read(m, "s", &v); if (v) snprintf(ipath, sizeof ipath, "%s", v); sd_bus_message_exit_container(m); } else sd_bus_message_skip(m, "v");
            }
            else sd_bus_message_skip(m, "v");
            sd_bus_message_exit_container(m);
        }
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_read(m, "i", &timeout);

    notif_record(appb, sumb, bodyb);   /* the bell's history */
    int critical = urgency >= 2;
    /* no app icons on the pop-ups (2026-11-30, user's choice): text only */
    if (img) { pixman_image_unref(img); img = NULL; }
    (void)ipath;

    Pop *pp = NULL; uint32_t id = 0;
    for (int i = 0; i < npops; i++) if (rid && pops[i]->id == rid) pp = pops[i];
    if (pp) { id = pp->id; if (pp->icon) pixman_image_unref(pp->icon); pp->icon = img; }
    else {
        id = np_next_id++; if (!np_next_id) np_next_id = 1;
        if (notif_dnd && !critical) { if (img) pixman_image_unref(img); return sd_bus_reply_method_return(m, "u", id); }   /* DND: history only */
        pp = calloc(1, sizeof *pp); pp->id = id; pp->icon = img;
        if (npops == 64) { np_free(pops[63]); npops--; }
        memmove(&pops[1], &pops[0], npops * sizeof *pops); pops[0] = pp; npops++;
    }
    snprintf(pp->app, sizeof pp->app, "%s", appb);
    pp->has_default = has_default; pp->critical = critical;
    pp->expire = critical || timeout == 0 ? 0 : now_ms() + (timeout > 0 ? timeout : NP_TIMEOUT);
    np_layout(pp, sumb, bodyb);
    np_update();
    return sd_bus_reply_method_return(m, "u", id);
}
static int m_close(sd_bus_message *m, void *ud, sd_bus_error *e) {
    (void)ud; (void)e; uint32_t id = 0; sd_bus_message_read(m, "u", &id);
    for (int i = 0; i < npops; i++) if (pops[i]->id == id) { np_remove(i, 3); break; }
    return sd_bus_reply_method_return(m, "");
}
static int m_caps(sd_bus_message *m, void *ud, sd_bus_error *e) {
    (void)ud; (void)e;
    sd_bus_message *r = NULL; sd_bus_message_new_method_return(m, &r);
    sd_bus_message_append_strv(r, (char *[]){ "body", "body-markup", "actions", "icon-static", NULL });
    int k = sd_bus_send(NULL, r, NULL); sd_bus_message_unref(r); return k;
}
static int m_info(sd_bus_message *m, void *ud, sd_bus_error *e) {
    (void)ud; (void)e; return sd_bus_reply_method_return(m, "ssss", "litebar", "lite", "1.0", "1.2");
}
static const sd_bus_vtable notif_vt[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Notify", "susssasa{sv}i", "u", m_notify, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("CloseNotification", "u", "", m_close, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetCapabilities", "", "as", m_caps, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetServerInformation", "", "ssss", m_info, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("NotificationClosed", "uu", 0),
    SD_BUS_SIGNAL("ActionInvoked", "us", 0),
    SD_BUS_VTABLE_END
};

/* ---------------------------------------------------------------- hover panel */
static int tip_for(int k) { return k >= A_TRAY; }
static long long sys_ll(const char *name) {
    char p[300], v[64]; snprintf(p, sizeof p, "%s/%s", bat_dir, name);
    return read_file(p, v, sizeof v) ? atoll(v) : -1;
}
static void fmt_dur(char *o, size_t n, double h) {
    int m = (int)(h * 60 + 0.5);
    if (m >= 60) snprintf(o, n, m % 60 ? "%d h %d min" : "%d h", m / 60, m % 60); else snprintf(o, n, "%d min", m);
}
#define TIP_ROWS 12
/* one panel line: label on the left (grey unless it's the title), value on the right; hl = char range shown inverted */
/* hover panels (2026-11-30, v3): a small card. Thin grey frame on the edges, a bold header row (name left,
 * key value right in grey), details below. hl = char range drawn inverted (today in the calendar). */
typedef struct { char lab[96], val[64]; int hl0, hln, dim, bold; } Row;
static int run_line(const char *cmd, char *out, size_t n) {   /* first line of a command's output */
    FILE *f = popen(cmd, "r"); if (!f) return 0;
    int ok = fgets(out, n, f) != NULL; pclose(f);
    if (ok) out[strcspn(out, "\n")] = 0;
    return ok && *out;
}
#define LINE(...) do { if (r < TIP_ROWS) { rows[r] = (Row){ .hl0 = -1 }; snprintf(rows[r].lab, 96, __VA_ARGS__); r++; } } while (0)
#define HEAD(name, ...) do { if (r < TIP_ROWS) { rows[r] = (Row){ .hl0 = -1, .bold = 1 }; snprintf(rows[r].lab, 96, "%s", name); snprintf(rows[r].val, 64, __VA_ARGS__); r++; } } while (0)
static const char *app_label(const char *a) {   /* notify-send / ds msg have no app name worth showing */
    return !a || !*a || !strcmp(a, "notify-send") ? "System" : a;
}
static int rows_battery(Row *rows) {
    int r = 0;
    bat_update();
    long long en = sys_ll("energy_now"), ef = sys_ll("energy_full"), pw = sys_ll("power_now");
    if (en < 0) { en = sys_ll("charge_now"); ef = sys_ll("charge_full"); pw = sys_ll("current_now"); }
    if (pw < 0) pw = -pw;
    int chg = !strcmp(bat_status, "Charging"), dis = !strcmp(bat_status, "Discharging");
    char d[48] = "";
    if (dis) { pw_sample(); long long m = pw_max_recent(); if (m > pw) pw = m; }   /* worst moment of the last 6 s */
    if ((dis || chg) && pw > 0 && en >= 0) {
        double h = dis ? (double)en / pw : ef > en ? (double)(ef - en) / pw : 0;
        char t[32];
        if (h > 0 && h < 48) { fmt_dur(t, sizeof t, h); snprintf(d, sizeof d, dis ? "%s left" : "full in %s", t); }
    }
    if (!*d) snprintf(d, sizeof d, "%s", dis ? "calculating…" : chg ? "charging" : !strcmp(bat_status, "Full") ? "fully charged" : "plugged in");
    HEAD("Battery", "%d%%", bat_cap);
    LINE("%s", d);
    return r;
}
static int rows_net(Row *rows) {
    int r = 0; char line[256];
    const char *t = net == NET_ETH ? "Ethernet" : "Wi-Fi";
    if (net == NET_OFF) { HEAD(t, "off"); return r; }
    if (net == NET_DOWN) { HEAD(t, "off"); LINE("not connected"); return r; }
    if (net == NET_WIFI && run_line("nmcli -t -f IN-USE,SSID,SIGNAL dev wifi list --rescan no 2>/dev/null | grep '^\\*' | head -1", line, sizeof line)) {
        char *ssid = line + 2, *sig = strrchr(line, ':');
        if (sig) *sig++ = 0;
        HEAD(t, "%s", sig ? strcat(sig, "%") : "");
        LINE("%s", ssid);
    } else { HEAD(t, "on"); LINE("connected"); }
    return r;
}
static int rows_bt(Row *rows) {
    int r = 0;
    if (bt == BT_NONE) { HEAD("Bluetooth", "none"); return r; }
    if (bt == BT_OFF) { HEAD("Bluetooth", "off"); return r; }
    HEAD("Bluetooth", "on");
    FILE *f = popen("bluetoothctl devices Connected 2>/dev/null", "r");
    char line[256];
    while (f && fgets(line, sizeof line, f)) {   /* "Device AA:BB:CC:DD:EE:FF Name" */
        line[strcspn(line, "\n")] = 0;
        if (!strncmp(line, "Device ", 7) && strlen(line) > 25) LINE("%s", line + 25);
    }
    if (f) pclose(f);
    if (r == 1) { LINE("nothing connected"); rows[r - 1].dim = 1; }
    return r;
}
static int rows_vol(Row *rows) {
    int r = 0;
    if (muted) HEAD("Sound", "muted"); else HEAD("Sound", "%d%%", vol < 0 ? 0 : vol);
    return r;
}
static int rows_clock(Row *rows) {   /* month calendar, Sunday first; today inverted */
    int r = 0;
    time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
    char mon[32], yr[8]; strftime(mon, sizeof mon, "%B", &tm); strftime(yr, sizeof yr, "%Y", &tm);
    HEAD(mon, "%s", yr);
    LINE("Su Mo Tu We Th Fr Sa"); rows[r - 1].dim = 1;
    struct tm f = tm; f.tm_mday = 1; mktime(&f);
    struct tm l = tm; l.tm_mon++; l.tm_mday = 0; mktime(&l);   /* day 0 of next month = last day */
    char wk[64] = ""; int col = f.tm_wday, len = 0, hl = -1;
    for (int c = 0; c < col; c++) len += snprintf(wk + len, sizeof wk - len, "   ");
    for (int d = 1; d <= l.tm_mday; d++) {
        if (d == tm.tm_mday) hl = len;
        len += snprintf(wk + len, sizeof wk - len, "%2d%s", d, col == 6 ? "" : " ");
        if (++col == 7 || d == l.tm_mday) {
            LINE("%s", wk);
            if (hl >= 0) { rows[r - 1].hl0 = hl; rows[r - 1].hln = 2; }
            col = 0; len = 0; wk[0] = 0; hl = -1;
        }
    }
    return r;
}
static int rows_tray(Row *rows, int idx) {
    int r = 0;
    if (idx < 0 || idx >= nitems || !userbus) return 0;
    Item *it = items[idx]; char *title = NULL;
    sd_bus_get_property_string(userbus, it->bus, it->path, "org.kde.StatusNotifierItem", "Title", NULL, &title);
    HEAD(title && *title ? title : it->id && *it->id ? it->id : "App", "%s", "");
    free(title);
    return r;
}
static int u8cols(const char *s) { int n = 0; for (; *s; s++) if (((unsigned char)*s & 0xC0) != 0x80) n++; return n; }
static void cut_cols(char *o, size_t n, const char *s, int w) {   /* s cut to w columns, ending in … if longer */
    int total = u8cols(s), keep = total <= w ? total : w - 1, c = 0; size_t k = 0;
    for (const char *p = s; *p && c < keep; c++) {
        int len = 1; while ((((unsigned char)p[len]) & 0xC0) == 0x80) len++;
        if (k + len + 4 >= n) break;
        memcpy(o + k, p, len); k += len; p += len;
    }
    if (total > w && k + 4 < n) { memcpy(o + k, "…", 3); k += 3; }
    o[k] = 0;
}
static int rows_bell(Row *rows) {   /* newest notification: app + time, summary, body */
    int r = 0;
    FILE *f = fopen(notif_path, "r"); char line[4096], last[4096] = "";
    while (f && fgets(line, sizeof line, f)) if (line[0] != '\n') snprintf(last, sizeof last, "%s", line);
    if (f) fclose(f);
    if (!*last) { HEAD("Notifications", "%s", notif_dnd ? "do not disturb" : ""); LINE("nothing new"); rows[r - 1].dim = 1; return r; }
    last[strcspn(last, "\n")] = 0;
    char *q = last, *t = strsep(&q, "\t"), *app = strsep(&q, "\t"), *sum = strsep(&q, "\t"), *body = q ? q : "";
    time_t tt = atoll(t), now = time(NULL); struct tm a, b; localtime_r(&tt, &a); localtime_r(&now, &b);
    char when[32];
    if (now - tt < 60) snprintf(when, sizeof when, "now");
    else if (a.tm_yday == b.tm_yday && a.tm_year == b.tm_year) { strftime(when, sizeof when, "%I:%M %p", &a); if (when[0] == '0') memmove(when, when + 1, strlen(when)); }
    else strftime(when, sizeof when, "%a %d %b", &a);
    char c[96];
    cut_cols(c, sizeof c, app_label(app), 24);
    HEAD(c, "%s", when);
    if (sum && *sum) { cut_cols(c, sizeof c, sum, 40); LINE("%s", c); }
    if (*body) { cut_cols(c, sizeof c, body, 40); LINE("%s", c); rows[r - 1].dim = 1; }
    if (notif_unread > 1) { LINE("%d more unread", notif_unread - 1); rows[r - 1].dim = 1; }
    if (notif_dnd) { LINE("Do Not Disturb is on"); rows[r - 1].dim = 1; }
    return r;
}
static int tip_idx;
static int tip_rows(Row *rows) {
    switch (tip_kind) {
    case A_BAT: return rows_battery(rows);
    case A_NET: return rows_net(rows);
    case A_BT: return rows_bt(rows);
    case A_VOL: return rows_vol(rows);
    case A_CLOCK: return rows_clock(rows);
    case A_BELL: return rows_bell(rows);
    case A_TRAY: return rows_tray(rows, tip_idx);
    }
    return 0;
}
static void tip_hide(void);
static void tip_free_buf(void) {
    if (tip_wb) { wl_buffer_destroy(tip_wb); munmap(tip_data, tip_size); tip_wb = NULL; }
}
static void tip_release(void *d, struct wl_buffer *wb) { (void)d; (void)wb; tip_busy = 0; }
static const struct wl_buffer_listener tip_buf_lis = { tip_release };
/* panel size: frame on the edges, one cell of padding left/right, a few px top/bottom, min 24 columns */
#define TIP_VPAD 5
static int tip_cw(void) { return text_w("0"); }
static int tip_lh(void) { return font->height + 5; }
static void tip_layout(Row *rows, int n, int *ow, int *oh) {
    int cols = 24;
    for (int i = 0; i < n; i++) { int c = u8cols(rows[i].lab) + (*rows[i].val ? u8cols(rows[i].val) + 3 : 0) + 2; if (c > cols) cols = c; }
    *ow = cols * tip_cw() + 2; *oh = n * tip_lh() + 2 * TIP_VPAD + 2;
}
static void tip_render(pixman_image_t *img, Row *rows, int n, int w, int h) {
    int cw = tip_cw(), lh = tip_lh();
    bold_load();
    fill(img, 0, 0, w, h, C_DIM);                 /* 1 px frame */
    fill(img, 1, 1, w - 2, h - 2, th_bg);
    int tb = (lh + font->ascent - font->descent + 1) / 2;   /* baseline inside a row */
    for (int i = 0; i < n; i++) {
        int y = 1 + TIP_VPAD + i * lh, base = y + tb, x = 1 + cw;
        if (rows[i].hl0 >= 0) fill(img, x + rows[i].hl0 * cw - 1, y + 1, rows[i].hln * cw + 2, lh - 2, C_FG);
        struct fcft_font *save = font;
        if (rows[i].bold && font_bold) font = font_bold;
        text_at(img, x, base, rows[i].lab, rows[i].dim ? C_DIM : C_FG);
        font = save;
        if (*rows[i].val) text_at(img, w - 1 - cw - text_w(rows[i].val), base, rows[i].val, C_DIM);
        if (rows[i].hl0 >= 0) {   /* the highlighted chars in black on the white block */
            char tmp[64]; snprintf(tmp, sizeof tmp, "%.*s", rows[i].hln, rows[i].lab + rows[i].hl0);
            text_at(img, x + rows[i].hl0 * cw, base, tmp, th_bg);
        }
    }
}
/* the hover panel sits against the bar on the screen side: anchored to the bar's edge, `pos` along it (2026-12-03) */
static void tip_margin(int pos) {
    if (bar_pos == 0) zwlr_layer_surface_v1_set_margin(tip_ls, BAR_H, 0, 0, pos);
    else if (bar_pos == 1) zwlr_layer_surface_v1_set_margin(tip_ls, 0, 0, BAR_H, pos);
    else if (bar_pos == 2) zwlr_layer_surface_v1_set_margin(tip_ls, pos, 0, 0, BAR_TH);
    else zwlr_layer_surface_v1_set_margin(tip_ls, pos, BAR_TH, 0, 0);
}
static void tip_draw(void) {
    if (!tip_surf || !tip_configured || tip_busy) { tip_dirty = 1; return; }
    tip_dirty = 0;
    Row rows[TIP_ROWS];
    int n = tip_rows(rows);
    if (!n) { tip_hide(); return; }
    int w, h; tip_layout(rows, n, &w, &h);
    int along = BAR_VERT ? h : w;   /* the panel's size along the bar */
    int left = (tip_x0 + tip_x1) / 2 - along / 2;
    if (left + along > bar_w) left = bar_w - along;
    if (left < 0) left = 0;
    if (w != tip_w || h != tip_h) {   /* new size: ask for it, draw after the compositor's configure */
        zwlr_layer_surface_v1_set_size(tip_ls, w, h);
        tip_margin(left);
        tip_w = w; tip_h = h; tip_configured = 0;
        wl_surface_commit(tip_surf);
        return;
    }
    tip_free_buf();
    int stride = w * 4; tip_size = (size_t)stride * h;
    int fd = memfd_create("litebar-tip", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, tip_size) < 0) { if (fd >= 0) close(fd); return; }
    tip_data = mmap(NULL, tip_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, tip_size);
    tip_wb = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_XRGB8888);
    wl_shm_pool_destroy(pool); close(fd);
    wl_buffer_add_listener(tip_wb, &tip_buf_lis, NULL);
    pixman_image_t *img = pixman_image_create_bits(PIXMAN_x8r8g8b8, w, h, tip_data, stride);
    tip_render(img, rows, n, w, h);
    pixman_image_unref(img);
    tip_margin(left);
    wl_surface_attach(tip_surf, tip_wb, 0, 0);
    wl_surface_damage_buffer(tip_surf, 0, 0, w, h);
    wl_surface_commit(tip_surf);
    tip_busy = 1;
    tip_refresh = now_ms() + 2000;
}
static void tip_configure(void *d, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h) {
    (void)d; (void)w; (void)h;
    zwlr_layer_surface_v1_ack_configure(l, serial);
    tip_configured = 1; tip_dirty = 1;
}
static void tip_closed(void *d, struct zwlr_layer_surface_v1 *l) { (void)d; (void)l; tip_hide(); }
static const struct zwlr_layer_surface_v1_listener tip_lis = { tip_configure, tip_closed };
static void tip_show(void) {
    if (tip_surf) { tip_dirty = 1; return; }
    tip_surf = wl_compositor_create_surface(comp);
    struct wl_region *none = wl_compositor_create_region(comp);   /* empty input region: clicks/hover go through */
    wl_surface_set_input_region(tip_surf, none); wl_region_destroy(none);
    tip_ls = zwlr_layer_shell_v1_get_layer_surface(lshell, tip_surf, NULL, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "litebar-tip");
    zwlr_layer_surface_v1_add_listener(tip_ls, &tip_lis, NULL);
    zwlr_layer_surface_v1_set_anchor(tip_ls, bar_pos == 1 ? ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT :
                                     bar_pos == 3 ? ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT :
                                     ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
    zwlr_layer_surface_v1_set_exclusive_zone(tip_ls, -1);
    zwlr_layer_surface_v1_set_size(tip_ls, 1, 1);
    tip_w = tip_h = 1; tip_configured = 0; tip_busy = 0; tip_refresh = now_ms() + 2000;
    wl_surface_commit(tip_surf);
}
static void tip_hide(void) {
    tip_due = 0;
    if (!tip_surf) return;
    zwlr_layer_surface_v1_destroy(tip_ls); wl_surface_destroy(tip_surf);
    tip_ls = NULL; tip_surf = NULL; tip_configured = 0; tip_busy = 0; tip_dirty = 0;
    tip_free_buf();
}
static void update_tip(void) {
    int t = -1, k = -1;
    if (ptr_in && !popup_open && menu_fd < 0) for (int i = 0; i < nareas; i++)
        if (ptr_x >= areas[i].x0 && ptr_x < areas[i].x1 && tip_for(areas[i].kind)) { t = i; k = areas[i].kind; }
    if (k == tip_kind && (t < 0 || (areas[t].x0 == tip_x0 && areas[t].x1 == tip_x1))) return;
    tip_hide();
    tip_area = t; tip_kind = k; tip_idx = t >= 0 ? areas[t].idx : -1;
    if (t >= 0) { tip_x0 = areas[t].x0; tip_x1 = areas[t].x1; tip_due = now_ms() + TIP_DELAY; }
}

static void update_hover(void) {
    int h = -1;
    if (ptr_in) for (int i = 0; i < nareas; i++)
        if (hoverable(areas[i].kind) && ptr_x >= areas[i].x0 && ptr_x < areas[i].x1) h = i;
    if (h != hover) { hover = h; need_draw = 1; }
    update_tip();
}

/* ---------------------------------------------------------------- wayland */

static void p_enter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)p;
    if (cshape) wp_cursor_shape_device_v1_set_shape(cshape, serial, WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
    if (s && s == desk_surf) { ptr_on_desk = 1; ptr_on_np = 0; return; }
    ptr_on_desk = 0;
    if (s && s == np_surf) { ptr_on_np = 1; np_pointer(1, wl_fixed_to_int(x), wl_fixed_to_int(y)); return; }
    ptr_on_np = 0;
    ptr_in = 1; ptr_x = wl_fixed_to_int(BAR_VERT ? y : x);
    update_hover();
}
static void p_leave(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) {
    (void)d; (void)p; (void)serial;
    if (s && s == desk_surf) { ptr_on_desk = 0; return; }
    if (ptr_on_np || (s && s == np_surf)) { ptr_on_np = 0; np_pointer(0, 0, 0); return; }
    ptr_in = 0; update_hover();
}
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)p; (void)t;
    if (ptr_on_desk) return;
    if (ptr_on_np) { np_pointer(1, wl_fixed_to_int(x), wl_fixed_to_int(y)); return; }
    ptr_x = wl_fixed_to_int(BAR_VERT ? y : x); update_hover();
}
static void p_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t t, uint32_t button, uint32_t state) {
    (void)d; (void)p; (void)serial; (void)t;
    if (state != WL_POINTER_BUTTON_STATE_PRESSED) return;
    if (ptr_on_desk) { close_popups(); return; }
    if (ptr_on_np) { np_click(button); return; }
    tip_hide(); tip_kind = -1; click(button);
}
static void p_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t axis, wl_fixed_t v) {
    (void)d; (void)p; (void)t;
    if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL || ptr_on_desk) return;
    scroll_acc += wl_fixed_to_double(v);
    while (scroll_acc <= -10) { scroll(-1); scroll_acc += 10; }
    while (scroll_acc >= 10) { scroll(1); scroll_acc -= 10; }
}
static void p_frame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void p_axis_source(void *d, struct wl_pointer *p, uint32_t s) { (void)d; (void)p; (void)s; }
static void p_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d; (void)p; (void)t; (void)a; scroll_acc = 0; }
static void p_axis_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t v) { (void)d; (void)p; (void)a; (void)v; }
static const struct wl_pointer_listener ptr_lis = { p_enter, p_leave, p_motion, p_button, p_axis, p_frame, p_axis_source, p_axis_stop, p_axis_discrete, NULL, NULL };

static void seat_caps(void *d, struct wl_seat *s, uint32_t caps) {
    (void)d;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !ptr) {
        ptr = wl_seat_get_pointer(s);
        wl_pointer_add_listener(ptr, &ptr_lis, NULL);
        if (cshape_mgr) cshape = wp_cursor_shape_manager_v1_get_pointer(cshape_mgr, ptr);
    }
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }
static const struct wl_seat_listener seat_lis = { seat_caps, seat_name };

static void reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
    (void)d;
    if (!strcmp(iface, wl_compositor_interface.name)) comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
    else if (!strcmp(iface, wl_shm_interface.name)) shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name)) lshell = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, ver < 4 ? ver : 4);
    else if (!strcmp(iface, wl_seat_interface.name) && !seat) { seat = wl_registry_bind(r, name, &wl_seat_interface, ver < 7 ? ver : 7); wl_seat_add_listener(seat, &seat_lis, NULL); }
    else if (!strcmp(iface, wp_viewporter_interface.name)) vporter = wl_registry_bind(r, name, &wp_viewporter_interface, 1);
    else if (!strcmp(iface, wp_cursor_shape_manager_v1_interface.name)) cshape_mgr = wl_registry_bind(r, name, &wp_cursor_shape_manager_v1_interface, 1);
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t name) { (void)d; (void)r; (void)name; }
static const struct wl_registry_listener reg_lis = { reg_global, reg_remove };

static void surf_destroy(void);
static void ls_configure(void *d, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h) {
    (void)d;
    zwlr_layer_surface_v1_ack_configure(l, serial);
    bar_w = BAR_VERT ? (int)h : (int)w; configured = 1; need_draw = 1;
}
static int surf_closed, surf_pos, surf_th;
static void ls_closed(void *d, struct zwlr_layer_surface_v1 *l) { (void)d; (void)l; surf_closed = 1; }
static const struct zwlr_layer_surface_v1_listener ls_lis = { ls_configure, ls_closed };

static void surf_create(void) {
    surf = wl_compositor_create_surface(comp);
    lsurf = zwlr_layer_shell_v1_get_layer_surface(lshell, surf, NULL, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "waybar");
    zwlr_layer_surface_v1_add_listener(lsurf, &ls_lis, NULL);
    static const uint32_t edge[4] = {
        ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT,
        ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT,
        ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM,
        ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT | ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM };
    zwlr_layer_surface_v1_set_anchor(lsurf, edge[bar_pos & 3]);
    if (BAR_VERT) { vbar_w = vbar_width(); zwlr_layer_surface_v1_set_size(lsurf, vbar_w, 0); }
    else zwlr_layer_surface_v1_set_size(lsurf, 0, BAR_H);
    surf_pos = bar_pos; surf_th = BAR_TH;
    /* with auto-hide the bar only lives on desktops without tiled windows, so it reserves no strip: otherwise the
     * windows of the desktop you leave shrink for it during the switch (2026-12-02) */
    zwlr_layer_surface_v1_set_exclusive_zone(lsurf, bar_autohide ? 0 : BAR_TH);
    wl_surface_commit(surf);
    configured = 0;
}
static void surf_destroy(void) {
    if (lsurf) zwlr_layer_surface_v1_destroy(lsurf);
    if (surf) wl_surface_destroy(surf);
    lsurf = NULL; surf = NULL; configured = 0; ptr_in = 0; hover = -1; tip_hide(); tip_kind = -1; desk_ms = 0;
}

/* show the bar unless hidden by hand or (auto-hide) a tiled window is here. mv != 0: caused by a desktop switch
 * (direction the workspace content moves). now_: show right away (start-up, Super+Space, settings, Offset wait done). */
/* the bar is going away: its popups (Settings, Wi-Fi, tray menus... every ds-popup window) and hover panel go too */
/* with_bar: the bar closes right after them. Share close time on: popups get the first half of the bar's close time
 * (same curve), the bar the rest, so the two add up to the bar's close time exactly. Otherwise popups take their own
 * Popup close duration. Returns the popups' time (2026-12-03). */
static int bar_close_ms(void) { return bar_appear && bar_appear_ms > 0 ? bar_appear_ms : 0; }
static int pop_close_ex(int with_bar) {
    int ms = pop_close_ms, lin = 0;
    if (with_bar && bar_pop_half) { ms = bar_close_ms() / 2; lin = bar_appear_lin; }
    char c[64]; snprintf(c, sizeof c, "dsh close %d%s", ms, lin ? " linear" : ""); spawn(c);
    return ms;
}
static void bar_hiding(int popups_done) { if (!popups_done) pop_close_ex(0); tip_hide(); tip_kind = -1; }
/* popups first, then the bar (2026-12-02): when the bar closes on the same desktop and popups are open, they're asked
 * to close (they slide up behind the bar) and the bar starts its own close when their time is up (2026-12-03: a set
 * time, not polling for them to be gone, so popups + bar add up exactly) */
static long long popwait_until; static int pop_force, pop_waited;
/* "Bar presumed off" on: the popups left on the old desktop close once the switch animation is done (2026-12-03) */
static long long popkill_at; static int popkill_ws;   /* pop_waited: this close waited for popups */
static int popups_exist(void) { char *c = hypr_ask("j/clients"); int r = c && strstr(c, "\"class\": \"ds-popup\"") != NULL; free(c); return r; }
static void bar_update_ex(int mv, int now_) {
    long long t = now_ms();
    if (getenv("LITEBAR_DEBUG")) fprintf(stderr, "%lld update mv=%d now=%d vis=%d tiled=%d presumed_hide=%d surf=%d anim=%d pend=%d\n", t % 100000, mv, now_, visible, tiled_here, presumed_hide, surf != NULL, anim, pend_at != 0);
    if (mv && surf && (anim == AN_OUT || popwait_until) && !desk_ms) {
        /* switching desktops while the bar is closing (or waiting for its popups): it stays with the desktop it was on.
         * The close carries on, and the bar moves away with that desktop like one of its windows (2026-12-03). */
        if (popwait_until) {   /* still waiting for popups: start its close now, the popups leave with the desktop */
            popwait_until = 0; pop_waited = 0;
            if (bar_appear && bar_appear_ms > 0) {
                appear_vec(); anim_fade = bar_appear == 1;
                anim_curve = bar_appear_lin ? 1 : bar_appear == 1 ? 2 : 0; anim_ms = bar_appear_ms; anim = AN_OUT; anim_t0 = t; }
        }
        tip_hide(); tip_kind = -1;
        if (ws_ms > 0 && (ws_dxf || ws_dyf || ws_fade)) {
            if (anim != AN_OUT) { anim = AN_OUT; anim_dx = anim_dy = 0; anim_fade = 0; anim_ms = ws_ms; anim_t0 = t; }
            desk_dx = mv * ws_dxf * scr_w; desk_dy = mv * ws_dyf * scr_h; desk_fade = ws_fade; desk_ms = ws_ms; desk_t0 = t; need_draw = 1;
            zwlr_layer_surface_v1_set_exclusive_zone(lsurf, 0); wl_surface_commit(surf);
        } else { anim = AN_NONE; surf_destroy(); }
    }
    if (bar_presumed && !now_) {
        /* the desktop we switch to never gets a bar while the switch plays: a bar that was up slides out with the
         * desktop it belongs to (like one of its windows) and is removed when the switch is done; then the bar is
         * set for the new desktop at once */
        if (mv && ws_ms > 0) {
            switch_until = pend_at = t + ws_ms;
            if (prev_ws > 0) { popkill_at = t + ws_ms; popkill_ws = prev_ws; }
            if (surf && anim != AN_OUT) {
                tip_hide(); tip_kind = -1;   /* its popups stay with their desktop while it slides, then close */
                if (ws_dxf || ws_dyf || ws_fade) {   /* away with its desktop: same motion as Hyprland's switch */
                    anim = AN_OUT; anim_dx = mv * ws_dxf * scr_w; anim_dy = mv * ws_dyf * scr_h; anim_fade = ws_fade; anim_curve = 0;
                    anim_ms = ws_ms; anim_t0 = t; need_draw = 1; }
                else { anim = AN_NONE; surf_destroy(); }
            }
            return;
        }
        if (switch_until && t < switch_until) { pend_at = switch_until; return; }
    }
    int want = visible && !(bar_autohide && tiled_here) && !(bar_autohide && presumed_hide), cur = surf && anim != AN_OUT;
    if (want && surf && anim == AN_OUT && desk_ms) { anim = AN_NONE; surf_destroy(); }   /* gone with its desktop: a new bar for this one */
    if (want && surf && anim == AN_OUT) {   /* wanted again while leaving: turn around from where it is */
        long long el = t - anim_t0; if (el > anim_ms) el = anim_ms;
        anim = AN_IN; anim_t0 = t - (anim_ms - el); pend_at = 0; need_draw = 1; return; }
    if (want == cur) { pend_at = 0; popwait_until = 0; pop_waited = 0; return; }   /* nothing to change (also cancels an Offset / popup wait) */
    if (!want) {   /* hide: a desktop switch takes it instantly; otherwise the appear animation backwards (2026-12-02) */
        pend_at = 0;
        if (mv) {   /* leaving its desktop (2026-12-03): the bar's popups stay open there (they leave with it like any window) */
            popwait_until = 0; pop_waited = 0; tip_hide(); tip_kind = -1;
            if (bar_anim == 0 && ws_ms > 0 && (ws_dxf || ws_dyf || ws_fade)) {   /* Window: slides away with its desktop */
                anim = AN_OUT; anim_dx = mv * ws_dxf * scr_w; anim_dy = mv * ws_dyf * scr_h; anim_fade = ws_fade; anim_curve = 0;
                anim_ms = ws_ms; anim_t0 = t; need_draw = 1;
                zwlr_layer_surface_v1_set_exclusive_zone(lsurf, 0); wl_surface_commit(surf);
                return; }
            anim = AN_NONE; surf_destroy(); return;
        }
        if (!mv && !pop_force && popups_exist()) {   /* the bar starts exactly when the popups' time is up */
            if (!popwait_until) { pop_used_ms = pop_close_ex(1); popwait_until = t + (pop_used_ms > 0 ? pop_used_ms : 1); pop_waited = 1; }
            return; }
        popwait_until = 0; bar_hiding(pop_waited);
        if (!mv && bar_appear && bar_appear_ms > 0) {
            long long el = anim == AN_IN ? t - anim_t0 : anim_ms;   /* closing while still appearing: reverse from there */
            appear_vec(); anim_fade = bar_appear == 1;
            anim_curve = bar_appear_lin ? 1 : bar_appear == 1 ? 2 : 0; anim_ms = bar_appear_ms;
            if (pop_waited && bar_pop_half) { anim_ms = bar_appear_ms - pop_used_ms > 0 ? bar_appear_ms - pop_used_ms : 1; el = anim_ms; }   /* popups had the first half */
            if (el > anim_ms) el = anim_ms;
            anim = AN_OUT; anim_t0 = t - (anim_ms - el); need_draw = 1; pop_waited = 0;
            zwlr_layer_surface_v1_set_exclusive_zone(lsurf, 0); wl_surface_commit(surf);   /* windows take the strip now */
            return;
        }
        pop_waited = 0; anim = AN_NONE; surf_destroy(); return;
    }
    if (bar_anim == 1 && !now_ && ws_ms > 0) { if (!pend_at) pend_at = t + ws_ms; return; }   /* Offset: wait */
    pend_at = 0; surf_create(); anim = AN_NONE; anim_fade = 0;
    if (bar_anim == 0 && mv && ws_ms > 0 && (ws_dxf || ws_dyf || ws_fade)) {   /* Window: in with the new desktop, from the other side */
        anim = AN_IN; anim_dx = -mv * ws_dxf * scr_w; anim_dy = -mv * ws_dyf * scr_h; anim_fade = ws_fade; anim_curve = 0; anim_ms = ws_ms; anim_t0 = t; }
    else if (bar_appear && bar_appear_ms > 0) {   /* fade / slide down */
        anim = AN_IN; appear_vec(); anim_fade = bar_appear == 1;
        anim_curve = bar_appear_lin ? 1 : bar_appear == 1 ? 2 : 0; anim_ms = bar_appear_ms; anim_t0 = t; }
    need_draw = 1;
}
static void bar_update(void) { bar_update_ex(0, 1); }
static void appear_vec(void) {
    anim_dx = anim_dy = 0;
    if (bar_appear != 2) return;
    if (bar_pos == 0) anim_dy = -BAR_H; else if (bar_pos == 1) anim_dy = BAR_H;
    else if (bar_pos == 2) anim_dx = -BAR_TH; else anim_dx = BAR_TH;
}
static void anim_tick(void) {
    long long t = now_ms();
    if (anim == AN_OUT && (t - anim_t0 >= anim_ms || (desk_ms && t - desk_t0 >= desk_ms))) { surf_destroy(); anim = AN_NONE; }
    if (pend_at && t >= pend_at) { pend_at = 0; switch_until = 0; bar_update_ex(0, 1); }
    if (popkill_at && t >= popkill_at) { char c[48]; snprintf(c, sizeof c, "dsh close 0 ws %d", popkill_ws); popkill_at = 0; if (popkill_ws != cur_ws) spawn(c); }
    if (popwait_until && t >= popwait_until) { popwait_until = 0; pop_force = 1; bar_update_ex(0, 1); pop_force = 0; }
    if (bar_autohide && t >= next_poll) { next_poll = t + POLL_MS; bar_recheck(); }
    if (!anim) return;
    if (t - anim_t0 >= anim_ms && !(anim == AN_OUT && desk_ms)) { if (anim == AN_OUT) surf_destroy(); anim = AN_NONE; }
    need_draw = 1;
}
static void desk_configure(void *d, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h) {
    (void)d;
    zwlr_layer_surface_v1_ack_configure(l, serial);
    if (!desk_buf) {
        int fd = memfd_create("litebar-desk", MFD_CLOEXEC);
        if (fd < 0 || ftruncate(fd, 4) < 0) { if (fd >= 0) close(fd); return; }
        struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, 4);   /* one fully transparent pixel */
        desk_buf = wl_shm_pool_create_buffer(pool, 0, 1, 1, 4, WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool); close(fd);
    }
    wl_surface_attach(desk_surf, desk_buf, 0, 0);
    wp_viewport_set_destination(desk_vp, w, h);
    wl_surface_damage_buffer(desk_surf, 0, 0, 1, 1);
    wl_surface_commit(desk_surf);
}
static void desk_ls_closed(void *d, struct zwlr_layer_surface_v1 *l) { (void)d; (void)l; desk_closed = 1; }
static const struct zwlr_layer_surface_v1_listener desk_lis = { desk_configure, desk_ls_closed };
static void desk_create(void) {
    if (!vporter || !lshell) return;
    desk_surf = wl_compositor_create_surface(comp);
    desk_vp = wp_viewporter_get_viewport(vporter, desk_surf);
    desk_ls = zwlr_layer_shell_v1_get_layer_surface(lshell, desk_surf, NULL, ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM, "desktop-clicks");
    zwlr_layer_surface_v1_add_listener(desk_ls, &desk_lis, NULL);
    zwlr_layer_surface_v1_set_anchor(desk_ls, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                     ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(desk_ls, -1);   /* whole screen, ignore the bar's reserved strip */
    wl_surface_commit(desk_surf);
}
static void desk_destroy(void) {
    if (desk_ls) zwlr_layer_surface_v1_destroy(desk_ls);
    if (desk_vp) wp_viewport_destroy(desk_vp);
    if (desk_surf) wl_surface_destroy(desk_surf);
    desk_ls = NULL; desk_vp = NULL; desk_surf = NULL; ptr_on_desk = 0;
}

/* ---------------------------------------------------------------- main loop (libpulse's loop, our poll) */
static void bus_process(sd_bus *b) { if (b) while (sd_bus_process(b, NULL) > 0) ; }
static int bus_timeout_ms(sd_bus *b) {
    uint64_t t; if (!b || sd_bus_get_timeout(b, &t) < 0 || t == UINT64_MAX) return -1;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t now = ts.tv_sec * 1000000ULL + ts.tv_nsec / 1000;
    return t <= now ? 0 : (int)((t - now + 999) / 1000);
}
static int min_to(int a, int b) { return a < 0 ? b : b < 0 ? a : a < b ? a : b; }

static int poll_cb(struct pollfd *ufds, unsigned long nfds, int timeout, void *ud) {
    (void)ud;
    struct pollfd f[nfds + 8];
    memcpy(f, ufds, nfds * sizeof *f);
    int n = nfds, iw, ihy = -1, isig, imenu = -1;
    while (wl_display_prepare_read(dpy) != 0) wl_display_dispatch_pending(dpy);
    wl_display_flush(dpy);
    iw = n; f[n++] = (struct pollfd){ wl_display_get_fd(dpy), POLLIN, 0 };
    if (sysbus) { f[n++] = (struct pollfd){ sd_bus_get_fd(sysbus), sd_bus_get_events(sysbus), 0 }; }
    if (userbus) { f[n++] = (struct pollfd){ sd_bus_get_fd(userbus), sd_bus_get_events(userbus), 0 }; }
    if (hyfd >= 0) { ihy = n; f[n++] = (struct pollfd){ hyfd, POLLIN, 0 }; }
    isig = n; f[n++] = (struct pollfd){ sigfd, POLLIN, 0 };
    if (menu_fd >= 0) { imenu = n; f[n++] = (struct pollfd){ menu_fd, POLLIN, 0 }; }
    int incs = -1; if (ncs_fd >= 0) { incs = n; f[n++] = (struct pollfd){ ncs_fd, POLLIN, 0 }; }

    long long now = now_ms();
    int to = timeout;
    to = min_to(to, bus_timeout_ms(sysbus));
    to = min_to(to, bus_timeout_ms(userbus));
    to = min_to(to, next_clock > now ? (int)(next_clock - now) : 0);
    to = min_to(to, next_bat > now ? (int)(next_bat - now) : 0);
    if (!strcmp(bat_status, "Discharging")) to = min_to(to, next_pw > now ? (int)(next_pw - now) : 0);
    if (hy_retry_at) to = min_to(to, hy_retry_at > now ? (int)(hy_retry_at - now) : 0);
    if (pa_retry_at) to = min_to(to, pa_retry_at > now ? (int)(pa_retry_at - now) : 0);
    if (ncs_retry_at) to = min_to(to, ncs_retry_at > now ? (int)(ncs_retry_at - now) : 0);
    if (need_draw && configured) to = min_to(to, 0);
    if (anim) to = min_to(to, 8);
    if (popwait_until) to = min_to(to, popwait_until > now ? (int)(popwait_until - now) : 0);
    if (bar_autohide) to = min_to(to, next_poll > now ? (int)(next_poll - now) : 0);
    if (pend_at) to = min_to(to, pend_at > now ? (int)(pend_at - now) : 0);
    if (tip_due) to = min_to(to, tip_due > now ? (int)(tip_due - now) : 0);
    { long long ne = np_next_expire(); if (ne) to = min_to(to, ne > now ? (int)(ne - now) : 0); }
    if (np_dirty && np_configured && !np_busy) to = min_to(to, 0);
    if (tip_surf) to = min_to(to, tip_refresh > now ? (int)(tip_refresh - now) : 0);
    if (tip_dirty && tip_configured && !tip_busy) to = min_to(to, 0);

    int r = poll(f, n, to);
    if (r < 0) { wl_display_cancel_read(dpy); return errno == EINTR ? 0 : -1; }

    if (f[iw].revents & POLLIN) { if (wl_display_read_events(dpy) < 0) { fprintf(stderr, "litebar: wayland connection lost\n"); exit(1); } }
    else wl_display_cancel_read(dpy);
    if (f[iw].revents & (POLLERR | POLLHUP)) exit(1);
    if (wl_display_dispatch_pending(dpy) < 0) exit(1);

    bus_process(sysbus); bus_process(userbus);
    if (ihy >= 0 && f[ihy].revents) hypr_read();
    if (f[isig].revents & POLLIN) {
        struct signalfd_siginfo si;
        while (read(sigfd, &si, sizeof si) == sizeof si) {
            if (si.ssi_signo == SIGUSR1) {   /* Super+Space: hide what's shown, show what isn't */
                if (surf && anim != AN_OUT) visible = 0; else { visible = 1; presumed_hide = 0; }
                bar_update_ex(0, 1); }
            else if (si.ssi_signo == SIGUSR2) { theme_load(); settings_load(); anim_load();
                if (BAR_VERT) vbar_w = vbar_width();   /* font size may have changed */
                if (surf && (surf_pos != bar_pos || surf_th != BAR_TH)) { anim = AN_NONE; surf_destroy(); np_dirty = 1; }   /* moved: a new bar on the new edge */ tiled_check(); ws_mv = 0; prev_tiled = tiled_here; if (!bar_presumed) presumed_hide = 0; bar_update();
                if (lsurf) { zwlr_layer_surface_v1_set_exclusive_zone(lsurf, bar_autohide ? 0 : BAR_TH); wl_surface_commit(surf); } notif_load(); dnd_load(); need_draw = 1; np_dirty = 1; tip_dirty = 1; }
            else if ((int)si.ssi_signo == SIGRTMIN + 1) np_close_all(2);
            else exit(0);
        }
    }
    if (imenu >= 0 && f[imenu].revents) {
        ssize_t k = read(menu_fd, menu_out + menu_len, sizeof menu_out - 1 - menu_len);
        if (k > 0) menu_len += k; else menu_done();
    }
    now = now_ms();
    if (now >= next_clock) clock_update();
    if (now >= next_bat) { bat_update(); next_bat = now + 5000; }
    if (now >= next_pw) { pw_sample(); next_pw = now + 1000; }
    if (hy_retry_at && now >= hy_retry_at) { hy_retry_at = 0; hypr_init(); }
    if (incs >= 0 && f[incs].revents) ncs_read();
    if (ncs_fd < 0 && ncs_retry_at && now >= ncs_retry_at) ncs_connect();
    if (tip_due && now >= tip_due) { tip_due = 0; tip_show(); }
    if (tip_surf && now >= tip_refresh) tip_dirty = 1;
    np_expire(now);

    int pr = 0;
    for (unsigned long i = 0; i < nfds; i++) { ufds[i].revents = f[i].revents; if (f[i].revents) pr++; }
    return pr;
}

int main(void) {
    sigset_t ss; sigemptyset(&ss); sigaddset(&ss, SIGUSR1); sigaddset(&ss, SIGUSR2); sigaddset(&ss, SIGTERM); sigaddset(&ss, SIGINT); sigaddset(&ss, SIGRTMIN + 1);
    sigprocmask(SIG_BLOCK, &ss, NULL);
    sigfd = signalfd(-1, &ss, SFD_CLOEXEC | SFD_NONBLOCK);
    signal(SIGPIPE, SIG_IGN);

    fcft_init(FCFT_LOG_COLORIZE_NEVER, false, FCFT_LOG_CLASS_ERROR);
    theme_load();
    settings_load();
    if (!font) { fprintf(stderr, "litebar: font not found\n"); return 1; }

    dpy = wl_display_connect(NULL);
    if (!dpy) { fprintf(stderr, "litebar: no wayland display\n"); return 1; }
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &reg_lis, NULL);
    wl_display_roundtrip(dpy);
    if (!comp || !shm || !lshell) { fprintf(stderr, "litebar: compositor lacks layer-shell\n"); return 1; }
    if (cshape_mgr && ptr && !cshape) cshape = wp_cursor_shape_manager_v1_get_pointer(cshape_mgr, ptr);
    surf_create();
    desk_create();

    if (sd_bus_open_system(&sysbus) >= 0) {
        sd_bus_match_signal(sysbus, NULL, "org.freedesktop.NetworkManager", "/org/freedesktop/NetworkManager",
            "org.freedesktop.DBus.Properties", "PropertiesChanged", net_sig, NULL);
        sd_bus_match_signal(sysbus, NULL, "org.freedesktop.NetworkManager", NULL, "org.freedesktop.NetworkManager", "StateChanged", net_sig, NULL);
        sd_bus_add_match(sysbus, NULL, "type='signal',sender='org.bluez'", bt_sig, NULL);
        sd_bus_match_signal(sysbus, NULL, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameOwnerChanged", bt_sig, NULL);
    } else sysbus = NULL;
    if (sd_bus_open_user(&userbus) >= 0) {
        sd_bus_add_object_vtable(userbus, NULL, "/StatusNotifierWatcher", "org.kde.StatusNotifierWatcher", watcher_vt, NULL);
        sd_bus_match_signal(userbus, NULL, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameOwnerChanged", name_owner_changed, NULL);
        int r = sd_bus_request_name(userbus, "org.kde.StatusNotifierWatcher", SD_BUS_NAME_REPLACE_EXISTING | SD_BUS_NAME_QUEUE);
        if (r < 0) fprintf(stderr, "litebar: tray watcher name: %s\n", strerror(-r));
        char host[64]; snprintf(host, sizeof host, "org.kde.StatusNotifierHost-%d", getpid());
        sd_bus_request_name(userbus, host, 0);
        watcher_emit("StatusNotifierHostRegistered", NULL);
        sd_bus_add_object_vtable(userbus, NULL, "/org/freedesktop/Notifications", "org.freedesktop.Notifications", notif_vt, NULL);
        r = sd_bus_request_name(userbus, "org.freedesktop.Notifications", SD_BUS_NAME_REPLACE_EXISTING | SD_BUS_NAME_QUEUE);
        if (r < 0) fprintf(stderr, "litebar: notifications name: %s\n", strerror(-r));
    } else userbus = NULL;

    pml = pa_mainloop_new();
    pa_mainloop_set_poll_func(pml, poll_cb, NULL);
    pa_connect();

    bat_update(); next_bat = now_ms() + 5000;
    notif_init(); dnd_load();
    ncs_connect();
    hypr_init();
    anim_load(); tiled_check(); prev_tiled = tiled_here; bar_update();

    for (;;) {
        if (pa_retry_at && now_ms() >= pa_retry_at) { pa_retry_at = 0; pa_connect(); }
        if (pa_dirty && pctx && pa_context_get_state(pctx) == PA_READY) {
            pa_dirty = 0;
            pa_operation *o = pa_context_get_server_info(pctx, server_cb, NULL);
            if (o) pa_operation_unref(o);
        }
        if (net_dirty && sysbus) net_query();
        if (bt_dirty && sysbus) bt_query();
        if (surf_closed) { surf_closed = 0; surf_destroy(); bar_update(); }
        if (desk_closed) { desk_closed = 0; desk_destroy(); desk_create(); }
        anim_tick();
        if (need_draw) { update_hover(); draw(); }
        if (tip_dirty && tip_configured && !tip_busy) tip_draw();
        if (np_dirty && np_configured && !np_busy) np_draw();
        if (pa_mainloop_iterate(pml, 1, NULL) < 0) { fprintf(stderr, "litebar: main loop failed\n"); return 1; }
    }
}
