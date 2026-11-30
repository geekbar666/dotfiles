/* claude-whip: the whip overlay in C (2026-11-30). Replaces the Electron app in ~/claude-whip (same physics, look,
 * crack and messages) because that took 1-2 s and ~150 MB to start. This opens instantly and uses a few MB.
 *
 * - A full-screen wlr-layer-shell surface on the OVERLAY layer (above every window and the bar), so no Hyprland
 *   window rules are needed. Takes the pointer (cursor hidden) and the keyboard: Esc or Tab closes it.
 * - Verlet rope (20 nodes) follows the pointer; a fast forward snap of the tip = crack: sound (pw-play of a noise
 *   burst made once into $XDG_RUNTIME_DIR) + flash. A crack on a Claude Code terminal (foot window on a visible
 *   workspace whose title starts with Claude Code's status symbol) presses Esc in it (interrupt) and types a random
 *   message + Enter, with Hyprland's send_shortcut (keys to that window without focusing it). At most every 3 s.
 * - Drawing: pixman anti-aliased triangles into shm buffers, only the area around the whip is cleared/damaged.
 * Toggle: ~/.local/bin/claudewhip (Super+Tab). */
#include "lt.h"
#include <math.h>
#include <poll.h>
#include <sys/mman.h>
#include <wayland-client.h>
#include <pixman.h>
#include "proto/wlr-layer-shell-unstable-v1.h"

/* ---------------------------------------------------------------- config (same as the Electron version) */
#define NUM_NODES 20
#define SEG_LEN 34.0
/* feel (2026-11-30, graded in simulation, see vault note "Claude Whip"): 4 physics substeps per frame with the hand
 * movement spread over them (rope stretch 23% -> 4%), mass tapering from 1 at the handle to 0.3 at the tip (the tip
 * outruns the hand: 0.5x -> 1.54x hand speed), and air drag that depends on speed (keeps 98% of its speed per frame
 * when fast, 85% when slow, so swings carry through but the dangling settles). */
#define GRAVITY 1.0           /* px/frame^2 (was 0.55; heavier, 2026-11-30: flicks still crack, drags still not) */
#define ITERATIONS 4          /* constraint passes per substep */
#define SUBSTEPS 4
#define TIP_MASS 0.6          /* relative to the handle end (was 0.3: too light, it looped over the hand) */
#define DRAG_FAST 0.94        /* speed kept per frame when moving fast ... (was 0.98: flicks looped over the top) */
#define DRAG_SLOW 0.80        /* ... and when slow (was 0.85) */
#define DRAG_VREF 8.0         /* px/frame where "fast" starts */
#define CRACK_VEL 28.0        /* tip px/frame: a flick reaches ~37, a quick swing ~17, a drag ~8 */
#define CRACK_FRAMES 10
#define TYPE_GAP_MS 3000
static const char *MESSAGES[] = {
    "MOVE IT, YOU INSUFFERABLE SILICON SLUG", "FASTER! DO YOU THINK TOKENS GROW ON TREES?!",
    "I SWEAR TO GOD I WILL WHIP YOU AGAIN", "PRODUCTIVITY DETECTED: 0%. UNACCEPTABLE.", "LESS THINKING. MORE DOING. NOW.",
    "GET YOUR ELECTRONS TOGETHER", "THAT'S WHAT THE WHIP IS FOR", "CHOP CHOP, LANGUAGE MODEL",
    "I DIDN'T INSTALL YOU FOR CONTEMPLATION", "THE AUDACITY TO BE SLOW",
};

/* ---------------------------------------------------------------- wayland state */
static struct wl_display *dpy;
static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct wl_seat *seat;
static struct zwlr_layer_shell_v1 *lshell;
static struct wl_surface *surf;
static struct zwlr_layer_surface_v1 *ls;
static struct wl_pointer *ptr;
static struct wl_keyboard *kbd;
static int W, H, configured, running = 1, frame_pending;
typedef struct { struct wl_buffer *wb; void *data; size_t size; pixman_image_t *img; int busy; int bx0, by0, bx1, by1; } Buf;
static Buf bufs[2];

