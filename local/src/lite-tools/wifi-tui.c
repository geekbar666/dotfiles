/* wifi-tui: black & white Wi-Fi picker for the lite bar (C rewrite 2026-11-29). Uses nmcli.
 * Keys: j/k or arrows move · Enter/l connect · d disconnect · r rescan · q/Esc quit */
#include "lt.h"

typedef struct { char ssid[128], sec[64]; int sig, inuse, saved; } Net;
static Net nets[128]; static int nn, sel, off, busy;
static char msg[256] = "scanning…";
static Job scan_job;

static int split(const char *line, char f[][128], int max) {   /* nmcli -t escapes ':' as '\:' */
    int n = 0, k = 0; f[0][0] = 0;
    for (const char *p = line; *p; p++) {
        if (*p == '\\' && p[1]) { p++; if (k < 127) f[n][k++] = *p; }
        else if (*p == ':') { f[n][k] = 0; if (++n >= max) return n; k = 0; }
        else if (k < 127) f[n][k++] = *p;
    }
    f[n][k] = 0; return n + 1;
}
/* rescan: 0 = cached list (instant), 1 = scan if the list is old (auto), 2 = force a scan */
static void start_scan(int rescan) {
    busy = 1; if (rescan == 2) snapf(msg, sizeof msg, "scanning…");
    char cmd[512];
    snapf(cmd, sizeof cmd, "nmcli -t -f IN-USE,SSID,SIGNAL,SECURITY dev wifi list --rescan %s; echo @@; nmcli -t -f NAME,TYPE con show", rescan == 2 ? "yes" : rescan ? "auto" : "no");
    JOB(&scan_job, "sh", "-c", cmd);
}
static int cmp(const void *a, const void *b) {
    const Net *x = a, *y = b;
    if (x->inuse != y->inuse) return y->inuse - x->inuse;
    return y->sig - x->sig;
}
static void parse_scan(void) {
    char cur[128] = ""; if (nn && sel < nn) snapf(cur, sizeof cur, "%s", nets[sel].ssid);
    Net nw[128]; int n = 0, saved_part = 0;
    char *save[256]; int ns = 0;
    char *s = scan_job.out.s, *line;
    while ((line = strsep(&s, "\n"))) {
        if (!strcmp(line, "@@")) { saved_part = 1; continue; }
        char f[8][128]; int k = split(line, f, 8);
        if (saved_part) { if (k >= 2 && !strcmp(f[k - 1], "802-11-wireless") && ns < 256) save[ns++] = xstrdup(f[0]); continue; }
        if (k < 4 || !f[1][0]) continue;
        int inuse = !strcmp(f[0], "*"), sig = atoi(f[2]), j;
        for (j = 0; j < n; j++) if (!strcmp(nw[j].ssid, f[1])) break;
        if (j == n) { if (n >= 128) continue; n++; memset(&nw[j], 0, sizeof(Net)); snapf(nw[j].ssid, 128, "%s", f[1]); nw[j].sig = -1; }
        if (inuse || sig > nw[j].sig) { int was = nw[j].inuse; nw[j].sig = sig; snapf(nw[j].sec, 64, "%s", f[3]); nw[j].inuse = inuse || was; }
    }
    for (int j = 0; j < n; j++) for (int i = 0; i < ns; i++) if (!strcmp(save[i], nw[j].ssid)) nw[j].saved = 1;
    for (int i = 0; i < ns; i++) free(save[i]);
    qsort(nw, n, sizeof(Net), cmp);
    memcpy(nets, nw, sizeof(Net) * n); nn = n; sel = 0;
    for (int j = 0; j < n; j++) if (!strcmp(nets[j].ssid, cur)) sel = j;
    busy = 0; if (!strcmp(msg, "scanning…")) msg[0] = 0;
}
static const char *bars(int sig) {
    int n = sig >= 75 ? 4 : sig >= 50 ? 3 : sig >= 25 ? 2 : 1;
    static const char *b[] = { "", "▂   ", "▂▄  ", "▂▄▆ ", "▂▄▆█" }; return b[n];
}
static int open_net(const Net *n) { return !n->sec[0] || !strcmp(n->sec, "--"); }

