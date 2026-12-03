/* dsh: fast Hyprland helper for ds (2026-11-29). Replaces the python3 + hyprctl calls in ds and ds-popup-watch.
 *   dsh popup SIZE CMD...   open CMD in a black & white foot popup under the click (env POPUP_NAME, POPUP_GAP, DS_CURSOR)
 *   dsh watch TITLE         close that popup when another window gets focus (what ds-popup-watch did)
 *   dsh slideup TITLE       slide that popup up behind the bar (its close animation; the TUIs call it as they quit)
 *   dsh cursor              print "x,y"
 *   dsh activeclass         print the focused window's class */
#include "lt.h"
#include <sys/file.h>

typedef struct { char addr[64], cls[128], title[512]; int ws; } Client;
typedef struct { Client c[256]; int n; } Clients;
static void clients_cb(void *ctx, char path[][128], int d, const char *v, int s) {
    Clients *cs = ctx; (void)s;
    if (d == 3 && !strcmp(path[1], "workspace") && !strcmp(path[2], "id")) {   /* which desktop it's on (2026-12-03) */
        int i = atoi(path[0]); if (i >= 0 && i < cs->n) cs->c[i].ws = atoi(v);
        return; }
    if (d != 2) return;
    int i = atoi(path[0]); if (i < 0 || i >= 256) return;
    if (i >= cs->n) { for (int k = cs->n; k <= i; k++) memset(&cs->c[k], 0, sizeof(Client)); cs->n = i + 1; }
    if (!strcmp(path[1], "address")) snapf(cs->c[i].addr, 64, "%s", v);
    else if (!strcmp(path[1], "class")) snapf(cs->c[i].cls, 128, "%s", v);
    else if (!strcmp(path[1], "title")) snapf(cs->c[i].title, 512, "%s", v);
}
static void get_clients(Clients *cs) { cs->n = 0; char *j = hypr("j/clients"); json_walk(j, clients_cb, cs); free(j); }
static int active_ws(void) { char *r = hypr("j/activeworkspace"), *p = strstr(r, "\"id\":"); int id = p ? atoi(p + 5) : 0; free(r); return id; }
static int popups_open(void) {
    static Clients cs; get_clients(&cs);
    for (int i = 0; i < cs.n; i++) if (!strcmp(cs.c[i].cls, "ds-popup")) return 1;
    return 0;
}

static void cursorpos(int *x, int *y) {
    const char *e = getenv("DS_CURSOR");
    *x = *y = -1;
    if (e && *e) { sscanf(e, "%d,%d", x, y); return; }
    char *r = hypr("cursorpos"); sscanf(r, "%d, %d", x, y); free(r);
}

typedef struct { int x, y, w, h, focused, got; } Mon;
typedef struct { Mon m[16]; int n; } Mons;
static void mons_cb(void *ctx, char path[][128], int d, const char *v, int s) {
    Mons *ms = ctx; (void)s;
    if (d != 2) return;
    int i = atoi(path[0]); if (i < 0 || i >= 16) return;
    if (i >= ms->n) ms->n = i + 1;
    Mon *m = &ms->m[i];
    if (!strcmp(path[1], "x")) m->x = atoi(v);
    else if (!strcmp(path[1], "y")) m->y = atoi(v);
    else if (!strcmp(path[1], "width")) m->w = atoi(v);
    else if (!strcmp(path[1], "height")) m->h = atoi(v);
    else if (!strcmp(path[1], "focused")) m->focused = !strcmp(v, "true");
}
/* tallest waybar layer (from j/layers: each layer object lists "h" before "namespace") */
/* which edge the bar is on (2026-12-03): "barPos" in ~/.config/lite/prefs.json, 0 top, 1 bottom, 2 left, 3 right */
static int bar_pos(void) {
    char p[1100]; snapf(p, sizeof p, "%s/.config/lite/prefs.json", getenv("HOME") ? getenv("HOME") : "");
    char *t = slurp(p), *o; int v = 0;
    if (t && (o = strstr(t, "\"barPos\":"))) { v = atoi(o + 9); if (v < 0 || v > 3) v = 0; }
    free(t); return v;
}
static int bar_height(void) {   /* the bar's thickness (0 while it's hidden) */
    char *j = hypr("j/layers"); int best = 0, lastw = 0, lasth = 0;
    for (char *p = j; *p; p++) {
        if (*p != '"') continue;
        if (starts(p, "\"w\":")) lastw = atoi(p + 4);
        else if (starts(p, "\"h\":")) lasth = atoi(p + 4);
        else if (starts(p, "\"namespace\": \"waybar\"")) { int th = lastw < lasth ? lastw : lasth; if (th > best) best = th; }
    }
    free(j);
    return best;
}