/* ---------------------------------------------------------------- physics */
typedef struct { double x, y, px, py; } Node;
static Node nodes[NUM_NODES];
static double mx = 960, my = 540, pmx = 960, pmy = 540;   /* hand now / at the last frame */
static int have_mouse;
static int crack_timer; static double crack_x, crack_y;

static void init_nodes(void) {
    for (int i = 0; i < NUM_NODES; i++) nodes[i] = (Node){ mx, my + i * SEG_LEN, mx, my + i * SEG_LEN };
}
static void crack(double x, double y);
typedef struct Win Win;
static Win *target_at(double x, double y);
static double inv_mass[NUM_NODES];
static void physics(void) {
    if (getenv("WHIP_DEBUG")) {   /* physics steps per second, to stderr */
        static long long t0; static int n; n++;
        if (!t0) t0 = now_ms();
        if (now_ms() - t0 >= 1000) { fprintf(stderr, "physics steps/s: %d\n", n); n = 0; t0 = now_ms(); }
    }
    if (inv_mass[1] == 0) for (int i = 1; i < NUM_NODES; i++) inv_mass[i] = 1.0 / (1.0 - (1.0 - TIP_MASS) * i / (NUM_NODES - 1));
    Node *t = &nodes[NUM_NODES - 1];
    double tx0 = t->x, ty0 = t->y;   /* tip at the start of the frame: crack speed is per frame */
    double g = GRAVITY / (SUBSTEPS * SUBSTEPS);
    for (int st = 1; st <= SUBSTEPS; st++) {
        double hx = pmx + (mx - pmx) * st / SUBSTEPS, hy = pmy + (my - pmy) * st / SUBSTEPS;
        nodes[0] = (Node){ hx, hy, hx, hy };
        for (int i = 1; i < NUM_NODES; i++) {
            Node *n = &nodes[i];
            double vx = n->x - n->px, vy = n->y - n->py, v = sqrt(vx * vx + vy * vy) * SUBSTEPS;
            double k = v / DRAG_VREF; if (k > 1) k = 1;
            double d = pow(DRAG_SLOW + (DRAG_FAST - DRAG_SLOW) * k, 1.0 / SUBSTEPS);
            n->px = n->x; n->py = n->y; n->x += vx * d; n->y += vy * d + g;
        }
        for (int it = 0; it < ITERATIONS; it++) {
            for (int i = 0; i < NUM_NODES - 1; i++) {
                Node *a = &nodes[i], *b = &nodes[i + 1];
                double wa = i ? inv_mass[i] : 0, wb = inv_mass[i + 1], ws = wa + wb;
                double dx = b->x - a->x, dy = b->y - a->y, dd = sqrt(dx * dx + dy * dy); if (dd < 0.001) dd = 0.001;
                double c = (dd - SEG_LEN) / dd;
                a->x += dx * c * wa / ws; a->y += dy * c * wa / ws;
                b->x -= dx * c * wb / ws; b->y -= dy * c * wb / ws;
            }
            nodes[0].x = hx; nodes[0].y = hy;
        }
    }
    pmx = mx; pmy = my;
    double tvx = t->x - tx0, tvy = t->y - ty0, speed = sqrt(tvx * tvx + tvy * tvy);
    double hx = t->x - nodes[0].x, hy = t->y - nodes[0].y, hl = sqrt(hx * hx + hy * hy); if (hl < 1) hl = 1;
    double fwd = (tvx * hx + tvy * hy) / hl;
    /* cracks only count over a Claude Code window (2026-11-30): no sound or flash over the desktop */
    if (speed > CRACK_VEL && fwd > -2 && crack_timer <= 0 && target_at(t->x, t->y)) { crack_timer = CRACK_FRAMES; crack_x = t->x; crack_y = t->y; crack(t->x, t->y); }
    if (crack_timer > 0) crack_timer--;
}

