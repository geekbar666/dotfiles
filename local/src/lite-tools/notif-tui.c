/* notif-tui: notification history for the lite bar's bell (2026-11-30), like MacShell's notification centre.
 * litebar records every notification (it watches the D-Bus Notify calls) to ~/.local/state/lite/notifications.tsv:
 *   epoch \t app \t summary \t body      (one per line, oldest first)
 * This lists them newest first: app · time, summary, body (wrapped, max 3 lines). Scroll with the wheel or j/k,
 * "Clear All" (click it, or c) empties the history; the × at the end of each header line removes just that one. Opening marks everything as read (…/notifications.seen) and
 * tells litebar (SIGUSR2) so the bell goes back to the outline icon.
 * Bottom row: "[ ] Do Not Disturb" toggle (file ~/.local/state/lite/dnd, read by litebar: pop-ups hidden, still recorded here) and
 * "Clear All", always shown, also when the list is empty. Keys: d = DND, c = clear all. */
#include "lt.h"
#include <sys/stat.h>

typedef struct { long long t; char *app, *sum, *body; } Notif;
static Notif *ns; static int nn;
static char path[512], seen[512], dndf[512];
static int top, btn_hover, dnd_hover, dnd, x_hover = -1;   /* first visible list line; mouse over Clear All; entry whose × is hovered */
static time_t loaded_mtime = -1;

/* the list as screen lines */
typedef struct { char *s; int a, ent, hdr; } Line;   /* ent = index into ns, hdr = its first line (has the ×) */
static int cur_ent;
static Line *ls; static int nl, lcap;
static void addline(const char *s, int a) {
    if (nl == lcap) { lcap = lcap ? lcap * 2 : 64; ls = xrealloc(ls, lcap * sizeof *ls); }
    ls[nl].s = xstrdup(s); ls[nl].a = a; ls[nl].ent = cur_ent; ls[nl].hdr = 0; nl++;
}

static void load(void) {
    for (int i = 0; i < nn; i++) { free(ns[i].app); free(ns[i].sum); free(ns[i].body); }
    free(ns); ns = NULL; nn = 0;
    struct stat st; loaded_mtime = stat(path, &st) ? 0 : st.st_mtime;
    char *txt = slurp(path); if (!txt) return;
    int cap = 0; char *s = txt, *line;
    while ((line = strsep(&s, "\n"))) {
        if (!*line) continue;
        char *f[4] = { 0 }; int k = 0; char *q = line;
        while (k < 4 && q) { f[k++] = strsep(&q, "\t"); }
        if (k < 3) continue;
        if (nn == cap) { cap = cap ? cap * 2 : 64; ns = xrealloc(ns, cap * sizeof *ns); }
        ns[nn++] = (Notif){ atoll(f[0]), xstrdup(f[1]), xstrdup(f[2]), xstrdup(f[3] ? f[3] : "") };
    }
    free(txt);
}

static void when(long long t, char *o, size_t n) {
    time_t tt = t, now = time(NULL); struct tm a, b; localtime_r(&tt, &a); localtime_r(&now, &b);
    char hm[32]; strftime(hm, sizeof hm, "%I:%M %p", &a); if (hm[0] == '0') memmove(hm, hm + 1, strlen(hm));
    long d = (long)(now - tt);
    if (d < 60) snapf(o, n, "%s · now", hm);
    else if (d < 3600) snapf(o, n, "%s · %ld min ago", hm, d / 60);
    else if (a.tm_yday == b.tm_yday && a.tm_year == b.tm_year) snapf(o, n, "%s · %ld h ago", hm, d / 3600);
    else { char day[32]; strftime(day, sizeof day, "%a %d %b", &a); snapf(o, n, "%s, %s", day, hm); }
}

