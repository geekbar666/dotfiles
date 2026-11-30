/* lt.h: shared bits for the lite desktop's C tools (2026-11-29).
 * Terminal UI (raw ANSI, no curses), running commands, async jobs, a tiny JSON walker, Hyprland IPC.
 * Header-only: each tool is one .c file that includes this. */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------ small helpers */
static void *xmalloc(size_t n) { void *p = malloc(n ? n : 1); if (!p) _exit(111); return p; }
static void *xrealloc(void *p, size_t n) { p = realloc(p, n ? n : 1); if (!p) _exit(111); return p; }
static char *xstrdup(const char *s) { size_t n = strlen(s) + 1; char *p = xmalloc(n); memcpy(p, s, n); return p; }
static long long now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000LL + t.tv_nsec / 1000000; }
static void sleep_ms(int ms) { struct timespec t = { ms / 1000, (ms % 1000) * 1000000L }; while (nanosleep(&t, &t) && errno == EINTR); }
static int starts(const char *s, const char *p) { return strncmp(s, p, strlen(p)) == 0; }
static int ends(const char *s, const char *p) { size_t a = strlen(s), b = strlen(p); return a >= b && !strcmp(s + a - b, p); }
static char *trim(char *s) {   /* in place, returns start */
    while (*s && isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}
static void snapf(char *dst, size_t n, const char *fmt, ...) { va_list a; va_start(a, fmt); vsnprintf(dst, n, fmt, a); va_end(a); }

/* growable string */
typedef struct { char *s; size_t n, cap; } Str;
static void sadd(Str *b, const char *p, size_t n) {
    if (b->n + n + 1 > b->cap) { b->cap = (b->n + n + 1) * 2; b->s = xrealloc(b->s, b->cap); }
    memcpy(b->s + b->n, p, n); b->n += n; b->s[b->n] = 0;
}
static void sputs(Str *b, const char *p) { sadd(b, p, strlen(p)); }
static void sprintf_(Str *b, const char *fmt, ...) {
    char tmp[4096]; va_list a; va_start(a, fmt); int n = vsnprintf(tmp, sizeof tmp, fmt, a); va_end(a);
    if (n > 0) sadd(b, tmp, n < (int)sizeof tmp ? (size_t)n : sizeof tmp - 1);
}
static char *slurp(const char *path) {
    FILE *f = fopen(path, "r"); if (!f) return NULL;
    Str b = {0}; char buf[8192]; size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) sadd(&b, buf, n);
    fclose(f); if (!b.s) b.s = xstrdup("");
    return b.s;
}
static int spit(const char *path, const char *s) {
    char tmp[4200]; snapf(tmp, sizeof tmp, "%s.tmp%d", path, (int)getpid());
    FILE *f = fopen(tmp, "w"); if (!f) return -1;
    fputs(s, f); if (fclose(f)) { unlink(tmp); return -1; }
    return rename(tmp, path);
}

/* UTF-8: we treat every code point as one terminal column (same as the old Python tools) */
static int u8len(const char *s) { int n = 0; for (; *s; s++) if (((unsigned char)*s & 0xC0) != 0x80) n++; return n; }
static int u8len_n(const char *s, size_t n) { int k = 0; for (size_t i = 0; i < n && s[i]; i++) if (((unsigned char)s[i] & 0xC0) != 0x80) k++; return k; }
static const char *u8skip(const char *s, int n) {   /* pointer after n code points */
    while (*s && n > 0) { s++; while (((unsigned char)*s & 0xC0) == 0x80) s++; n--; }
    return s;
}
static int u8enc(int cp, char *o) {
    if (cp < 0x80) { o[0] = cp; return 1; }
    if (cp < 0x800) { o[0] = 0xC0 | cp >> 6; o[1] = 0x80 | (cp & 63); return 2; }
    if (cp < 0x10000) { o[0] = 0xE0 | cp >> 12; o[1] = 0x80 | (cp >> 6 & 63); o[2] = 0x80 | (cp & 63); return 3; }
    o[0] = 0xF0 | cp >> 18; o[1] = 0x80 | (cp >> 12 & 63); o[2] = 0x80 | (cp >> 6 & 63); o[3] = 0x80 | (cp & 63); return 4;
}
/* dst = s cut to w code points, then padded with spaces to w (like Python s[:w].ljust(w)) */
static void fit(char *dst, size_t n, const char *s, int w) {
    const char *e = u8skip(s, w); size_t k = e - s; if (k > n - 1) k = n - 1;
    memcpy(dst, s, k); int len = u8len(s); if (len > w) len = w;
    for (int i = len; i < w && k < n - 1; i++) dst[k++] = ' ';
    dst[k] = 0;
}
static void cut(char *dst, size_t n, const char *s, int w) {   /* s[:w] */
    if (w < 0) w = 0;
    const char *e = u8skip(s, w); size_t k = e - s; if (k > n - 1) k = n - 1;
    memcpy(dst, s, k); dst[k] = 0;
}
static void rep(Str *b, const char *s, int n) { for (int i = 0; i < n; i++) sputs(b, s); }