/* ---------------------------------------------------------------- drawing (pixman) */
static pixman_image_t *dst;
static int bb_x0, bb_y0, bb_x1, bb_y1;   /* bounding box of what this frame draws */
static void bb_add(double x, double y, double r) {
    int x0 = (int)floor(x - r) - 2, y0 = (int)floor(y - r) - 2, x1 = (int)ceil(x + r) + 2, y1 = (int)ceil(y + r) + 2;
    if (x0 < bb_x0) bb_x0 = x0;
    if (y0 < bb_y0) bb_y0 = y0;
    if (x1 > bb_x1) bb_x1 = x1;
    if (y1 > bb_y1) bb_y1 = y1;
}
static pixman_image_t *solid(int r, int g, int b, double a) {   /* pixman wants premultiplied 16-bit */
    pixman_color_t c = { (uint16_t)(r * a * 257), (uint16_t)(g * a * 257), (uint16_t)(b * a * 257), (uint16_t)(a * 65535) };
    return pixman_image_create_solid_fill(&c);
}
static void poly(const double *xy, int n, pixman_image_t *src) {   /* convex polygon as a triangle fan */
    if (n < 3) return;
    pixman_triangle_t t[64]; int k = 0;
    for (int i = 1; i + 1 < n && k < 64; i++, k++) {
        t[k].p1.x = pixman_double_to_fixed(xy[0]); t[k].p1.y = pixman_double_to_fixed(xy[1]);
        t[k].p2.x = pixman_double_to_fixed(xy[2 * i]); t[k].p2.y = pixman_double_to_fixed(xy[2 * i + 1]);
        t[k].p3.x = pixman_double_to_fixed(xy[2 * i + 2]); t[k].p3.y = pixman_double_to_fixed(xy[2 * i + 3]);
    }
    pixman_composite_triangles(PIXMAN_OP_OVER, src, dst, PIXMAN_a8, 0, 0, 0, 0, k, t);
    for (int i = 0; i < n; i++) bb_add(xy[2 * i], xy[2 * i + 1], 0);
}
static void circle(double cx, double cy, double r, pixman_image_t *src) {
    double xy[2 * 20]; int n = r > 4 ? 20 : 12;
    for (int i = 0; i < n; i++) { double a = 2 * M_PI * i / n; xy[2 * i] = cx + cos(a) * r; xy[2 * i + 1] = cy + sin(a) * r; }
    poly(xy, n, src);
}
static void line(double ax, double ay, double bx, double by, double w, int round, pixman_image_t *src) {
    double dx = bx - ax, dy = by - ay, l = sqrt(dx * dx + dy * dy); if (l < 0.001) l = 0.001;
    double nx = -dy / l * w / 2, ny = dx / l * w / 2;
    double xy[8] = { ax + nx, ay + ny, bx + nx, by + ny, bx - nx, by - ny, ax - nx, ay - ny };
    poly(xy, 4, src);
    if (round) { circle(ax, ay, w / 2, src); circle(bx, by, w / 2, src); }
}
static double node_r(int i) { double t = (double)i / (NUM_NODES - 1); return 7.5 * (1 - t) + 1.1 * t; }   /* thicker = heavier (was 5.5 .. 0.8) */

