/* run-tui: Super+R "Run" box for the lite desktop (C rewrite 2026-11-29).
 * Apps only: suggestions come from installed apps (.desktop files incl. Flatpak, no terminal apps).
 * Type to filter, Enter opens the highlighted / first match, Tab completes, Up/Down pick, Esc closes. */
#include "lt.h"
#include <dirent.h>
#include <sys/stat.h>

typedef struct { char *name, *exec, *bin, *file; } App;
static App apps[2048]; static int na;
static char *hist[512]; static int nh;   /* most recent first */
static char histf[1024];

static int seen(const char *base) { for (int i = 0; i < na; i++) if (!strcmp(apps[i].file, base)) return 1; return 0; }
static int in_path(const char *b) {
    if (strchr(b, '/')) return access(b, X_OK) == 0;
    const char *p = getenv("PATH"); if (!p) return 0;
    char *c = xstrdup(p), *s = c, *d; int ok = 0;
    while (!ok && (d = strsep(&s, ":"))) { char f[2048]; snapf(f, sizeof f, "%s/%s", *d ? d : ".", b); ok = access(f, X_OK) == 0; }
    free(c); return ok;
}
static int fcmp(const void *a, const void *b) { return strcmp(*(char **)a, *(char **)b); }
static void load_dir(const char *dir) {
    DIR *d = opendir(dir); if (!d) return;
    char *names[4096]; int n = 0; struct dirent *e;
    while ((e = readdir(d)) && n < 4096) if (ends(e->d_name, ".desktop")) names[n++] = xstrdup(e->d_name);
    closedir(d);
    qsort(names, n, sizeof *names, fcmp);
    for (int i = 0; i < n; i++) {
        char path[2048]; snapf(path, sizeof path, "%s/%s", dir, names[i]);
        if (seen(names[i]) || na >= 2048) { free(names[i]); continue; }
        char *txt = slurp(path); if (!txt) { free(names[i]); continue; }
        App a = { .file = names[i] };
        apps[na] = a; na++;   /* reserve the name so later dirs skip it, even if this entry is hidden */
        char *sec = strstr(txt, "[Desktop Entry]");
        char *name = NULL, *exec = NULL, *type = NULL, *nod = NULL, *hid = NULL, *term = NULL, *tryx = NULL;
        if (sec) {
            sec += 15; char *end = strstr(sec, "\n["); if (end) *end = 0;
            char *s = sec, *l;
            while ((l = strsep(&s, "\n"))) {
                if (*l == '#') continue;
                char *eq = strchr(l, '='); if (!eq) continue;
                *eq = 0; char *k = trim(l), *v = trim(eq + 1);
#define SET(var, key) if (!strcmp(k, key) && !var) var = v;
                SET(name, "Name") SET(exec, "Exec") SET(type, "Type") SET(nod, "NoDisplay") SET(hid, "Hidden") SET(term, "Terminal") SET(tryx, "TryExec")
            }
        }
        int ok = sec && exec && *exec && (!type || !strcmp(type, "Application")) && !(nod && !strcmp(nod, "true"))
                 && !(hid && !strcmp(hid, "true")) && !(term && !strcmp(term, "true"));
        if (ok && tryx && *tryx) {
            char t[2048]; if (*tryx == '~') snapf(t, sizeof t, "%s%s", getenv("HOME"), tryx + 1); else snapf(t, sizeof t, "%s", tryx);
            ok = in_path(t);
        }
        if (ok) {
            /* drop %f %U ... field codes */
            Str x = {0};
            for (char *p = exec; *p; p++) {
                if (*p == '%' && p[1] && strchr("fFuUdDnNickvm", p[1])) { while (x.n && x.s[x.n - 1] == ' ') x.s[--x.n] = 0; p++; continue; }
                sadd(&x, p, 1);
            }
            char *ex = x.s ? x.s : xstrdup(""); char *t = trim(ex);
            /* binary = basename of the first word (quotes allowed) */
            char first[1024]; int k = 0; char q = 0;
            for (char *p = t; *p && k < 1023; p++) {
                if (q) { if (*p == q) q = 0; else first[k++] = *p; }
                else if (*p == '"' || *p == '\'') q = *p;
                else if (*p == ' ') break;
                else first[k++] = *p;
            }
            first[k] = 0; char *b = strrchr(first, '/');
            char nb[256]; snapf(nb, sizeof nb, "%.*s", (int)strlen(names[i]) - 8, names[i]);
            apps[na - 1].name = xstrdup(name ? name : nb);
            apps[na - 1].exec = xstrdup(t); apps[na - 1].bin = xstrdup(b ? b + 1 : first);
            free(ex);
        }
        free(txt);
    }
}
static int acmp(const void *a, const void *b) { return strcasecmp(((App *)a)->name, ((App *)b)->name); }
static void load_apps(void) {
    const char *h = getenv("HOME"); char d[5][1024];
    snapf(d[0], 1024, "%s/.local/share/applications", h); snapf(d[1], 1024, "/usr/share/applications");
    snapf(d[2], 1024, "/usr/local/share/applications"); snapf(d[3], 1024, "%s/.local/share/flatpak/exports/share/applications", h);
    snapf(d[4], 1024, "/var/lib/flatpak/exports/share/applications");
    for (int i = 0; i < 5; i++) load_dir(d[i]);
    int k = 0; for (int i = 0; i < na; i++) if (apps[i].name) apps[k++] = apps[i];   /* keep only usable entries */
    na = k;
    qsort(apps, na, sizeof(App), acmp);
}
static void load_hist(void) {
    char *t = slurp(histf); if (!t) return;
    char *s = t, *l, *all[512]; int n = 0;
    while ((l = strsep(&s, "\n"))) if (*trim(l) && n < 512) all[n++] = xstrdup(l);
    for (int i = n - 1; i >= 0; i--) hist[nh++] = all[i];
    free(t);
}
static void save_hist(const char *name) {
    Str o = {0}; char *keep[512]; int k = 0;
    for (int i = nh - 1; i >= 0; i--) if (strcmp(hist[i], name)) keep[k++] = hist[i];   /* oldest first */
    keep[k++] = (char *)name;
    for (int i = k > 200 ? k - 200 : 0; i < k; i++) { sputs(&o, keep[i]); sputs(&o, "\n"); }
    char dir[1024]; snapf(dir, sizeof dir, "%s", histf); char *sl = strrchr(dir, '/'); if (sl) { *sl = 0; mkdir(dir, 0755); }
    spit(histf, o.s); free(o.s);
}
static int recent_idx(const char *name) { for (int i = 0; i < nh; i++) if (!strcmp(hist[i], name)) return i; return -1; }
static int app_by_name(const char *n) { for (int i = 0; i < na; i++) if (!strcmp(apps[i].name, n)) return i; return -1; }
static int lstarts(const char *s, const char *p) { return strncasecmp(s, p, strlen(p)) == 0; }