/* ------------------------------------------------------------------ running commands */
/* run argv, capture stdout (and stderr when err=1). Returns malloc'd output, *rc = exit code (-1 on timeout/failure). */
static char *run_argv(char *const argv[], int err, int timeout_ms, int *rc) {
    int p[2]; if (rc) *rc = -1;
    if (pipe2(p, O_CLOEXEC)) return xstrdup("");
    pid_t pid = fork();
    if (pid < 0) { close(p[0]); close(p[1]); return xstrdup(""); }
    if (pid == 0) {
        int dn = open("/dev/null", O_RDWR);
        dup2(dn, 0); dup2(p[1], 1); dup2(err ? p[1] : dn, 2);
        execvp(argv[0], argv); _exit(127);
    }
    close(p[1]);
    Str b = {0}; char buf[8192]; long long dl = timeout_ms > 0 ? now_ms() + timeout_ms : 0; int killed = 0;
    for (;;) {
        struct pollfd pf = { p[0], POLLIN, 0 };
        int left = dl ? (int)(dl - now_ms()) : -1;
        if (dl && left <= 0) { kill(pid, SIGKILL); killed = 1; break; }
        int r = poll(&pf, 1, left);
        if (r < 0 && errno == EINTR) continue;
        if (r == 0) continue;
        ssize_t n = read(p[0], buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        sadd(&b, buf, n);
    }
    close(p[0]);
    int st; while (waitpid(pid, &st, 0) < 0 && errno == EINTR);
    if (rc && !killed) *rc = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    if (!b.s) b.s = xstrdup("");
    return b.s;
}
#define RUN(err, to, rc, ...) run_argv((char *const[]){ __VA_ARGS__, NULL }, err, to, rc)
static char *sh_out(const char *cmd, int *rc) { return RUN(0, 10000, rc, "sh", "-c", (char *)cmd); }
static int sh_rc(const char *cmd) { int rc; free(sh_out(cmd, &rc)); return rc; }

/* start argv detached (own session, no tty, survives us) */
static void bg_argv(char *const argv[]) {
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        if (fork() == 0) {
            int dn = open("/dev/null", O_RDWR); dup2(dn, 0); dup2(dn, 1); dup2(dn, 2);
            execvp(argv[0], argv); _exit(127);
        }
        _exit(0);
    }
    if (pid > 0) while (waitpid(pid, NULL, 0) < 0 && errno == EINTR);
}
#define BG(...) bg_argv((char *const[]){ __VA_ARGS__, NULL })