/* word-wrap s into lines of width w, at most max lines (the last one ends in … if cut) */
static void wrap(const char *s, int w, int max, int a) {
    int lines = 0; const char *p = s;
    while (*p && lines < max) {
        while (*p == ' ') p++;
        if (!*p) break;
        const char *e = u8skip(p, w);
        if (*e) {   /* break at the last space that fits */
            const char *sp = NULL; for (const char *q = p; q < e; q++) if (*q == ' ') sp = q;
            if (sp && sp > p) e = sp;
        }
        char buf[512]; size_t k = e - p; if (k > sizeof buf - 8) k = sizeof buf - 8;
        memcpy(buf, p, k); buf[k] = 0;
        lines++;
        if (lines == max && *e && *(e + strspn(e, " "))) {   /* more text left: end with … */
            char c2[512]; cut(c2, sizeof c2, buf, w - 1); snapf(buf, sizeof buf, "%s…", c2);
        }
        addline(buf, a);
        p = e;
    }
}

static void build(void) {
    for (int i = 0; i < nl; i++) free(ls[i].s);
    nl = 0;
    int w = W - 4;
    for (int i = nn - 1; i >= 0; i--) {
        Notif *x = &ns[i]; cur_ent = i;
        char t[64], head[512], c[512]; when(x->t, t, sizeof t);
        const char *app = *x->app && strcmp(x->app, "notify-send") ? x->app : "System";
        int hw = w - 3;   /* leave "  ×" at the end */
        int room = hw - u8len(t) - 2; if (room < 4) room = 4;
        cut(c, sizeof c, app, room);
        char line[700]; fit(line, sizeof line, c, hw - u8len(t)); snapf(head, sizeof head, "%s%s", line, t);
        addline(head, A_GREY); ls[nl - 1].hdr = 1;
        if (*x->sum) wrap(x->sum, w, 2, A_BOLD);
        if (*x->body) wrap(x->body, w, 3, 0);
        if (i) { addline("", 0); ls[nl - 1].ent = -1; }
    }
}
static int list_h(void) { return H - 4; }   /* rows 1..H-4: list, H-3: gap, H-2: Clear All */
static void clamp_top(void) {
    int mx = nl - list_h(); if (mx < 0) mx = 0;
    if (top > mx) top = mx;
    if (top < 0) top = 0;
}

static const char *BTN = " Clear All ";
static const char *DND_ON = " [x] Do Not Disturb ", *DND_OFF = " [ ] Do Not Disturb ";
static int dnd_x(void) { return 2; }
static int dnd_w(void) { return u8len(DND_ON); }
static void dnd_read(void) { dnd = access(dndf, F_OK) == 0; }
static int x_col(void) { return W - 3; }
static int btn_x(void) { return W - 2 - u8len(BTN); }
static void draw(void) {
    char title[48]; if (nn) snapf(title, sizeof title, " Notifications · %d ", nn); else snapf(title, sizeof title, " Notifications ");
    clr(); frame(title, " scroll  d dnd  c clear  q quit ");
    /* bottom row, always there: DND toggle on the left, Clear All on the right */
    put(H - 2, dnd_x(), dnd ? DND_ON : DND_OFF, dnd_hover ? A_REV : dnd ? A_BOLD : 0);
    put(H - 2, btn_x(), BTN, !nn ? A_GREY : btn_hover ? A_REV : A_BOLD);
    if (!nn) {
        const char *e = dnd ? "No notifications · Do Not Disturb is on" : "No notifications";
        put((H - 2) / 2, (W - u8len(e)) / 2, e, A_GREY);
        flush(); return;
    }
    clamp_top();
    for (int y = 0; y < list_h() && top + y < nl; y++) {
        Line *l = &ls[top + y];
        putn(1 + y, 2, l->s, l->a, W - 4);
        if (l->hdr) put(1 + y, x_col(), "×", x_hover == l->ent ? A_REV | A_BOLD : A_GREY);   /* remove this one */
    }
    if (nl > list_h()) {   /* scrollbar on the right edge */
        int lh = list_h(), th = lh * lh / nl; if (th < 1) th = 1;
        int ty = (lh - th) * top / (nl - lh);
        for (int y = 0; y < th; y++) put(1 + ty + y, W - 1, "┃", A_GREY);
    }
    flush();
}