/* close a popup by sliding it back up behind the bar (the reverse of its "slide top" open), then closing it
 * (2026-11-30). Hyprland's own close animation doesn't play for these windows, so we move it off-screen first. */
#define SLIDE_MS 230
/* close time (2026-12-03): "popupCloseMs" in ~/.config/lite/prefs.json (System Preferences › Menu Bar › Popup close
 * duration); `dsh close MS [linear]` overrides it (litebar, closing popups as part of its own close) */
static int slide_ms = -1, slide_lin;
static int popup_close_ms(void) {
    if (slide_ms >= 0) return slide_ms;
    char p[1100]; snapf(p, sizeof p, "%s/.config/lite/prefs.json", getenv("HOME") ? getenv("HOME") : "");
    char *t = slurp(p), *o; int ms = SLIDE_MS;
    if (t && (o = strstr(t, "\"popupCloseMs\":"))) { ms = atoi(o + 15); if (ms < 0) ms = 0; if (ms > 3000) ms = 3000; }
    free(t); return slide_ms = ms;
}
/* Hyprland moves the window with its own windowsMove animation (it inherits the global 800 ms), so the popup only got
 * part of the way up before we closed it. While popups slide up, windowsMove is set to our time; the last close running
 * puts the old values back (count + saved values in $XDG_RUNTIME_DIR/dsh-moveanim, under flock). */