/* async jobs: a command whose output we collect while the UI keeps running (tui_key polls them) */
typedef struct { pid_t pid; int fd; Str out; int done, rc, active; } Job;
#define MAXJOBS 32
static Job *jobs[MAXJOBS];
static int job_start(Job *j, char *const argv[]) {
    if (j->active) return 0;
    free(j->out.s); memset(j, 0, sizeof *j);
    int p[2]; if (pipe2(p, O_CLOEXEC)) return 0;
    pid_t pid = fork();
    if (pid < 0) { close(p[0]); close(p[1]); return 0; }
    if (pid == 0) {
        setsid();   /* own session, no controlling tty: tools that poke /dev/tty (nmcli) would otherwise stop on SIGTTOU */
        int dn = open("/dev/null", O_RDWR); dup2(dn, 0); dup2(p[1], 1); dup2(dn, 2);
        execvp(argv[0], argv); _exit(127);
    }
    close(p[1]); fcntl(p[0], F_SETFL, O_NONBLOCK);
    j->pid = pid; j->fd = p[0]; j->active = 1; j->out.s = xstrdup(""); j->out.cap = 1;
    for (int i = 0; i < MAXJOBS; i++) if (!jobs[i]) { jobs[i] = j; break; }
    return 1;
}
#define JOB(j, ...) job_start(j, (char *const[]){ __VA_ARGS__, NULL })
static void job_read(Job *j) {
    char buf[8192];
    for (;;) {
        ssize_t n = read(j->fd, buf, sizeof buf);
        if (n > 0) { sadd(&j->out, buf, n); continue; }
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
        close(j->fd); j->fd = -1;
        int st; while (waitpid(j->pid, &st, 0) < 0 && errno == EINTR);
        j->rc = WIFEXITED(st) ? WEXITSTATUS(st) : -1; j->done = 1; j->active = 0;
        for (int i = 0; i < MAXJOBS; i++) if (jobs[i] == j) jobs[i] = NULL;
        return;
    }
}
static void job_cancel(Job *j) {   /* stop a running job and forget its output (2026-11-30) */
    if (!j->active) { j->done = 0; return; }
    kill(-j->pid, SIGKILL);
    if (j->fd >= 0) close(j->fd);
    int st; while (waitpid(j->pid, &st, 0) < 0 && errno == EINTR);
    for (int i = 0; i < MAXJOBS; i++) if (jobs[i] == j) jobs[i] = NULL;
    j->fd = -1; j->active = 0; j->done = 0;
}
static void jobs_kill(void) { for (int i = 0; i < MAXJOBS; i++) if (jobs[i]) kill(-jobs[i]->pid, SIGKILL); }

/* ------------------------------------------------------------------ JSON walker
 * Calls cb(ctx, path, depth, value, is_string) for every scalar. path[i] is the key (or array index as text).
 * Strings are unescaped. Enough for hyprctl / busctl / our prefs file. */
#define JMAXD 16
typedef void (*json_cb)(void *ctx, char path[][128], int depth, const char *val, int is_str);
typedef struct { const char *p; json_cb cb; void *ctx; char path[JMAXD][128]; int depth; Str tmp; } JW;
static void jw_ws(JW *w) { while (*w->p && isspace((unsigned char)*w->p)) w->p++; }
static int jw_str(JW *w, Str *o) {   /* at '"' */
    o->n = 0; if (!o->s) { o->s = xmalloc(64); o->cap = 64; } o->s[0] = 0;
    w->p++;
    while (*w->p && *w->p != '"') {
        if (*w->p == '\\' && w->p[1]) {
            w->p++; char c = *w->p, e[5];
            switch (c) {
            case 'n': sadd(o, "\n", 1); break; case 't': sadd(o, "\t", 1); break;
            case 'r': sadd(o, "\r", 1); break; case 'b': sadd(o, "\b", 1); break; case 'f': sadd(o, "\f", 1); break;
            case 'u': {
                unsigned cp = 0; for (int i = 1; i <= 4 && w->p[i]; i++) cp = cp * 16 + (isdigit((unsigned char)w->p[i]) ? w->p[i] - '0' : (tolower((unsigned char)w->p[i]) - 'a' + 10));
                w->p += 4;
                if (cp >= 0xD800 && cp < 0xDC00 && w->p[1] == '\\' && w->p[2] == 'u') {
                    unsigned lo = 0; for (int i = 3; i <= 6 && w->p[i]; i++) lo = lo * 16 + (isdigit((unsigned char)w->p[i]) ? w->p[i] - '0' : (tolower((unsigned char)w->p[i]) - 'a' + 10));
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); w->p += 6;
                }
                sadd(o, e, u8enc(cp, e)); break;
            }
            default: sadd(o, &c, 1);
            }
            w->p++;
        } else { sadd(o, w->p, 1); w->p++; }
    }
    if (*w->p == '"') w->p++;
    return 1;
}
static void jw_val(JW *w);
static void jw_set(JW *w, const char *k) { if (w->depth < JMAXD) snapf(w->path[w->depth], 128, "%s", k); }
static void jw_val(JW *w) {
    jw_ws(w);
    char c = *w->p;
    if (c == '{') {
        w->p++; jw_ws(w);
        while (*w->p && *w->p != '}') {
            Str k = {0}; jw_ws(w); if (*w->p != '"') { w->p = ""; free(k.s); return; }
            jw_str(w, &k); jw_ws(w); if (*w->p == ':') w->p++;
            jw_set(w, k.s); free(k.s);
            w->depth++; jw_val(w); w->depth--;
            jw_ws(w); if (*w->p == ',') w->p++; jw_ws(w);
        }
        if (*w->p) w->p++;
    } else if (c == '[') {
        w->p++; jw_ws(w); int i = 0;
        while (*w->p && *w->p != ']') {
            char k[16]; snapf(k, sizeof k, "%d", i++); jw_set(w, k);
            w->depth++; jw_val(w); w->depth--;
            jw_ws(w); if (*w->p == ',') w->p++; jw_ws(w);
        }
        if (*w->p) w->p++;
    } else if (c == '"') {
        jw_str(w, &w->tmp); w->cb(w->ctx, w->path, w->depth, w->tmp.s, 1);
    } else if (c) {
        const char *s = w->p; while (*w->p && !strchr(",}] \t\r\n", *w->p)) w->p++;
        char v[64]; size_t n = w->p - s; if (n > 63) n = 63; memcpy(v, s, n); v[n] = 0;
        w->cb(w->ctx, w->path, w->depth, v, 0);
        if (w->p == s) w->p++;
    }
}
static void json_walk(const char *s, json_cb cb, void *ctx) {
    JW w = { .p = s, .cb = cb, .ctx = ctx };
    jw_val(&w); free(w.tmp.s);
}