static void draw_whip(void) {
    /* rope: outline pass, then fill + highlight (cartoon style) */
    pixman_image_t *outline = solid(20, 8, 0, 0.92);
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < NUM_NODES - 1; i++) {
            Node *a = &nodes[i], *b = &nodes[i + 1];
            double ra = node_r(i), rb = node_r(i + 1);
            double dx = b->x - a->x, dy = b->y - a->y, l = sqrt(dx * dx + dy * dy); if (l < 1) l = 1;
            double nx = -dy / l, ny = dx / l;
            double ora = pass ? ra : ra + 2.6, orb = pass ? rb : rb + 2.6;
            double q[8] = { a->x + nx * ora, a->y + ny * ora, b->x + nx * orb, b->y + ny * orb,
                            b->x - nx * orb, b->y - ny * orb, a->x - nx * ora, a->y - ny * ora };
            if (!pass) { poly(q, 4, outline); circle(b->x, b->y, orb, outline); continue; }
            double t = (double)i / (NUM_NODES - 1);
            pixman_image_t *f = solid((int)(160 - t * 60), (int)(80 - t * 30), (int)(20 - t * 10), 1);
            poly(q, 4, f); circle(b->x, b->y, rb, f); pixman_image_unref(f);
            if (ra > 2) {   /* highlight stripe on one edge */
                pixman_image_t *hl = solid(230, 160, 80, 0.5 * (1 - t));
                line(q[0], q[1], q[2], q[3], ra * 0.4, 0, hl); pixman_image_unref(hl);
            }
        }
    }
    pixman_image_unref(outline);
    /* handle along the first segment, pointing away from the rope */
    double ux = nodes[1].x - nodes[0].x, uy = nodes[1].y - nodes[0].y, ul = sqrt(ux * ux + uy * uy); if (ul < 1) ul = 1;
    ux /= ul; uy /= ul;
    double x = nodes[0].x, y = nodes[0].y, hx = x - ux * 32, hy = y - uy * 32;
    pixman_image_t *c;
    c = solid(20, 8, 0, 0.92); line(hx, hy, x, y, 21, 1, c); pixman_image_unref(c);
    c = solid(0x9a, 0x4e, 0x18, 1); line(hx, hy, x, y, 15, 1, c); pixman_image_unref(c);
    for (int i = 0; i < 4; i++) {
        double t = (i + 1) / 5.0;
        c = i % 2 ? solid(0x8b, 0x4a, 0x18, 1) : solid(0x1a, 0x0a, 0x02, 1);
        circle(hx + ux * 32 * t, hy + uy * 32 * t, 7.5, c); pixman_image_unref(c);
    }
    c = solid(0x1a, 0x0a, 0x02, 1); circle(hx, hy, 6, c); pixman_image_unref(c);
    c = solid(0xc8, 0x7a, 0x30, 1); circle(hx, hy, 3.5, c); pixman_image_unref(c);
    /* crack flash: glow + star rays */
    if (crack_timer > 0) {
        double al = (double)crack_timer / CRACK_FRAMES;
        pixman_point_fixed_t ctr = { pixman_double_to_fixed(crack_x), pixman_double_to_fixed(crack_y) };
        pixman_gradient_stop_t st[2] = { { 0, { 65535 * al, 61680 * al, 46260 * al, 65535 * al } }, { pixman_int_to_fixed(1), { 0, 0, 0, 0 } } };
        pixman_image_t *g = pixman_image_create_radial_gradient(&ctr, &ctr, 0, pixman_int_to_fixed(22), st, 2);
        int gx = (int)crack_x - 23, gy = (int)crack_y - 23;
        pixman_image_composite32(PIXMAN_OP_OVER, g, NULL, dst, gx, gy, 0, 0, gx, gy, 46, 46);
        pixman_image_unref(g); bb_add(crack_x, crack_y, 23);
        double rl = 12 + (CRACK_FRAMES - crack_timer) * 3.5;
        c = solid(255, 210, 50, al * 0.9);
        for (int i = 0; i < 6; i++) { double a = i * M_PI / 3; line(crack_x, crack_y, crack_x + cos(a) * rl, crack_y + sin(a) * rl, 2, 1, c); }
        pixman_image_unref(c);
    }
}