typedef struct { char name[64], bez[64]; double speed; int over, en; } Anim;
typedef struct { Anim a[128]; int n; } Anims;
static void anims_cb(void *ctx, char path[][128], int d, const char *v, int s) {
    Anims *as = ctx; (void)s;
    if (d != 3 || strcmp(path[0], "0")) return;
    int i = atoi(path[1]); if (i < 0 || i >= 128) return;
    if (i >= as->n) { for (int k = as->n; k <= i; k++) memset(&as->a[k], 0, sizeof(Anim)); as->n = i + 1; }
    Anim *a = &as->a[i];
    if (!strcmp(path[2], "name")) snapf(a->name, 64, "%s", v);
    else if (!strcmp(path[2], "bezier")) snapf(a->bez, 64, "%s", v);
    else if (!strcmp(path[2], "speed")) a->speed = atof(v);
    else if (!strcmp(path[2], "overridden")) a->over = !strcmp(v, "true");
    else if (!strcmp(path[2], "enabled")) a->en = !strcmp(v, "true");
}
/* the same trick for any leaf (windowsMove for closing, windowsIn for opening, 2026-12-03): one state file per leaf */
static int anim_lock(const char *leaf, char *path, size_t n) {
    const char *rt = getenv("XDG_RUNTIME_DIR"); snapf(path, n, "%s/dsh-anim-%s", rt && *rt ? rt : "/tmp", leaf);
    char lk[1200]; snapf(lk, sizeof lk, "%s.lock", path);
    int fd = open(lk, O_RDWR | O_CREAT, 0600); if (fd >= 0) flock(fd, LOCK_EX);
    return fd;
}
static void anim_set(const char *leaf, int ms, int lin) {
    char path[1100]; int fd = anim_lock(leaf, path, sizeof path);
    char *st = slurp(path); int cnt = 0; if (st) cnt = atoi(st);
    if (cnt <= 0) {   /* first one: remember what the leaf does now (its own values or what it inherits) */
        static Anims as; as.n = 0; char *j = hypr("j/animations"); json_walk(j, anims_cb, &as); free(j);
        const char *chain[] = { leaf, strncmp(leaf, "fade", 4) ? "windows" : "fade", "global" }; Anim *e = NULL;
        for (int c = 0; c < 3 && !e; c++) for (int i = 0; i < as.n; i++) if (!strcmp(as.a[i].name, chain[c]) && as.a[i].over) { e = &as.a[i]; break; }
        char o[256]; snapf(o, sizeof o, "1 %s %.2f %s\n", e && e->en ? "true" : "false", e ? e->speed : 8.0, e && *e->bez ? e->bez : "default");
        spit(path, o);
    } else {
        char o[256]; const char *sp = strchr(st, ' '); snapf(o, sizeof o, "%d%s", cnt + 1, sp ? sp : "\n"); spit(path, o);
    }
    free(st);
    if (ms <= 0) hyprf("eval hl.animation({ leaf = \"%s\", enabled = false })", leaf);   /* 0 ms: no animation */
    else hyprf("eval hl.animation({ leaf = \"%s\", enabled = true, speed = %.2f, bezier = \"%s\" })", leaf, ms / 100.0, lin ? "linear" : "default");
    if (fd >= 0) close(fd);
}
static void anim_restore(const char *leaf) {
    char path[1100]; int fd = anim_lock(leaf, path, sizeof path);
    char *st = slurp(path); int cnt = 0; char en[16] = "true", bez[64] = "default"; double sp = 8;
    if (st) sscanf(st, "%d %15s %lf %63s", &cnt, en, &sp, bez);
    if (cnt <= 1) {
        if (st) hyprf("eval hl.animation({ leaf = \"%s\", enabled = %s, speed = %.2f, bezier = \"%s\" })", leaf, en, sp, bez);
        unlink(path);
    } else { char o[256]; const char *r = strchr(st, ' '); snapf(o, sizeof o, "%d%s", cnt - 1, r ? r : "\n"); spit(path, o); }
    free(st);
    if (fd >= 0) close(fd);
}
static void moveanim_set(int ms) { anim_set("windowsMove", ms, slide_lin); }
static void moveanim_restore(void) { anim_restore("windowsMove"); }
/* open time: "popupOpenMs" in prefs.json (Menu Bar › Popup open duration), default 230 */
static int popup_open_ms(void) {
    char p[1100]; snapf(p, sizeof p, "%s/.config/lite/prefs.json", getenv("HOME") ? getenv("HOME") : "");
    char *t = slurp(p), *o; int ms = SLIDE_MS;
    if (t && (o = strstr(t, "\"popupOpenMs\":"))) { ms = atoi(o + 14); if (ms < 0) ms = 0; if (ms > 3000) ms = 3000; }
    free(t); return ms;
}
static int slide_up(const char *addr) {   /* returns 1 if the window was found and moved */
    static Clients cs; get_clients(&cs);
    for (int i = 0; i < cs.n; i++) if (!strcmp(cs.c[i].addr, addr)) {
        char *j = hypr("j/clients"), *p = strstr(j, addr), *at, *sz; int x = 0, y = 0, w = 0, h = 0;
        if (p && (at = strstr(p, "\"at\":")) && (sz = strstr(p, "\"size\":"))) {
            sscanf(at + 5, " [ %d , %d", &x, &y); sscanf(sz + 7, " [ %d , %d", &w, &h);
            free(j);
            int pos = bar_pos(), nx = x, ny = -h - 2;   /* back behind the bar, whichever edge it's on (2026-12-03) */
            if (pos) {
                char *mj = hypr("j/monitors"); int mw = 1920, mh = 1080; char *q;
                if ((q = strstr(mj, "\"width\":"))) mw = atoi(q + 8);
                if ((q = strstr(mj, "\"height\":"))) mh = atoi(q + 9);
                free(mj);
                if (pos == 1) ny = mh + 2; else if (pos == 2) { nx = -w - 2; ny = y; } else { nx = mw + 2; ny = y; }
            }
            hyprf("dispatch hl.dsp.window.move({ x = %d, y = %d, window = \"address:%s\" })", nx, ny, addr);
            return 1;
        }
        free(j); return 0;
    }
    return 0;
}
/* slide up in exactly the close time, then close (0 ms: close at once) */
static void slide_close(const char *addr, int and_close) {
    int ms = popup_close_ms();
    if (ms > 0) { moveanim_set(ms); if (slide_up(addr)) sleep_ms(ms); moveanim_restore(); }
    if (and_close) hyprf("dispatch hl.dsp.window.close({ window = \"address:%s\" })", addr);
}
static void close_popup(const char *addr, int wait) {
    if (!wait) {   /* detached, so a new popup can open meanwhile */
        pid_t pid = fork();
        if (pid == 0) { setsid(); if (fork() == 0) { close_popup(addr, 1); _exit(0); } _exit(0); }
        if (pid > 0) waitpid(pid, NULL, 0);
        return;
    }
    slide_close(addr, 1);
}
/* dsh slideup TITLE: our TUIs call this when they quit by themselves (lt.h), before the window goes */
static int cmd_slideup(const char *title) {
    static Clients cs; get_clients(&cs);
    for (int i = 0; i < cs.n; i++)
        if (!strcmp(cs.c[i].cls, "ds-popup") && !strcmp(cs.c[i].title, title)) { slide_close(cs.c[i].addr, 0); return 0; }
    return 0;
}