/* ------------------------------------------------------------------ Hyprland IPC (no hyprctl) */
static char *hypr_sock(const char *name) {
    static char p[512];
    const char *rt = getenv("XDG_RUNTIME_DIR"), *sig = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    if (!sig) return NULL;
    char rtb[64]; if (!rt) { snapf(rtb, sizeof rtb, "/run/user/%d", (int)getuid()); rt = rtb; }
    snapf(p, sizeof p, "%s/hypr/%s/%s", rt, sig, name);
    return p;
}
static int unix_connect(const char *path) {
    if (!path) return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0); if (fd < 0) return -1;
    struct sockaddr_un a = { .sun_family = AF_UNIX }; snapf(a.sun_path, sizeof a.sun_path, "%s", path);
    if (connect(fd, (struct sockaddr *)&a, sizeof a)) { close(fd); return -1; }
    return fd;
}
/* hypr("j/clients"), hypr("dispatch ..."), hypr("eval ...") : returns malloc'd reply ("" on error) */
static char *hypr(const char *req) {
    int fd = unix_connect(hypr_sock(".socket.sock"));
    if (fd < 0) return xstrdup("");
    size_t n = strlen(req), o = 0;
    while (o < n) { ssize_t k = write(fd, req + o, n - o); if (k <= 0) { if (errno == EINTR) continue; break; } o += k; }
    Str b = {0}; char buf[16384]; ssize_t k;
    while ((k = read(fd, buf, sizeof buf)) != 0) { if (k < 0) { if (errno == EINTR) continue; break; } sadd(&b, buf, k); }
    close(fd);
    if (!b.s) b.s = xstrdup("");
    return b.s;
}
static void hyprf(const char *fmt, ...) {
    char req[4096]; va_list a; va_start(a, fmt); vsnprintf(req, sizeof req, fmt, a); va_end(a);
    free(hypr(req));
}

/* ------------------------------------------------------------------ terminal UI */
enum { A_GREY = 1, A_BOLD = 2, A_REV = 4 };
typedef struct { char ch[5]; unsigned char a; } Cell;
static int H, W;
static Cell *scr;
static int tui_on, tui_mouse, cur_y = -1, cur_x = -1;
static struct termios tio_orig;
static volatile sig_atomic_t got_winch;
static int reveal_pending;   /* see "popup reveal" below */
static void tui_rollup(void);
static int need_clear;
static unsigned char inbuf[256]; static int inlen, inpos;   /* input read ahead */