static void tell_bar(void) { free(RUN(0, 2000, NULL, "pkill", "-USR2", "-x", "litebar")); }
static void mark_read(void) {
    char b[32]; snapf(b, sizeof b, "%lld\n", (long long)time(NULL)); spit(seen, b);
    tell_bar();
}
static void remove_one(int ent) {   /* rewrite the file without entry ent */
    if (ent < 0 || ent >= nn) return;
    Str b = {0};
    for (int i = 0; i < nn; i++) if (i != ent) sprintf_(&b, "%lld\t%s\t%s\t%s\n", ns[i].t, ns[i].app, ns[i].sum, ns[i].body);
    spit(path, b.s ? b.s : ""); free(b.s);
    int keep = top; load(); build(); top = keep; x_hover = -1; tell_bar();
}
static void dnd_toggle(void) {
    if (dnd) unlink(dndf); else spit(dndf, "1\n");
    dnd_read(); tell_bar();
}
static void clear_all(void) {
    spit(path, "");
    load(); build(); top = 0; mark_read();
}

int main(void) {
    setenv("LC_ALL", "C.UTF-8", 0);
    const char *h = getenv("HOME"); if (!h) h = "/tmp";
    snapf(path, sizeof path, "%s/.local/state/lite/notifications.tsv", h);
    snapf(seen, sizeof seen, "%s/.local/state/lite/notifications.seen", h);
    snapf(dndf, sizeof dndf, "%s/.local/state/lite/dnd", h);
    tui_begin(2);   /* mouse incl. motion (button hover) */
    load(); build(); mark_read(); dnd_read();
    free(RUN(0, 2000, NULL, "pkill", "--signal", "RTMIN+1", "-x", "litebar"));   /* opening the panel clears the pop-ups on screen */
    for (;;) {
        draw();
        int k = tui_key(2000);
        if (k == K_NONE || k == K_RESIZE) {   /* new notifications while open: reload */
            struct stat st; time_t m = stat(path, &st) ? 0 : st.st_mtime;
            if (m != loaded_mtime || k == K_RESIZE) { load(); build(); if (k == K_NONE) mark_read(); }
            continue;
        }
        if (k == 'q' || k == K_ESC) return 0;
        else if (k == 'j' || k == K_DOWN) top++;
        else if (k == 'k' || k == K_UP) top--;
        else if (k == K_PGDN || k == ' ') top += list_h();
        else if (k == K_PGUP) top -= list_h();
        else if (k == 'g' || k == K_HOME) top = 0;
        else if (k == 'G' || k == K_END) top = nl;
        else if (k == 'c' && nn) clear_all();
        else if (k == 'd') dnd_toggle();
        else if (k == K_MOUSE) {
            int b = m_btn & ~(4 | 8 | 16 | 32);   /* drop modifier + motion bits */
            if (b == 64) top -= 3;          /* wheel up */
            else if (b == 65) top += 3;     /* wheel down */
            else {
                int click = b == 0 && m_press && !(m_btn & 32);
                int on = nn && m_y == H - 2 && m_x >= btn_x() && m_x < btn_x() + u8len(BTN);
                btn_hover = on;
                if (on && click) { clear_all(); continue; }
                int don = m_y == H - 2 && m_x >= dnd_x() && m_x < dnd_x() + dnd_w();
                dnd_hover = don;
                if (don && click) { dnd_toggle(); continue; }
                /* × of an entry: its header line, a little target around the glyph */
                int li = top + m_y - 1, xe = -1;
                if (m_y >= 1 && m_y <= list_h() && li < nl && ls[li].hdr && m_x >= x_col() - 1 && m_x <= x_col() + 1) xe = ls[li].ent;
                x_hover = xe;
                if (xe >= 0 && click) remove_one(xe);
            }
        }
    }
}