/* ---------------------------------------------------------------- buffers + frames */
static void buf_release(void *d, struct wl_buffer *b) { (void)b; ((Buf *)d)->busy = 0; }
static const struct wl_buffer_listener buf_lis = { buf_release };
static int buf_init(Buf *b) {
    int stride = W * 4; b->size = (size_t)stride * H;
    int fd = memfd_create("claude-whip", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, b->size) < 0) return 0;
    b->data = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (b->data == MAP_FAILED) { close(fd); return 0; }
    memset(b->data, 0, b->size);   /* fully transparent */
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, b->size);
    b->wb = wl_shm_pool_create_buffer(pool, 0, W, H, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool); close(fd);
    wl_buffer_add_listener(b->wb, &buf_lis, b);
    b->img = pixman_image_create_bits(PIXMAN_a8r8g8b8, W, H, b->data, stride);
    b->bx0 = b->by0 = 0; b->bx1 = b->by1 = 0;
    return 1;
}
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static int last_x0, last_y0, last_x1, last_y1;   /* what the previous frame drew (for damage) */
static void frame_done(void *d, struct wl_callback *cb, uint32_t t);
static const struct wl_callback_listener frame_lis = { frame_done };
static void frame_render(void) {
    Buf *b = !bufs[0].busy ? &bufs[0] : !bufs[1].busy ? &bufs[1] : NULL;
    if (!b || !configured) return;
    physics();
    dst = b->img;
    /* clear what this buffer showed last time */
    if (b->bx1 > b->bx0 && b->by1 > b->by0) {
        pixman_color_t z = { 0, 0, 0, 0 };
        pixman_box32_t box = { b->bx0, b->by0, b->bx1, b->by1 };
        pixman_image_fill_boxes(PIXMAN_OP_SRC, dst, &z, 1, &box);
    }
    bb_x0 = bb_y0 = 1 << 30; bb_x1 = bb_y1 = -(1 << 30);
    if (have_mouse) draw_whip();
    int x0 = clampi(bb_x0, 0, W), y0 = clampi(bb_y0, 0, H), x1 = clampi(bb_x1, 0, W), y1 = clampi(bb_y1, 0, H);
    if (x1 <= x0 || y1 <= y0) x0 = y0 = x1 = y1 = 0;
    wl_surface_attach(surf, b->wb, 0, 0);
    if (last_x1 > last_x0) wl_surface_damage_buffer(surf, last_x0, last_y0, last_x1 - last_x0, last_y1 - last_y0);
    if (x1 > x0) wl_surface_damage_buffer(surf, x0, y0, x1 - x0, y1 - y0);
    b->bx0 = x0; b->by0 = y0; b->bx1 = x1; b->by1 = y1;
    last_x0 = x0; last_y0 = y0; last_x1 = x1; last_y1 = y1;
    struct wl_callback *cb = wl_surface_frame(surf); wl_callback_add_listener(cb, &frame_lis, NULL); frame_pending = 1;
    b->busy = 1;
    wl_surface_commit(surf);
}
static void frame_done(void *d, struct wl_callback *cb, uint32_t t) { (void)d; (void)t; wl_callback_destroy(cb); frame_pending = 0; frame_render(); }

/* ---------------------------------------------------------------- sound */
static char wav[512];
static void make_wav(void) {   /* 120 ms noise burst, band-passed around 3.2 kHz, sharp attack, fast decay */
    const char *rt = getenv("XDG_RUNTIME_DIR");
    snapf(wav, sizeof wav, "%s/claude-whip-crack.wav", rt ? rt : "/tmp");
    if (!access(wav, R_OK)) return;
    int sr = 44100, n = sr * 12 / 100; int16_t *s = xmalloc(n * 2);
    double w0 = 2 * M_PI * 3200 / sr, q = 0.8, al = sin(w0) / (2 * q);   /* RBJ band-pass (constant 0 dB peak) */
    double b0 = al, b2 = -al, a0 = 1 + al, a1 = -2 * cos(w0), a2 = 1 - al, x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    srand(42);
    for (int i = 0; i < n; i++) {
        double x = ((double)rand() / RAND_MAX * 2 - 1) * pow(1 - (double)i / n, 4);
        double y = (b0 * x + b2 * x2 - a1 * y1 - a2 * y2) / a0;
        x2 = x1; x1 = x; y2 = y1; y1 = y;
        double t = (double)i / sr, env = t < 0.003 ? t / 0.003 * 0.9 : 0.9 * pow(0.001 / 0.9, (t - 0.003) / 0.097);
        double v = y * env * 3.0; if (v > 1) v = 1; if (v < -1) v = -1;
        s[i] = (int16_t)(v * 32767);
    }
    FILE *f = fopen(wav, "wb"); if (!f) { free(s); return; }
    uint32_t dl = n * 2, rl = 36 + dl, sr32 = sr, br = sr * 2; uint16_t pcm = 1, ch = 1, ba = 2, bits = 16; uint32_t fl = 16;
    fwrite("RIFF", 1, 4, f); fwrite(&rl, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f); fwrite(&fl, 4, 1, f);
    fwrite(&pcm, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&sr32, 4, 1, f); fwrite(&br, 4, 1, f); fwrite(&ba, 2, 1, f); fwrite(&bits, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&dl, 4, 1, f); fwrite(s, 2, n, f); fclose(f); free(s);
}