enum { K_NONE = -1, K_ESC = 27, K_ENTER = 13, K_TAB = 9, K_BS = 127,
       K_UP = 0x110000, K_DOWN, K_LEFT, K_RIGHT, K_HOME, K_END, K_DEL, K_PGUP, K_PGDN, K_MOUSE, K_RESIZE, K_JOB };
static int m_btn, m_x, m_y, m_press;   /* last mouse event: SGR button code, 0-based cell, 1 = press/motion, 0 = release */

/* image overlay (2026-11-30): a sixel string drawn at cell (lt_ov_y, lt_ov_x) at the end of every frame, inside the
 * same synchronized update, so it never flickers and disappears as soon as it is unset (the next frame repaints the
 * cells under it). Used by system-prefs for the Wallpaper preview. */
static const char *lt_ov; static int lt_ov_y, lt_ov_x;
static void tui_cellpx(int *cw, int *ch) {   /* size of one cell in pixels (foot reports it), 9x20 if unknown */
    struct winsize ws; *cw = 9; *ch = 20;
    if (!ioctl(1, TIOCGWINSZ, &ws) && ws.ws_col && ws.ws_row && ws.ws_xpixel && ws.ws_ypixel) { *cw = ws.ws_xpixel / ws.ws_col; *ch = ws.ws_ypixel / ws.ws_row; }
}
/* lite theme (2026-11-30): grey text = the theme's "dim", the reveal animation's black = its "bg".
 * Read once when the TUI starts (~/.config/lite/theme.conf, written by lite-theme). Text/background themselves come
 * from foot (footclient wrapper passes the theme). Defaults = the Black theme. */