static void draw(const char *prompt_line, int curx) {
    clr(); frame(" Wi-Fi ", " ⏎ connect  d off  r scan  q quit ");
    int top = 1, rows = H - 3, inner = W - 2;
    if (sel < off) off = sel;
    if (sel >= off + rows) off = sel - rows + 1;
    for (int i = 0; i < rows && i + off < nn; i++) {
        Net *n = &nets[i + off];
        char right[64]; snapf(right, sizeof right, "%s %s", open_net(n) ? "" : "󰌾", bars(n->sig));
        int rl = u8len(right);
        char name[256]; cut(name, sizeof name, n->ssid, inner - rl - 5);
        char left[300]; snapf(left, sizeof left, " %s %s", n->inuse ? "●" : n->saved ? "·" : " ", name);
        char padl[400]; fit(padl, sizeof padl, left, inner - rl - 1 > u8len(left) ? inner - rl - 1 : u8len(left));
        char line[600]; snapf(line, sizeof line, "%s%s ", padl, right);
        putn(top + i, 1, line, i + off == sel ? A_REV : n->inuse ? A_BOLD : 0, inner);
    }
    if (!nn) put(top + 1, 3, busy ? "scanning…" : "no networks found", A_GREY);
    if (prompt_line) { putn(H - 2, 2, prompt_line, 0, W - 4); cursor(H - 2, curx < W - 2 ? curx : W - 2); }
    else { cursor(-1, -1); if (msg[0]) putn(H - 2, 2, msg, A_GREY, inner - 2); }
    flush();
}
static void wait_scan(void) {   /* actions need fresh data: let a running scan finish */
    while (scan_job.active) tui_key(200);
    if (scan_job.done) { scan_job.done = 0; parse_scan(); }
}
static void after(int rc, char *o, const char *ok) {
    if (!rc) snapf(msg, sizeof msg, "%s", ok);
    else { char *t = trim(o), *l = strrchr(t, '\n'); snapf(msg, sizeof msg, "%s", *t ? (l ? l + 1 : t) : "failed"); }
    free(o);
}
static int prompt(const char *title, char *buf, size_t bn) {   /* password entry, shown as dots */
    int cps = 0; buf[0] = 0;
    for (;;) {
        Str s = {0}; sputs(&s, title); sputs(&s, " "); rep(&s, "•", cps);
        draw(s.s, 2 + u8len(s.s)); free(s.s);
        int k = tui_key(-1);
        if (k == K_ENTER) return 1;
        if (k == K_ESC) return 0;
        if (k == K_BS || k == 127) { if (cps) { size_t l = strlen(buf); while (l && ((unsigned char)buf[l - 1] & 0xC0) == 0x80) l--; if (l) l--; buf[l] = 0; cps--; } }
        else if (k >= 32 && k < K_UP) { char e[5]; int n = u8enc(k, e); size_t l = strlen(buf); if (l + n < bn) { memcpy(buf + l, e, n); buf[l + n] = 0; cps++; } }
    }
}
static void connect_sel(void) {
    if (!nn) return;
    Net n = nets[sel]; int rc; char *o;
    if (n.inuse) { snapf(msg, sizeof msg, "already connected"); return; }
    if (n.saved) {
        snapf(msg, sizeof msg, "connecting to %s…", n.ssid); draw(NULL, 0);
        o = RUN(1, 60000, &rc, "nmcli", "con", "up", "id", n.ssid);
    } else if (open_net(&n)) {
        snapf(msg, sizeof msg, "connecting to %s…", n.ssid); draw(NULL, 0);
        o = RUN(1, 60000, &rc, "nmcli", "dev", "wifi", "connect", n.ssid);
    } else {
        if (strstr(n.sec, "802.1X")) { snapf(msg, sizeof msg, "work/school network: set it up once with nmtui"); return; }
        char pw[256];
        if (!prompt("password:", pw, sizeof pw)) { msg[0] = 0; return; }
        snapf(msg, sizeof msg, "connecting to %s…", n.ssid); draw(NULL, 0);
        o = RUN(1, 60000, &rc, "nmcli", "dev", "wifi", "connect", n.ssid, "password", pw);
        memset(pw, 0, sizeof pw);
    }
    after(rc, o, "connected");
    start_scan(0); wait_scan();
}
static void disconnect(void) {
    int i; for (i = 0; i < nn && !nets[i].inuse; i++);
    if (i == nn) { snapf(msg, sizeof msg, "not connected"); return; }
    int rc; char *o = RUN(1, 30000, &rc, "nmcli", "con", "down", "id", nets[i].ssid);
    after(rc, o, "disconnected");
    start_scan(0); wait_scan();
}

int main(void) {
    setenv("LC_ALL", "C.UTF-8", 0);
    tui_begin(0);
    start_scan(0);   /* cached networks first, then a fresh scan behind them */
    long long last = now_ms(); int first = 1;
    for (;;) {
        draw(NULL, 0);
        int k = tui_key(500);
        if (scan_job.done) { scan_job.done = 0; parse_scan(); last = now_ms(); if (first) { first = 0; start_scan(1); } }
        if (k == K_NONE || k == K_JOB) {
            if (now_ms() - last > 10000 && !busy) { last = now_ms(); start_scan(1); }
            continue;
        }
        if (k == 'q' || k == K_ESC) return 0;
        else if (k == 'j' || k == K_DOWN) sel = nn ? (sel + 1 < nn ? sel + 1 : nn - 1) : 0;
        else if (k == 'k' || k == K_UP) sel = sel > 0 ? sel - 1 : 0;
        else if (k == 'g' || k == K_HOME) sel = 0;
        else if (k == 'G' || k == K_END) sel = nn ? nn - 1 : 0;
        else if (k == 'l' || k == K_ENTER || k == K_RIGHT) { wait_scan(); connect_sel(); }
        else if (k == 'd') { wait_scan(); disconnect(); }
        else if (k == 'r' && !busy) start_scan(2);
    }
}