static int ms[6], nms;
static void matches(const char *buf) {
    char word[1024]; snapf(word, sizeof word, "%s", buf); char *w = trim(word);
    nms = 0;
    if (!*w) {
        for (int i = 0; i < nh && nms < 6; i++) { int a = app_by_name(hist[i]); if (a >= 0) { int dup = 0; for (int j = 0; j < nms; j++) dup |= ms[j] == a; if (!dup) ms[nms++] = a; } }
        return;
    }
    static int st[2048], in[2048]; int ns = 0, ni = 0;
    for (int i = 0; i < na; i++) {
        if (lstarts(apps[i].name, w) || lstarts(apps[i].bin, w)) st[ns++] = i;
        else if (strcasestr(apps[i].name, w)) in[ni++] = i;
    }
    /* stable sort: recently used first (in history order), the rest keep alphabetical order */
    for (int i = 1; i < ns; i++) {
        int v = st[i], rv = recent_idx(apps[v].name), j = i - 1;
        while (j >= 0) {
            int ru = recent_idx(apps[st[j]].name);
            int gt = (ru < 0 && rv >= 0) || (ru >= 0 && rv >= 0 && ru > rv);
            if (!gt) break;
            st[j + 1] = st[j]; j--;
        }
        st[j + 1] = v;
    }
    for (int i = 0; i < ns && nms < 6; i++) ms[nms++] = st[i];
    for (int i = 0; i < ni && nms < 6; i++) ms[nms++] = in[i];
}
static void launch(const App *a) {
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        if (fork() == 0) {
            int dn = open("/dev/null", O_RDWR); dup2(dn, 0); dup2(dn, 1); dup2(dn, 2);
            if (chdir(getenv("HOME") ? getenv("HOME") : "/")) {}
            execl("/bin/sh", "sh", "-c", a->exec, (char *)NULL); _exit(127);
        }
        _exit(0);
    }
    waitpid(pid, NULL, 0);
}