static char th_grey[32] = "38;5;244", th_bgrgb[32] = "0;0;0", th_bghex[8] = "000000";
static void lt_theme_load(void) {
    char p[1024]; snapf(p, sizeof p, "%s/.config/lite/theme.conf", getenv("HOME") ? getenv("HOME") : "");
    char *t = slurp(p); if (!t) return;
    for (char *l = strtok(t, "\n"); l; l = strtok(NULL, "\n")) {
        char *eq = strchr(l, '='); if (!eq || strlen(eq + 1) < 6) continue; *eq = 0;
        char *v = eq + 1; if (*v == '#') v++;
        unsigned c = (unsigned)strtoul(v, NULL, 16);
        if (!strcmp(l, "dim")) snapf(th_grey, sizeof th_grey, "38;2;%u;%u;%u", c >> 16 & 255, c >> 8 & 255, c & 255);
        else if (!strcmp(l, "bg")) { snapf(th_bgrgb, sizeof th_bgrgb, "%u;%u;%u", c >> 16 & 255, c >> 8 & 255, c & 255); snapf(th_bghex, sizeof th_bghex, "%06x", c & 0xffffff); }
    }
    free(t);
}
static void tui_size(void) {
    struct winsize ws;
    int h = 24, w = 80;
    if (!ioctl(1, TIOCGWINSZ, &ws) && ws.ws_row && ws.ws_col) { h = ws.ws_row; w = ws.ws_col; }
    if (h != H || w != W || !scr) { H = h; W = w; free(scr); scr = xmalloc(sizeof(Cell) * H * W); need_clear = 1; }   /* repaint everything after a resize (like curses) */
}
static void wr(const char *s, size_t n) {   /* write everything, even if the tty is non-blocking (it can be, under foot) */
    while (n) {
        ssize_t k = write(1, s, n);
        if (k < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN) { struct pollfd pf = { 1, POLLOUT, 0 }; poll(&pf, 1, 100); continue; }
            return;
        }
        s += k; n -= k;
    }
}
static void wrs(const char *s) { wr(s, strlen(s)); }
static void tui_end(void) {
    if (!tui_on) return;
    tui_on = 0;
    if (tui_mouse) wrs("\033[?1003l\033[?1002l\033[?1000l\033[?1006l");
    wrs("\033[0m\033[?25h\033[?1049l");
    tcsetattr(0, TCSAFLUSH, &tio_orig);
}
static void on_sig(int s) { tui_end(); jobs_kill(); signal(s, SIG_DFL); raise(s); }
static void on_winch(int s) { (void)s; got_winch = 1; }
static void tui_begin(int mouse) {
    static int sigs_set;
    lt_theme_load();
    tcgetattr(0, &tio_orig);
    fcntl(1, F_SETFL, fcntl(1, F_GETFL) & ~O_NONBLOCK);   /* frames are bigger than the pty buffer: never drop the tail */
    struct termios t = tio_orig;
    t.c_iflag &= ~(IXON | ICRNL | INLCR | IGNCR | ISTRIP | BRKINT | PARMRK);
    t.c_lflag &= ~(ECHO | ICANON | IEXTEN);   /* keep ISIG: Ctrl+C still quits */
    t.c_cc[VMIN] = 1; t.c_cc[VTIME] = 0;
    tcsetattr(0, TCSAFLUSH, &t);
    tui_on = 1; tui_mouse = mouse;
    wrs("\033[?1049h\033[?25l\033[H\033[2J");
    if (mouse == 1) wrs("\033[?1000h\033[?1006h");
    if (mouse == 2) wrs("\033[?1000h\033[?1003h\033[?1006h");
    const char *rv = getenv("LT_REVEAL");
    if (rv) {   /* foot starts at 80x24 and resizes to the popup size a moment later: wait for it */
        int c = 0, r = 0; sscanf(rv, "%dx%d", &c, &r);
        tui_size();
        for (int i = 0; i < 60 && (W != c || H != r); i++) { sleep_ms(5); tui_size(); }
        /* then wait until the window is on screen: it gets focus when it maps (focus report ESC [ I), max 400 ms */
        wrs("\033[?1004h");
        long long dl = now_ms() + 400; unsigned char got[sizeof inbuf]; int ng = 0; char *f = NULL;
        while (!f && now_ms() < dl && ng < (int)sizeof got - 1) {
            struct pollfd pf = { 0, POLLIN, 0 };
            if (poll(&pf, 1, (int)(dl - now_ms())) <= 0) break;
            ssize_t k = read(0, got + ng, sizeof got - 1 - ng); if (k <= 0) break;
            ng += k; got[ng] = 0; f = memmem(got, ng, "\033[I", 3);
        }
        wrs("\033[?1004l");
        if (f) { memmove(f, f + 3, ng - (f - (char *)got) - 3); ng -= 3; }   /* keep anything typed meanwhile */
        memcpy(inbuf, got, ng); inlen = ng; inpos = 0;
        tui_size();
        reveal_pending = 1; unsetenv("LT_REVEAL");   /* programs we start (wifi-tui from prefs) don't reveal again */
    }
    if (!sigs_set) {
        sigs_set = 1;
        struct sigaction sa = {0}; sa.sa_handler = on_winch; sigaction(SIGWINCH, &sa, NULL);   /* no SA_RESTART: poll wakes up */
        signal(SIGINT, on_sig); signal(SIGTERM, on_sig); signal(SIGHUP, on_sig);
        signal(SIGPIPE, SIG_IGN);
        atexit(tui_end);
        atexit(tui_rollup);   /* runs first (atexit is last-in, first-out) */
    }
    tui_size();
}
static void clr(void) { for (int i = 0; i < H * W; i++) { scr[i].ch[0] = ' '; scr[i].ch[1] = 0; scr[i].a = 0; } }
/* put text at y,x (clipped to the screen and to width w code points, w<0 = no limit) */
static void putn(int y, int x, const char *s, int a, int w) {
    if (y < 0 || y >= H || x < 0) return;
    while (*s && x < W && w != 0) {
        int n = 1; while ((((unsigned char)s[n]) & 0xC0) == 0x80 && n < 4) n++;
        Cell *c = &scr[y * W + x]; memcpy(c->ch, s, n); c->ch[n] = 0; c->a = a;
        s += n; x++; if (w > 0) w--;
    }
}
static void put(int y, int x, const char *s, int a) { putn(y, x, s, a, -1); }
static void cursor(int y, int x) { cur_y = y; cur_x = x; }
/* popup reveal (2026-11-29): dsh starts our popups in a fully transparent foot (colors.alpha=0) with LT_REVEAL=COLSxROWS.
 * The first frame then unrolls top to bottom (rows painted solid black, the rest still see-through), and after that
 * foot's background is switched back to opaque (OSC 11 with alpha), so the popup looks like it expands downwards. */