static int cmd_popup(int argc, char **argv) {
    if (argc < 2) return 2;
    const char *size = argv[0];
    char name[256]; const char *pn = getenv("POPUP_NAME");
    snapf(name, sizeof name, "ds:%s", pn && *pn ? pn : argv[1]);
    /* only one popup at a time: clicking the same icon again closes it, another icon replaces it */
    static Clients cs; get_clients(&cs);
    int same = 0, any = 0;
    for (int i = 0; i < cs.n; i++) if (!strcmp(cs.c[i].cls, "ds-popup")) {
        any = 1;
        close_popup(cs.c[i].addr, 0);
        if (!strcmp(cs.c[i].title, name)) same = 1;
    }
    if (any && same) return 0;
    int cols = 80, rows = 24; sscanf(size, "%dx%d", &cols, &rows);
    int pw = cols * 9, ph = rows * 20;   /* cell = 9x20 px (JetBrains Mono 11 in foot) */
    int cx, cy; cursorpos(&cx, &cy);
    static Mons ms; ms.n = 0; memset(ms.m, 0, sizeof ms.m);
    char *mj = hypr("j/monitors"); json_walk(mj, mons_cb, &ms); free(mj);
    Mon m = { 0, 0, 1920, 1080, 1, 1 };
    for (int i = 0; i < ms.n; i++) if (ms.m[i].focused) { m = ms.m[i]; break; }
    int bar = bar_height(), x, y, pos = bar_pos(), g = 0;
    const char *gap = getenv("POPUP_GAP"); if (gap) g = atoi(gap);
    /* next to the click, flush with the bar on whichever edge it is (2026-12-03); from the keyboard: centred */
    if (cx >= 0 && pos == 0 && cy <= m.y + bar) { x = cx - pw / 2; y = m.y + bar + g; }
    else if (cx >= 0 && pos == 1 && bar && cy >= m.y + m.h - bar) { x = cx - pw / 2; y = m.y + m.h - bar - ph - g; }
    else if (cx >= 0 && pos == 2 && bar && cx <= m.x + bar) { x = m.x + bar + g; y = cy - ph / 2; }
    else if (cx >= 0 && pos == 3 && bar && cx >= m.x + m.w - bar) { x = m.x + m.w - bar - pw - g; y = cy - ph / 2; }
    else { x = m.x + (m.w - pw) / 2; y = m.y + (m.h - ph) / 2; }
    if (x < m.x) x = m.x;
    if (x + pw > m.x + m.w) x = m.x + m.w - pw;
    if (y < m.y) y = m.y;
    if (y + ph > m.y + m.h) y = m.y + m.h - ph;
    /* slide in from the bar's side (the rule in hyprland.lua says "slide top"; Run keeps its pop-in) */
    static const char *const dir[4] = { "top", "bottom", "left", "right" };
    hyprf("eval hl.window_rule({ name = \"lite-popup\", match = { class = \"^ds-popup$\" }, float = true, animation = \"slide %s\" })", dir[pos]);
    free(hypr("eval hl.window_rule({ name = \"run-popup\", match = { class = \"^ds-popup$\", title = \"^ds:run-tui$\" }, animation = \"popin 85%\" })"));
    hyprf("eval hl.window_rule({ name = \"ds-popup-pos\", match = { class = \"^ds-popup$\" }, float = true, move = \"%d %d\" })", x, y);
    /* watcher: closes the popup when you click another window */
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        if (fork() == 0) {
            int dn = open("/dev/null", O_RDWR); dup2(dn, 0); dup2(dn, 1); dup2(dn, 2);
            char self[4096]; ssize_t k = readlink("/proc/self/exe", self, sizeof self - 1);
            if (k > 0) { self[k] = 0; execl(self, "dsh", "watch", name, (char *)NULL); }
            _exit(1);
        }
        _exit(0);
    }
    if (pid > 0) waitpid(pid, NULL, 0);
    /* open time (2026-12-03): Hyprland slides it in with windowsIn (inherits the global 800 ms); set it to our time
     * until the popup has opened and finished, then put it back. 0 ms: no slide at all. */
    int oms = popup_open_ms();
    anim_set("windowsIn", oms, 0); anim_set("fadeIn", oms, 0);
    if ((pid = fork()) == 0) {
        setsid();
        if (fork() == 0) {
            for (int k = 0; k < 150; k++) {   /* wait (at most 3 s) for the popup to appear */
                static Clients c2; get_clients(&c2); int found = 0;
                for (int i = 0; i < c2.n; i++) if (!strcmp(c2.c[i].cls, "ds-popup") && !strcmp(c2.c[i].title, name)) found = 1;
                if (found) break;
                sleep_ms(20);
            }
            sleep_ms(oms + 50);
            anim_restore("windowsIn"); anim_restore("fadeIn");
            _exit(0);
        }
        _exit(0);
    }
    if (pid > 0) waitpid(pid, NULL, 0);
    /* foot server if it is up (instant), plain foot otherwise */
    char sock[512]; const char *rt = getenv("XDG_RUNTIME_DIR");
    snapf(sock, sizeof sock, "%s/foot.sock", rt ? rt : "/tmp");
    int ok = 0; { int fd = unix_connect(sock); if (fd >= 0) { ok = 1; close(fd); } }
    char *av[256]; int n = 0;
    av[n++] = ok ? "footclient" : "foot";
    av[n++] = "-a"; av[n++] = "ds-popup"; av[n++] = "-T"; av[n++] = name;
    av[n++] = "-o"; av[n++] = "locked-title=yes"; av[n++] = "-W"; av[n++] = (char *)size;
    av[n++] = "-o"; av[n++] = "pad=0x0";
    /* our own popups unroll downwards (see "popup reveal" in lt.h): transparent foot + LT_REVEAL for the program */
    static const char *lt[] = { "menu-tui", "cal-tui", "wifi-tui", "bt-tui", "sound-tui", "run-tui", "system-prefs", "notif-tui", NULL };
    const char *base = strrchr(argv[1], '/') ? strrchr(argv[1], '/') + 1 : argv[1];
    int reveal = 0; for (int i = 0; lt[i]; i++) reveal |= !strcmp(base, lt[i]);
    char rv[64]; snapf(rv, sizeof rv, "LT_REVEAL=%s", size);
    (void)reveal; (void)rv;   /* reveal turned off 2026-11-29 (cut popups off); slide animation is back */
    if (reveal) { setenv("LT_POPUP", name, 1); av[n++] = "-E"; }   /* slide up when it quits (lt.h); -E: footclient's env */
    for (int i = 1; i < argc && n < 250; i++) av[n++] = argv[i];
    av[n] = NULL;
    execvp(av[0], av);
    if (ok) { av[0] = "foot"; execvp("foot", av); }
    return 127;
}

