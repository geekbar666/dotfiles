/* litebar: the lite desktop's top bar, a small C replacement for waybar (2026-11-30).
 * Same layout, colours, font and clicks as ~/.config/waybar (config.jsonc + style.css).
 * Hover panels (2026-11-30), like waybar's tooltips: battery (% · time left, one line, like waybar), Wi-Fi (network, signal, IP), Bluetooth (connected devices), sound (output, volume),
 * clock (month calendar, today inverted), tray icons (app title).
 * Bell (2026-11-30): records every notification (D-Bus monitor on Notify) to ~/.local/state/lite/notifications.tsv;
 * filled bell = unread, hover = newest one, click = notif-tui (history, Clear All). SIGUSR2 also re-reads it.
 *   left : logo · app name · File Edit View Window Help      right: tray · wifi · bluetooth · sound · battery · clock
 * Libraries: wayland-client + wlr-layer-shell, fcft + pixman (shared with the foot server), sd-bus (libsystemd),
 * libpulse (volume, declared by hand below, no -dev package needed), libpng (tray icons from the icon theme).
 * Tray: own StatusNotifierWatcher + host. Icons as raw pixels (Electron apps) or PNG from the theme; SVG-only icons
 * show the app's first letter (no SVG library on purpose). Right-click menus open in menu-tui, like File/Edit.
 * Layer namespace is "waybar" so dsh (popup placement) and Hyprland layer rules keep working.
 * Settings shared with System Preferences (which edits the waybar files): clock format and battery % from
 * ~/.config/waybar/config.jsonc, font size from style.css. SIGUSR1 = show/hide (ds bar-toggle), SIGUSR2 = re-read them. */
#define _GNU_SOURCE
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

/* ---------------------------------------------------------------- look (from style.css) */
#define BAR_H     26
#define FONT      "JetBrainsMono Nerd Font:pixelsize=%d:style=Medium"
#define C_FG      0xe6e6e6
#define C_GREY    0x4d4d4d
#define C_DIM     0x808080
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
static struct wp_cursor_shape_device_v1 *cshape;
static struct wl_surface *surf;
static struct zwlr_layer_surface_v1 *lsurf;
static int bar_w, configured, visible = 1, need_draw = 1;
static struct fcft_font *font;

typedef struct { struct wl_buffer *wb; pixman_image_t *img; void *data; size_t size; int w, busy; } Buf;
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
static sd_bus *monbus;
static char notif_path[512], notif_seen_path[512];
static int notif_count, notif_unread, notif_dnd;   /* dnd = mako's do-not-disturb mode (bell with a slash) */