static void render(int halves) {   /* halves = revealed half-rows (2*H = everything) */
    Str b = {0}; int nvis = halves / 2;
    sputs(&b, "\033[?2026h");
    if (need_clear) { sputs(&b, "\033[0m\033[H\033[2J"); need_clear = 0; }
    for (int y = 0; y < H; y++) {
        sprintf_(&b, "\033[%d;1H", y + 1);
        if (y == nvis && halves % 2) {   /* the leading edge: top half black (▀), bottom half still see-through */
            sprintf_(&b, "\033[0;38;2;%sm", th_bgrgb); rep(&b, "▀", W); continue;
        }
        if (y >= nvis) { sputs(&b, "\033[0m\033[2K"); continue; }   /* not revealed yet: transparent */
        int last = -1;
        for (int x = 0; x < W; x++) {
            Cell *c = &scr[y * W + x];
            if (c->a != last) {
                sputs(&b, "\033[0");
                if (c->a & A_BOLD) sputs(&b, ";1");
                if (c->a & A_REV) sputs(&b, ";7");
                if (c->a & A_GREY) { sputs(&b, ";"); sputs(&b, th_grey); }
                if (reveal_pending) sprintf_(&b, ";48;2;%s", th_bgrgb);   /* solid black while the window is see-through */
                sputs(&b, "m"); last = c->a;
            }
            sputs(&b, c->ch);
        }
    }
    sputs(&b, "\033[0m");
    if (lt_ov && halves >= 2 * H) { sprintf_(&b, "\033[%d;%dH", lt_ov_y + 1, lt_ov_x + 1); sputs(&b, lt_ov); }
    if (cur_y >= 0 && halves >= 2 * H) sprintf_(&b, "\033[%d;%dH\033[?25h", cur_y + 1, cur_x + 1);
    else sputs(&b, "\033[?25l");
    sputs(&b, "\033[?2026l");
    wr(b.s, b.n); free(b.s);
}
static void flush(void) {
    if (reveal_pending) {
        const int dur = 220;   /* ms */
        long long t0 = now_ms();
        for (;;) {
            double p = (now_ms() - t0) / (double)dur; if (p > 1) p = 1;
            double e = p < 0.5 ? 2 * p * p : 1 - 2 * (1 - p) * (1 - p);   /* ease-in-out: no sudden jump at the start */
            int n = (int)(e * 2 * H + 0.999);
            render(n);
            if (p >= 1) break;
            sleep_ms(8);
        }
        { char o[64]; snapf(o, sizeof o, "\033]11;[100]#%s\033\\", th_bghex); wrs(o); }   /* back to an opaque background */
        reveal_pending = 0;
    }
    render(2 * H);   /* argument is in half-rows */
}
/* popup slide-up (2026-11-30): bar popups slide down when they open, so when one quits by itself (chosen item, Esc, q)
 * it first asks dsh to slide its window back up behind the bar. Only inside a bar popup: dsh sets LT_POPUP=<title>
 * (passed with footclient -E). Closing from outside (click elsewhere, the icon again) is done by dsh the same way. */
static void tui_rollup(void) {
    static int done;
    const char *pp = getenv("LT_POPUP");
    if (done || !tui_on || !pp || !*pp) return;
    done = 1;
    int rc; free(RUN(0, 1000, &rc, "dsh", "slideup", (char *)pp));
}
/* frame on the window edge (grey), title at top-left (bold), hint at bottom-right (grey) */
static void frame(const char *title, const char *hint) {
    Str t = {0};
    sputs(&t, "┌"); rep(&t, "─", W - 2); sputs(&t, "┐"); put(0, 0, t.s, A_GREY); t.n = 0;
    for (int y = 1; y < H - 1; y++) { put(y, 0, "│", A_GREY); put(y, W - 1, "│", A_GREY); }
    sputs(&t, "└"); rep(&t, "─", W - 2); sputs(&t, "┘"); put(H - 1, 0, t.s, A_GREY);
    free(t.s);
    if (title) put(0, 2, title, A_BOLD);
    if (hint) { int x = W - u8len(hint) - 2; put(H - 1, x < 2 ? 2 : x, hint, A_GREY); }
}