/* ---- watch: while a popup is open only clicks move focus (follow_mouse 0); restore when none is left */
static char savef[512];
static int getopt_int(const char *name) {
    char req[256]; snapf(req, sizeof req, "j/getoption %s", name);
    char *r = hypr(req), *p = strstr(r, "\"int\":"); int v = p ? atoi(p + 6) : 1; free(r); return v;
}
static void follow(int on) {
    if (!on) {
        if (access(savef, F_OK)) {   /* remember the user's values once (popups can replace each other) */
            char b[128]; snapf(b, sizeof b, "{\"fm\": %d, \"fs\": %d}\n", getopt_int("input:follow_mouse"), getopt_int("input:float_switch_override_focus"));
            spit(savef, b);
        }
        free(hypr("eval hl.config({ input = { follow_mouse = 0, float_switch_override_focus = 0 } })"));
    } else {
        int fm = 1, fs = 1; char *t = slurp(savef);
        if (t) { char *p = strstr(t, "\"fm\":"); if (p) fm = atoi(p + 5); p = strstr(t, "\"fs\":"); if (p) fs = atoi(p + 5); free(t); }
        hyprf("eval hl.config({ input = { follow_mouse = %d, float_switch_override_focus = %d } })", fm, fs);
        unlink(savef);
    }
}
static const char *short_addr(const char *a) { return starts(a, "0x") ? a + 2 : a; }
static char my_addr[64];
static const char *my_title;
static void finish(int close_it) {
    if (close_it) close_popup(my_addr, 1);
    sleep_ms(100);
    for (int t = 0; t < 8 && popups_open(); t++) sleep_ms(100);   /* a rolling-up popup takes ~0.2 s to go */
    if (!popups_open()) follow(1);
    exit(0);
}
static int cmd_watch(const char *title) {
    my_title = title;
    const char *rt = getenv("XDG_RUNTIME_DIR");
    snapf(savef, sizeof savef, "%s/ds-popup-focus.json", rt ? rt : "/tmp");
    int ev = unix_connect(hypr_sock(".socket2.sock"));   /* connect first so no event is missed */
    if (ev < 0) return 1;
    static Clients cs;
    for (int t = 0; t < 150 && !my_addr[0]; t++) {   /* wait up to 3 s for our window */
        get_clients(&cs);
        for (int i = 0; i < cs.n; i++)
            if (!strcmp(cs.c[i].cls, "ds-popup") && !strcmp(cs.c[i].title, title)) snapf(my_addr, sizeof my_addr, "%s", cs.c[i].addr);
        if (!my_addr[0]) sleep_ms(20);
    }
    if (!my_addr[0]) return 0;
    /* desktop switches (2026-12-03): the popup stays open on its own desktop. A window getting focus on another desktop
     * is the switch, not a click elsewhere, so it doesn't close the popup; while we're away, hover focus is back to
     * normal (follow_mouse restored) and turned off again on return */
    int my_ws = 0, away = 0;
    for (int i = 0; i < cs.n; i++) if (!strcmp(cs.c[i].addr, my_addr)) my_ws = cs.c[i].ws;
    follow(0);   /* no focus dispatch: Hyprland would warp the pointer to the popup's centre */
    const char *me = short_addr(my_addr);
    Str buf = {0}; char rb[8192];
    for (;;) {
        ssize_t n = read(ev, rb, sizeof rb);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) finish(0);
        sadd(&buf, rb, n);
        char *line = buf.s, *nl;
        while ((nl = strchr(line, '\n'))) {
            *nl = 0;
            char *arg = strstr(line, ">>");
            if (arg) {
                *arg = 0; arg += 2;
                if (!strcmp(line, "closewindow") && !strcmp(short_addr(arg), me)) finish(0);
                if (!strcmp(line, "workspacev2") && my_ws > 0) {
                    int id = atoi(arg);
                    if (id != my_ws && !away) { away = 1; follow(1); }
                    else if (id == my_ws && away) { away = 0; follow(0); }
                }
                if (!strcmp(line, "activewindowv2") && *arg && strcmp(short_addr(arg), me)) {
                    /* a colour picker opened from System Preferences (lite-theme pick) doesn't close the popup */
                    static Clients cs2; get_clients(&cs2); int keep = 0;
                    for (int i = 0; i < cs2.n; i++)
                        if (!strcmp(short_addr(cs2.c[i].addr), short_addr(arg)) && (strcasestr(cs2.c[i].cls, "zenity") || (my_ws > 0 && cs2.c[i].ws != my_ws))) keep = 1;
                    if (!keep && !(my_ws > 0 && active_ws() != my_ws)) finish(1);
                }
            }
            line = nl + 1;
        }
        size_t rest = buf.s + buf.n - line; memmove(buf.s, line, rest); buf.n = rest; buf.s[rest] = 0;
    }
}