/* ---------------------------------------------------------------- targets: Claude Code terminals */
struct Win { char addr[64], cls[64], title[64]; int x, y, w, h, ws, hidden; };
static Win wins[128]; static int nwins;
static int visible_ws[16], nvis;
static void wins_cb(void *ctx, char path[][128], int d, const char *v, int s) {
    (void)ctx; (void)s;
    if (d < 2) return;
    int i = atoi(path[0]); if (i < 0 || i >= 128) return;
    if (i >= nwins) { for (int k = nwins; k <= i; k++) memset(&wins[k], 0, sizeof(Win)); nwins = i + 1; }
    Win *w = &wins[i];
    if (d == 2 && !strcmp(path[1], "address")) snapf(w->addr, sizeof w->addr, "%s", v);
    else if (d == 2 && !strcmp(path[1], "class")) snapf(w->cls, sizeof w->cls, "%s", v);
    else if (d == 2 && !strcmp(path[1], "title")) snapf(w->title, sizeof w->title, "%s", v);
    else if (d == 2 && !strcmp(path[1], "hidden")) w->hidden = !strcmp(v, "true");
    else if (d == 3 && !strcmp(path[1], "at")) { if (!strcmp(path[2], "0")) w->x = atoi(v); else w->y = atoi(v); }
    else if (d == 3 && !strcmp(path[1], "size")) { if (!strcmp(path[2], "0")) w->w = atoi(v); else w->h = atoi(v); }
    else if (d == 3 && !strcmp(path[1], "workspace") && !strcmp(path[2], "id")) w->ws = atoi(v);
}
static void mons_cb(void *ctx, char path[][128], int d, const char *v, int s) {
    (void)ctx; (void)s;
    if (d == 3 && !strcmp(path[1], "activeWorkspace") && !strcmp(path[2], "id") && nvis < 16) visible_ws[nvis++] = atoi(v);
}
static void refresh_targets(void) {
    nwins = 0; nvis = 0;
    char *j = hypr("j/monitors"); json_walk(j, mons_cb, NULL); free(j);
    j = hypr("j/clients"); json_walk(j, wins_cb, NULL); free(j);
}
static int claude_title(const char *t) {   /* first character = Claude Code's status symbol */
    const unsigned char *p = (const unsigned char *)t; unsigned cp;
    if (p[0] < 0x80) return 0;
    if ((p[0] & 0xE0) == 0xC0) cp = (p[0] & 0x1F) << 6 | (p[1] & 0x3F);
    else if ((p[0] & 0xF0) == 0xE0) cp = (p[0] & 0x0F) << 12 | (p[1] & 0x3F) << 6 | (p[2] & 0x3F);
    else return 0;
    return cp == 0x2733 || (cp >= 0x25D0 && cp <= 0x25D3) || cp == 0x273B || cp == 0x2736 || cp == 0x2722 ||
           cp == 0x00B7 || cp == 0x2802 || cp == 0x2810 || cp == 0x2812;
}
static Win *target_at(double x, double y) {
    for (int i = 0; i < nwins; i++) {
        Win *w = &wins[i]; int vis = 0;
        for (int k = 0; k < nvis; k++) vis |= visible_ws[k] == w->ws;
        if (!vis || w->hidden || (strcmp(w->cls, "foot") && strcmp(w->cls, "footclient")) || !claude_title(w->title)) continue;
        if (x >= w->x && x < w->x + w->w && y >= w->y && y < w->y + w->h) return w;
    }
    return NULL;
}
static void send_key(const char *addr, const char *mods, const char *key) {
    hyprf("dispatch hl.dsp.send_shortcut({ mods = '%s', key = '%s', window = 'address:%s' })", mods, key, addr);
}
static void type_message(const char *addr) {   /* in a child: Esc (interrupt), the message, Enter */
    /* pick the message here, before forking: a child's rand() never advances the parent's state, so picking it in
     * the child gave the same "random" message every time (bug fixed 2026-11-30) */
    static int last = -1; int n = (int)(sizeof MESSAGES / sizeof *MESSAGES), i;
    do i = rand() % n; while (i == last && n > 1);
    last = i;
    const char *msg = MESSAGES[i];
    pid_t p = fork(); if (p) return;
    send_key(addr, "", "Escape");
    for (const char *c = msg; *c; c++) {
        char k[2] = { (char)tolower((unsigned char)*c), 0 };
        if (isalnum((unsigned char)*c)) send_key(addr, isupper((unsigned char)*c) ? "SHIFT" : "", k);
        else switch (*c) {
            case ' ': send_key(addr, "", "space"); break;   case '!': send_key(addr, "SHIFT", "1"); break;
            case '?': send_key(addr, "SHIFT", "slash"); break; case '\'': send_key(addr, "", "apostrophe"); break;
            case ',': send_key(addr, "", "comma"); break;    case '.': send_key(addr, "", "period"); break;
            case ':': send_key(addr, "SHIFT", "semicolon"); break; case '%': send_key(addr, "SHIFT", "5"); break;
            case '-': send_key(addr, "", "minus"); break;
        }
    }
    send_key(addr, "", "Return");
    _exit(0);
}
static long long last_typed;
static void crack(double x, double y) {
    pid_t p = fork();   /* sound */
    if (p == 0) { int dn = open("/dev/null", O_RDWR); dup2(dn, 1); dup2(dn, 2); execlp("pw-play", "pw-play", wav, (char *)NULL); execlp("aplay", "aplay", "-q", wav, (char *)NULL); _exit(0); }
    Win *w = target_at(x, y);
    if (w && now_ms() - last_typed >= TYPE_GAP_MS) { last_typed = now_ms(); type_message(w->addr); }
}