/* the input line as code points */
static int cps[512], len, pos;
static void tobuf(char *o, size_t n) { size_t k = 0; for (int i = 0; i < len && k + 5 < n; i++) k += u8enc(cps[i], o + k); o[k] = 0; }
static void setbuf_(const char *s) { len = 0; for (const char *p = s; *p && len < 511; ) { int c = (unsigned char)*p, need = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0, cp = need ? c & (0x3F >> need) : c; p++; for (int i = 0; i < need && *p; i++, p++) cp = cp << 6 | (*p & 63); cps[len++] = cp; } pos = len; }

int main(void) {
    snapf(histf, sizeof histf, "%s/.local/state/run-history", getenv("HOME"));
    tui_begin(0);
    clr(); frame(" Run ", " ⏎ open  ⇥ complete  esc close "); put(1, 2, "❯ ", A_BOLD); cursor(1, 4); flush();
    load_apps(); load_hist();
    int sel = -1; char msg[256] = "";
    for (;;) {
        char buf[2048]; tobuf(buf, sizeof buf);
        matches(buf);
        if (sel >= nms) sel = nms - 1;
        clr(); frame(" Run ", " ⏎ open  ⇥ complete  esc close ");
        put(1, 2, "❯ ", A_BOLD);
        int view = pos - (W - 8); if (view < 0) view = 0;
        char vis[2048]; snapf(vis, sizeof vis, "%s", u8skip(buf, view)); putn(1, 4, vis, 0, W - 6);
        char t[2048]; snapf(t, sizeof t, "%s", buf); int nonempty = *trim(t) != 0;
        for (int i = 0; i < nms && i < H - 4; i++) {
            char l[1024], f[1024]; snapf(l, sizeof l, " %s", apps[ms[i]].name); fit(f, sizeof f, l, W - 4);
            put(3 + i, 2, f, (i == sel || (sel < 0 && i == 0 && nonempty)) ? A_REV : 0);
        }
        if (msg[0]) putn(H - 2, 2, msg, A_GREY, W - 4);
        cursor(1, 4 + pos - view);
        flush();
        int k = tui_key(-1);
        if (k == K_ESC) return 0;
        if (k == K_ENTER) {
            if (!nonempty && sel < 0) return 0;
            int a = sel >= 0 && sel < nms ? ms[sel] : nms ? ms[0] : -1;
            if (a < 0) { snapf(msg, sizeof msg, "no app called that (command-line tools: use the terminal)"); continue; }
            launch(&apps[a]); save_hist(apps[a].name); return 0;
        }
        else if (k == K_TAB) { if (nms) { setbuf_(apps[ms[sel >= 0 ? sel : 0]].name); sel = -1; } }
        else if (k == K_DOWN) { if (sel + 1 < nms) sel++; }
        else if (k == K_UP) { if (sel > -1) sel--; }
        else if (k == K_BS || k == 127) { if (pos > 0) { memmove(cps + pos - 1, cps + pos, (len - pos) * sizeof(int)); len--; pos--; sel = -1; } }
        else if (k == K_DEL) { if (pos < len) { memmove(cps + pos, cps + pos + 1, (len - pos - 1) * sizeof(int)); len--; } }
        else if (k == K_LEFT) { if (pos > 0) pos--; }
        else if (k == K_RIGHT) { if (pos < len) pos++; }
        else if (k == K_HOME || k == 1) pos = 0;
        else if (k == K_END || k == 5) pos = len;
        else if (k == 21) { len = pos = 0; sel = -1; }
        else if (k >= 32 && k != 127 && k < K_UP && len < 511) {
            memmove(cps + pos + 1, cps + pos, (len - pos) * sizeof(int)); cps[pos++] = k; len++; sel = -1; msg[0] = 0;
        }
    }
}