/* dsh close: close every bar popup (litebar calls this for clicks on the desktop or the bar, 2026-11-30) */
/* 2026-12-03: only the popups on the desktop you're on (popups left on another desktop stay open there);
 * `ws N` = the ones on desktop N, `all` = every one */
static int close_ws = -1;   /* -1 = current desktop, 0 = all */
static int cmd_close(void) {
    static Clients cs; get_clients(&cs);
    int ws = close_ws < 0 ? active_ws() : close_ws;
    for (int i = 0; i < cs.n; i++) if (!strcmp(cs.c[i].cls, "ds-popup") && (!ws || cs.c[i].ws == ws)) close_popup(cs.c[i].addr, 0);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) { fputs("usage: dsh popup SIZE CMD... | watch TITLE | close | cursor | activeclass\n", stderr); return 2; }
    if (!strcmp(argv[1], "popup")) return cmd_popup(argc - 2, argv + 2);
    if (!strcmp(argv[1], "watch") && argc > 2) return cmd_watch(argv[2]);
    if (!strcmp(argv[1], "close")) {   /* dsh close [MS] [linear] [all | ws N] */
        for (int i = 2; i < argc; i++) {
            if (!strcmp(argv[i], "linear")) slide_lin = 1;
            else if (!strcmp(argv[i], "all")) close_ws = 0;
            else if (!strcmp(argv[i], "ws") && i + 1 < argc) close_ws = atoi(argv[++i]);
            else if (isdigit((unsigned char)argv[i][0])) slide_ms = atoi(argv[i]);
        }
        return cmd_close(); }
    if (!strcmp(argv[1], "slideup") && argc > 2) return cmd_slideup(argv[2]);
    if (!strcmp(argv[1], "cursor")) { int x, y; unsetenv("DS_CURSOR"); cursorpos(&x, &y); printf("%d,%d\n", x, y); return 0; }
    if (!strcmp(argv[1], "activeclass")) {
        char *r = hypr("j/activewindow"), *p = strstr(r, "\"class\": \"");
        if (p) { p += 10; char *e = strchr(p, '"'); if (e) *e = 0; puts(p); } else puts("");
        free(r); return 0;
    }
    return 2;
}