/* clickable areas from the last draw */
enum { A_LOGO, A_APP, A_FILE, A_EDIT, A_VIEW, A_WINDOW, A_HELP, A_TRAY, A_NET, A_BT, A_VOL, A_BAT, A_BELL, A_CLOCK };
typedef struct { int x0, x1, kind, idx; } Area;
static Area areas[64]; static int nareas;
static int ptr_x = -1, ptr_in, hover = -1;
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
static Buf *get_buf(int w) {
    for (int i = 0; i < 2; i++) {
        Buf *b = &bufs[i];
        if (b->busy) continue;
        if (b->wb && b->w == w) return b;
        if (b->wb) { wl_buffer_destroy(b->wb); pixman_image_unref(b->img); munmap(b->data, b->size); b->wb = NULL; }
        int stride = w * 4; b->size = (size_t)stride * BAR_H; b->w = w;
        int fd = memfd_create("litebar", MFD_CLOEXEC);
        if (fd < 0 || ftruncate(fd, b->size) < 0) { perror("memfd"); exit(1); }
        b->data = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, b->size);
        b->wb = wl_shm_pool_create_buffer(pool, 0, w, BAR_H, stride, WL_SHM_FORMAT_XRGB8888);
        wl_shm_pool_destroy(pool); close(fd);
        wl_buffer_add_listener(b->wb, &buf_lis, b);
        b->img = pixman_image_create_bits(PIXMAN_x8r8g8b8, w, BAR_H, b->data, stride);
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

static void draw(void) {
    if (!configured || !surf || !bar_w) return;
    Buf *b = get_buf(bar_w);
    if (!b) { need_draw = 1; return; }   /* both busy: try again on release */
    need_draw = 0;
    pixman_image_t *img = b->img;
    fill(img, 0, 0, bar_w, BAR_H, 0x000000);
    nareas = 0;

    /* left */
    int x = 0, w;
    const char *logo = "";
    w = 12 + text_w(logo) + 12;
    add_area(x, x + w, A_LOGO, 0);
    if (hover == nareas - 1) fill(img, x, 0, w, BAR_H, C_FG);
    text(img, x + 12, logo, hover == nareas - 1 ? 0 : C_FG); x += w;
    if (*appname) {
        w = 4 + text_w(appname) + 10;
        add_area(x, x + w, A_APP, 0);
        if (hover == nareas - 1) fill(img, x, 0, w, BAR_H, C_FG);
        text(img, x + 4, appname, hover == nareas - 1 ? 0 : C_FG); x += w;
    }
    for (int i = 0; i < 5; i++) {
        w = 8 + text_w(M_LABEL[i]) + 8;
        add_area(x, x + w, A_FILE + i, 0);
        if (hover == nareas - 1) fill(img, x, 0, w, BAR_H, C_FG);
        text(img, x + 8, M_LABEL[i], hover == nareas - 1 ? 0 : C_FG); x += w;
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
        if (strcmp(bat_status, "Charging") && bat_cap <= 20) { fill(img, x, 0, w, BAR_H, bat_cap <= 10 ? 0xffffff : C_FG); fg = 0; }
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
            else { int tw = text_w(it->letter); text(img, x + (TRAY_ICON - tw) / 2, it->letter, it->attention ? 0 : C_FG); }
        }
        x -= 9;
    }

    wl_surface_attach(surf, b->wb, 0, 0);
    wl_surface_damage_buffer(surf, 0, 0, bar_w, BAR_H);
    wl_surface_commit(surf);
    b->busy = 1;
}