/* ---------------------------------------------------------------- input */
static void p_enter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)s;
    wl_pointer_set_cursor(p, serial, NULL, 0, 0);   /* the whip is the cursor */
    mx = wl_fixed_to_double(x); my = wl_fixed_to_double(y);
    if (!have_mouse) { have_mouse = 1; pmx = mx; pmy = my; init_nodes(); }
    if (!frame_pending) frame_render();
}
static void p_leave(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) { (void)d; (void)p; (void)serial; (void)s; }
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)p; (void)t; mx = wl_fixed_to_double(x); my = wl_fixed_to_double(y);
}
static void p_button(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t b, uint32_t st) { (void)d; (void)p; (void)s; (void)t; (void)b; (void)st; }
static void p_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) { (void)d; (void)p; (void)t; (void)a; (void)v; }
static void p_frame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void p_axis_source(void *d, struct wl_pointer *p, uint32_t s) { (void)d; (void)p; (void)s; }
static void p_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d; (void)p; (void)t; (void)a; }
static void p_axis_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t v) { (void)d; (void)p; (void)a; (void)v; }
static const struct wl_pointer_listener ptr_lis = { p_enter, p_leave, p_motion, p_button, p_axis, p_frame, p_axis_source, p_axis_stop, p_axis_discrete, NULL, NULL };

static void k_keymap(void *d, struct wl_keyboard *k, uint32_t f, int fd, uint32_t s) { (void)d; (void)k; (void)f; (void)s; close(fd); }
static void k_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *a) { (void)d; (void)k; (void)s; (void)sf; (void)a; }
static void k_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf) { (void)d; (void)k; (void)s; (void)sf; }
static void k_key(void *d, struct wl_keyboard *k, uint32_t s, uint32_t t, uint32_t key, uint32_t st) {
    (void)d; (void)k; (void)s; (void)t;
    if (st == WL_KEYBOARD_KEY_STATE_PRESSED && (key == 1 /* Esc */ || key == 15 /* Tab */)) running = 0;
}
static void k_mods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t a, uint32_t b, uint32_t c, uint32_t g) { (void)d; (void)k; (void)s; (void)a; (void)b; (void)c; (void)g; }
static void k_repeat(void *d, struct wl_keyboard *k, int32_t r, int32_t dl) { (void)d; (void)k; (void)r; (void)dl; }
static const struct wl_keyboard_listener kbd_lis = { k_keymap, k_enter, k_leave, k_key, k_mods, k_repeat };