/* read one input byte with timeout (ms, -1 = forever); returns -1 on timeout, -2 on interrupt/job */

static int rd(int timeout) {
    if (inpos < inlen) return inbuf[inpos++];
    struct pollfd pf[1 + MAXJOBS]; int n = 0;
    pf[n++] = (struct pollfd){ 0, POLLIN, 0 };
    Job *map[MAXJOBS]; int nj = 0;
    for (int i = 0; i < MAXJOBS; i++) if (jobs[i]) { map[nj++] = jobs[i]; pf[n++] = (struct pollfd){ jobs[i]->fd, POLLIN, 0 }; }
    int r = poll(pf, n, timeout);
    if (r < 0) return -2;
    if (r == 0) return -1;
    int jobfired = 0;
    for (int i = 1; i < n; i++) if (pf[i].revents) { job_read(map[i - 1]); if (map[i - 1]->done) jobfired = 1; }
    if (pf[0].revents & (POLLHUP | POLLERR)) { tui_end(); exit(0); }
    if (pf[0].revents & POLLIN) {
        ssize_t k = read(0, inbuf, sizeof inbuf);
        if (k <= 0) { if (k == 0) { tui_end(); exit(0); } return -2; }
        inlen = k; inpos = 0;
        return inbuf[inpos++];
    }
    return jobfired ? -3 : -2;
}
/* next key: printable code points as themselves, specials as K_*; K_NONE on timeout, K_JOB when a job finished */
static int tui_key(int timeout) {
    long long dl = timeout >= 0 ? now_ms() + timeout : 0;
    for (;;) {
        if (got_winch) { got_winch = 0; tui_size(); return K_RESIZE; }
        int left = timeout >= 0 ? (int)(dl - now_ms()) : -1;
        if (timeout >= 0 && left < 0) left = 0;
        int c = rd(left);
        if (c == -1) return K_NONE;
        if (c == -3) return K_JOB;
        if (c == -2) { if (timeout >= 0 && now_ms() >= dl) return K_NONE; continue; }
        if (c == 27) {
            int c2 = rd(25);
            if (c2 < 0) return K_ESC;
            if (c2 != '[' && c2 != 'O') return K_ESC;   /* Alt+key: treat as Esc */
            if (c2 == 'O') {
                int c3 = rd(25);
                switch (c3) { case 'A': return K_UP; case 'B': return K_DOWN; case 'C': return K_RIGHT; case 'D': return K_LEFT; case 'H': return K_HOME; case 'F': return K_END; case 'M': return K_ENTER; }
                return K_NONE;
            }
            char seq[32]; int n = 0, f;
            while ((f = rd(25)) >= 0 && n < 31) { seq[n++] = f; if (f >= 0x40 && f <= 0x7E) break; }
            seq[n] = 0;
            if (!n) return K_ESC;
            char fin = seq[n - 1];
            if (seq[0] == '<') {   /* SGR mouse: <b;x;yM */
                int b, x, y;
                if (sscanf(seq + 1, "%d;%d;%d", &b, &x, &y) == 3) { m_btn = b; m_x = x - 1; m_y = y - 1; m_press = fin == 'M'; return K_MOUSE; }
                return K_NONE;
            }
            switch (fin) {
            case 'A': return K_UP; case 'B': return K_DOWN; case 'C': return K_RIGHT; case 'D': return K_LEFT;
            case 'H': return K_HOME; case 'F': return K_END;
            case '~': { int v = atoi(seq);
                switch (v) { case 1: case 7: return K_HOME; case 4: case 8: return K_END; case 3: return K_DEL; case 5: return K_PGUP; case 6: return K_PGDN; } }
            }
            return K_NONE;
        }
        if (c == '\r' || c == '\n') return K_ENTER;
        if (c == 8) return K_BS;
        if (c >= 0xC0) {   /* UTF-8 */
            int need = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1, cp = c & (0x3F >> need);
            for (int i = 0; i < need; i++) { int d = rd(25); if (d < 0) break; cp = cp << 6 | (d & 63); }
            return cp;
        }
        return c;
    }
}