/* ---------------------------------------------------------------- tray icons */
static pixman_image_t *scale_icon(uint32_t *argb, int sw, int sh) {
    pixman_image_t *src = pixman_image_create_bits(PIXMAN_a8r8g8b8, sw, sh, argb, sw * 4);
    pixman_image_t *dst = pixman_image_create_bits(PIXMAN_a8r8g8b8, TRAY_ICON, TRAY_ICON, NULL, TRAY_ICON * 4);
    int big = sw > sh ? sw : sh;
    double f = (double)big / TRAY_ICON;   /* source pixels per output pixel */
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
    pixman_image_composite32(PIXMAN_OP_SRC, src, NULL, dst, 0, 0, 0, 0, (TRAY_ICON - dw) / 2, (TRAY_ICON - dh) / 2, dw, dh);
    pixman_image_unref(src);
    return dst;
}
static void premul(uint32_t *px, size_t n) {
    for (size_t i = 0; i < n; i++) {
        uint32_t p = px[i], a = p >> 24;
        if (a == 255) continue;
        uint32_t r = ((p >> 16) & 0xff) * a / 255, g = ((p >> 8) & 0xff) * a / 255, b = (p & 0xff) * a / 255;
        px[i] = a << 24 | r << 16 | g << 8 | b;
    }
}
static pixman_image_t *load_png(const char *path) {
    png_image im; memset(&im, 0, sizeof im); im.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_file(&im, path)) return NULL;
    im.format = PNG_FORMAT_BGRA;   /* = native a8r8g8b8 on little endian */
    uint32_t *px = malloc(PNG_IMAGE_SIZE(im));
    if (!px || !png_image_finish_read(&im, NULL, px, 0, NULL)) { free(px); png_image_free(&im); return NULL; }
    premul(px, (size_t)im.width * im.height);
    pixman_image_t *r = scale_icon(px, im.width, im.height);
    free(px);
    return r;
}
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
    static const char *sizes[] = { "16x16", "22x22", "24x24", "32x32", "48x48", "64x64", "128x128", "256x256", "512x512" };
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
static void server_cb(pa_context *c, const pa_server_info *i, void *ud) {
    (void)ud;
    if (!i || !i->default_sink_name) return;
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
static char hybuf[8192]; static size_t hylen;
static void hypr_read(void) {
    ssize_t r = read(hyfd, hybuf + hylen, sizeof hybuf - 1 - hylen);
    if (r <= 0) { close(hyfd); hyfd = -1; hylen = 0; hy_retry_at = now_ms() + 1000; return; }
    hylen += r; hybuf[hylen] = 0;
    char *s = hybuf, *nl;
    while ((nl = strchr(s, '\n'))) {
        *nl = 0;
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
static void click(uint32_t button) {
    int L = button == 0x110, R = button == 0x111;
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
static void dnd_load(void) {
    char o[256] = ""; FILE *f = popen("makoctl mode 2>/dev/null", "r");
    if (f) { size_t k = fread(o, 1, sizeof o - 1, f); o[k] = 0; pclose(f); }
    int d = strstr(o, "do-not-disturb") != NULL;
    if (d != notif_dnd) { notif_dnd = d; need_draw = 1; }
}
static void notif_record(sd_bus_message *m) {
    const char *app = "", *icon = "", *sum = "", *body = ""; uint32_t rid = 0;
    if (sd_bus_message_read(m, "susss", &app, &rid, &icon, &sum, &body) < 0) return;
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
    notif_load();
    /* a second session-bus connection that only watches Notify calls (like `busctl monitor`) */
    const char *addr = getenv("DBUS_SESSION_BUS_ADDRESS"); char ab[256];
    if (!addr || !*addr) { const char *rt = getenv("XDG_RUNTIME_DIR"); snprintf(ab, sizeof ab, "unix:path=%s/bus", rt ? rt : "/run/user/1000"); addr = ab; }
    if (sd_bus_new(&monbus) < 0) { monbus = NULL; return; }
    sd_bus_set_monitor(monbus, 1); sd_bus_set_bus_client(monbus, 1); sd_bus_set_address(monbus, addr);
    if (sd_bus_start(monbus) < 0) { sd_bus_unref(monbus); monbus = NULL; return; }
    sd_bus_message *call = NULL;
    sd_bus_message_new_method_call(monbus, &call, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus.Monitoring", "BecomeMonitor");
    sd_bus_message_append(call, "as", 1, "type='method_call',interface='org.freedesktop.Notifications',member='Notify'");
    sd_bus_message_append(call, "u", 0);
    sd_bus_error e = SD_BUS_ERROR_NULL;
    int r = sd_bus_call(monbus, call, 0, &e, NULL);
    sd_bus_message_unref(call); sd_bus_error_free(&e);
    if (r < 0) { fprintf(stderr, "litebar: notification monitor: %s\n", strerror(-r)); sd_bus_unref(monbus); monbus = NULL; }
}
static void notif_process(void) {
    if (!monbus) return;
    for (;;) {
        sd_bus_message *m = NULL;
        int r = sd_bus_process(monbus, &m);
        if (r < 0) { sd_bus_unref(monbus); monbus = NULL; return; }
        if (m) { if (sd_bus_message_is_method_call(m, "org.freedesktop.Notifications", "Notify")) notif_record(m); sd_bus_message_unref(m); }
        if (r == 0) return;
    }
}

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
static struct fcft_font *font_bold;
static int tip_cw(void) { return text_w("0"); }
static int tip_lh(void) { return font->height + 5; }
static void tip_layout(Row *rows, int n, int *ow, int *oh) {
    int cols = 24;
    for (int i = 0; i < n; i++) { int c = u8cols(rows[i].lab) + (*rows[i].val ? u8cols(rows[i].val) + 3 : 0) + 2; if (c > cols) cols = c; }
    *ow = cols * tip_cw() + 2; *oh = n * tip_lh() + 2 * TIP_VPAD + 2;
}
static void tip_render(pixman_image_t *img, Row *rows, int n, int w, int h) {
    int cw = tip_cw(), lh = tip_lh();
    if (!font_bold) {
        char nm[128]; snprintf(nm, sizeof nm, "JetBrainsMono Nerd Font:pixelsize=%d:style=Bold", font_px);
        const char *names[] = { nm };
        font_bold = fcft_from_name(1, names, NULL);
    }
    fill(img, 0, 0, w, h, C_DIM);                 /* 1 px frame */
    fill(img, 1, 1, w - 2, h - 2, 0x000000);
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
            text_at(img, x + rows[i].hl0 * cw, base, tmp, 0x000000);
        }
    }
}
static void tip_draw(void) {
    if (!tip_surf || !tip_configured || tip_busy) { tip_dirty = 1; return; }
    tip_dirty = 0;
    Row rows[TIP_ROWS];
    int n = tip_rows(rows);
    if (!n) { tip_hide(); return; }
    int w, h; tip_layout(rows, n, &w, &h);
    int left = (tip_x0 + tip_x1) / 2 - w / 2;
    if (left + w > bar_w) left = bar_w - w;
    if (left < 0) left = 0;
    if (w != tip_w || h != tip_h) {   /* new size: ask for it, draw after the compositor's configure */
        zwlr_layer_surface_v1_set_size(tip_ls, w, h);
        zwlr_layer_surface_v1_set_margin(tip_ls, BAR_H, 0, 0, left);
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
    zwlr_layer_surface_v1_set_margin(tip_ls, BAR_H, 0, 0, left);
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
    zwlr_layer_surface_v1_set_anchor(tip_ls, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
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
    (void)d; (void)p; (void)s; (void)y;
    ptr_in = 1; ptr_x = wl_fixed_to_int(x);
    if (cshape) wp_cursor_shape_device_v1_set_shape(cshape, serial, WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
    update_hover();
}
static void p_leave(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) {
    (void)d; (void)p; (void)serial; (void)s; ptr_in = 0; update_hover();
}
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)p; (void)t; (void)y; ptr_x = wl_fixed_to_int(x); update_hover();
}
static void p_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t t, uint32_t button, uint32_t state) {
    (void)d; (void)p; (void)serial; (void)t;
    if (state == WL_POINTER_BUTTON_STATE_PRESSED) { tip_hide(); tip_kind = -1; click(button); }
}
static void p_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t axis, wl_fixed_t v) {
    (void)d; (void)p; (void)t;
    if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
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
    else if (!strcmp(iface, wp_cursor_shape_manager_v1_interface.name)) cshape_mgr = wl_registry_bind(r, name, &wp_cursor_shape_manager_v1_interface, 1);
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t name) { (void)d; (void)r; (void)name; }
static const struct wl_registry_listener reg_lis = { reg_global, reg_remove };

static void surf_destroy(void);
static void ls_configure(void *d, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h) {
    (void)d; (void)h;
    zwlr_layer_surface_v1_ack_configure(l, serial);
    bar_w = w; configured = 1; need_draw = 1;
}
static int surf_closed;
static void ls_closed(void *d, struct zwlr_layer_surface_v1 *l) { (void)d; (void)l; surf_closed = 1; }
static const struct zwlr_layer_surface_v1_listener ls_lis = { ls_configure, ls_closed };

static void surf_create(void) {
    surf = wl_compositor_create_surface(comp);
    lsurf = zwlr_layer_shell_v1_get_layer_surface(lshell, surf, NULL, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "waybar");
    zwlr_layer_surface_v1_add_listener(lsurf, &ls_lis, NULL);
    zwlr_layer_surface_v1_set_anchor(lsurf, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_size(lsurf, 0, BAR_H);
    zwlr_layer_surface_v1_set_exclusive_zone(lsurf, BAR_H);
    wl_surface_commit(surf);
    configured = 0;
}
static void surf_destroy(void) {
    if (lsurf) zwlr_layer_surface_v1_destroy(lsurf);
    if (surf) wl_surface_destroy(surf);
    lsurf = NULL; surf = NULL; configured = 0; ptr_in = 0; hover = -1; tip_hide(); tip_kind = -1;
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
    if (monbus) { f[n++] = (struct pollfd){ sd_bus_get_fd(monbus), sd_bus_get_events(monbus), 0 }; }
    if (hyfd >= 0) { ihy = n; f[n++] = (struct pollfd){ hyfd, POLLIN, 0 }; }
    isig = n; f[n++] = (struct pollfd){ sigfd, POLLIN, 0 };
    if (menu_fd >= 0) { imenu = n; f[n++] = (struct pollfd){ menu_fd, POLLIN, 0 }; }

    long long now = now_ms();
    int to = timeout;
    to = min_to(to, bus_timeout_ms(sysbus));
    to = min_to(to, bus_timeout_ms(userbus));
    to = min_to(to, next_clock > now ? (int)(next_clock - now) : 0);
    to = min_to(to, next_bat > now ? (int)(next_bat - now) : 0);
    if (hy_retry_at) to = min_to(to, hy_retry_at > now ? (int)(hy_retry_at - now) : 0);
    if (pa_retry_at) to = min_to(to, pa_retry_at > now ? (int)(pa_retry_at - now) : 0);
    if (need_draw && configured) to = min_to(to, 0);
    if (tip_due) to = min_to(to, tip_due > now ? (int)(tip_due - now) : 0);
    if (tip_surf) to = min_to(to, tip_refresh > now ? (int)(tip_refresh - now) : 0);
    if (tip_dirty && tip_configured && !tip_busy) to = min_to(to, 0);

    int r = poll(f, n, to);
    if (r < 0) { wl_display_cancel_read(dpy); return errno == EINTR ? 0 : -1; }

    if (f[iw].revents & POLLIN) { if (wl_display_read_events(dpy) < 0) { fprintf(stderr, "litebar: wayland connection lost\n"); exit(1); } }
    else wl_display_cancel_read(dpy);
    if (f[iw].revents & (POLLERR | POLLHUP)) exit(1);
    if (wl_display_dispatch_pending(dpy) < 0) exit(1);

    bus_process(sysbus); bus_process(userbus); notif_process();
    if (ihy >= 0 && f[ihy].revents) hypr_read();
    if (f[isig].revents & POLLIN) {
        struct signalfd_siginfo si;
        while (read(sigfd, &si, sizeof si) == sizeof si) {
            if (si.ssi_signo == SIGUSR1) { visible = !visible; if (visible) surf_create(); else surf_destroy(); }
            else if (si.ssi_signo == SIGUSR2) { settings_load(); notif_load(); dnd_load(); }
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
    if (hy_retry_at && now >= hy_retry_at) { hy_retry_at = 0; hypr_init(); }
    if (tip_due && now >= tip_due) { tip_due = 0; tip_show(); }
    if (tip_surf && now >= tip_refresh) tip_dirty = 1;

    int pr = 0;
    for (unsigned long i = 0; i < nfds; i++) { ufds[i].revents = f[i].revents; if (f[i].revents) pr++; }
    return pr;
}

int main(void) {
    sigset_t ss; sigemptyset(&ss); sigaddset(&ss, SIGUSR1); sigaddset(&ss, SIGUSR2); sigaddset(&ss, SIGTERM); sigaddset(&ss, SIGINT);
    sigprocmask(SIG_BLOCK, &ss, NULL);
    sigfd = signalfd(-1, &ss, SFD_CLOEXEC | SFD_NONBLOCK);
    signal(SIGPIPE, SIG_IGN);

    fcft_init(FCFT_LOG_COLORIZE_NEVER, false, FCFT_LOG_CLASS_ERROR);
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
    } else userbus = NULL;

    pml = pa_mainloop_new();
    pa_mainloop_set_poll_func(pml, poll_cb, NULL);
    pa_connect();

    bat_update(); next_bat = now_ms() + 5000;
    notif_init(); dnd_load();
    hypr_init();

    for (;;) {
        if (pa_retry_at && now_ms() >= pa_retry_at) { pa_retry_at = 0; pa_connect(); }
        if (pa_dirty && pctx && pa_context_get_state(pctx) == PA_READY) {
            pa_dirty = 0;
            pa_operation *o = pa_context_get_server_info(pctx, server_cb, NULL);
            if (o) pa_operation_unref(o);
        }
        if (net_dirty && sysbus) net_query();
        if (bt_dirty && sysbus) bt_query();
        if (surf_closed) { surf_closed = 0; surf_destroy(); if (visible) surf_create(); }
        if (need_draw) { update_hover(); draw(); }
        if (tip_dirty && tip_configured && !tip_busy) tip_draw();
        if (pa_mainloop_iterate(pml, 1, NULL) < 0) { fprintf(stderr, "litebar: main loop failed\n"); return 1; }
    }
}