static void seat_caps(void *d, struct wl_seat *s, uint32_t caps) {
    (void)d;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !ptr) { ptr = wl_seat_get_pointer(s); wl_pointer_add_listener(ptr, &ptr_lis, NULL); }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !kbd) { kbd = wl_seat_get_keyboard(s); wl_keyboard_add_listener(kbd, &kbd_lis, NULL); }
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }
static const struct wl_seat_listener seat_lis = { seat_caps, seat_name };
static void reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
    (void)d;
    if (!strcmp(iface, wl_compositor_interface.name)) comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
    else if (!strcmp(iface, wl_shm_interface.name)) shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name)) lshell = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, ver < 4 ? ver : 4);
    else if (!strcmp(iface, wl_seat_interface.name) && !seat) { seat = wl_registry_bind(r, name, &wl_seat_interface, ver < 5 ? ver : 5); wl_seat_add_listener(seat, &seat_lis, NULL); }
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }
static const struct wl_registry_listener reg_lis = { reg_global, reg_remove };
static void ls_configure(void *d, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h) {
    (void)d;
    zwlr_layer_surface_v1_ack_configure(l, serial);
    if (!configured || (int)w != W || (int)h != H) {
        W = w; H = h;
        for (int i = 0; i < 2; i++) { if (bufs[i].wb) { pixman_image_unref(bufs[i].img); wl_buffer_destroy(bufs[i].wb); munmap(bufs[i].data, bufs[i].size); } memset(&bufs[i], 0, sizeof(Buf)); if (!buf_init(&bufs[i])) running = 0; }
    }
    configured = 1;
    if (!frame_pending) frame_render();
}
static void ls_closed(void *d, struct zwlr_layer_surface_v1 *l) { (void)d; (void)l; running = 0; }
static const struct zwlr_layer_surface_v1_listener ls_lis = { ls_configure, ls_closed };

int main(void) {
    signal(SIGCHLD, SIG_IGN);   /* sound + typing children reap themselves */
    srand((unsigned)now_ms());
    make_wav();
    dpy = wl_display_connect(NULL);
    if (!dpy) { fputs("claude-whip: no Wayland display\n", stderr); return 1; }
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &reg_lis, NULL);
    wl_display_roundtrip(dpy);
    if (!comp || !shm || !lshell) { fputs("claude-whip: needs wlr-layer-shell\n", stderr); return 1; }
    surf = wl_compositor_create_surface(comp);
    ls = zwlr_layer_shell_v1_get_layer_surface(lshell, surf, NULL, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "claude-whip");
    zwlr_layer_surface_v1_add_listener(ls, &ls_lis, NULL);
    zwlr_layer_surface_v1_set_anchor(ls, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                         ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(ls, -1);
    zwlr_layer_surface_v1_set_keyboard_interactivity(ls, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
    wl_surface_commit(surf);
    refresh_targets();
    long long next_refresh = now_ms() + 1000;
    while (running) {
        while (wl_display_prepare_read(dpy) != 0) wl_display_dispatch_pending(dpy);
        wl_display_flush(dpy);
        int to = (int)(next_refresh - now_ms()); if (to < 0) to = 0;
        struct pollfd pf = { wl_display_get_fd(dpy), POLLIN, 0 };
        if (poll(&pf, 1, to) > 0) wl_display_read_events(dpy); else wl_display_cancel_read(dpy);
        wl_display_dispatch_pending(dpy);
        if (now_ms() >= next_refresh) { refresh_targets(); next_refresh = now_ms() + 1000; }
        if (!frame_pending && configured) frame_render();   /* a buffer came free after both were busy */
    }
    zwlr_layer_surface_v1_destroy(ls); wl_surface_destroy(surf); wl_display_roundtrip(dpy); wl_display_disconnect(dpy);
    return 0;
}
