/* sound-tui: black & white sound panel for the lite bar (C rewrite 2026-11-29). Uses wpctl (PipeWire).
 * Volumes come from `wpctl status` itself (one call instead of one get-volume per device). Hides EasyEffects' devices.
 * Keys: j/k move · h/l or -/+ volume · m mute · Enter use this device · q quit */
#include "lt.h"

typedef struct { char id[16], name[160]; int def, vol, muted, out; } Dev;
static Dev outs[32], ins[32]; static int no, ni, sel, loaded;
static char msg[256];
/* rows: header Output, outs, spacer, header Input, ins. items = selectable devices in that order */
static Dev *item(int i) { return i < no ? &outs[i] : i < no + ni ? &ins[i - no] : NULL; }
static int nitems(void) { return no + ni; }

static void nicename(const char *n, int out, char *dst, size_t dn) {
    if (!strcmp(n, "echo-cancel-source")) { snapf(dst, dn, "Laptop mic (echo cancelled)"); return; }
    if (!strcmp(n, "Built-in Audio Analog Stereo")) { snapf(dst, dn, "%s", out ? "Laptop speakers" : "Laptop mic (raw)"); return; }
    if (starts(n, "bluez_input.")) {
        char mac[64]; snapf(mac, sizeof mac, "%s", n + 12); char *d = strchr(mac, '.'); if (d) *d = 0;
        char *o = RUN(0, 3000, NULL, "bluetoothctl", "info", mac), *a = strstr(o, "Alias: ");
        if (a) { a += 7; char *e = strchr(a, '\n'); if (e) *e = 0; snapf(dst, dn, "%s mic", trim(a)); }
        else snapf(dst, dn, "Bluetooth mic");
        free(o); return;
    }
    snapf(dst, dn, "%s", n);
}
static void load(void) {
    char *st = RUN(0, 5000, NULL, "wpctl", "status");
    char *v = strstr(st, "\nVideo"); if (v) *v = 0;
    no = ni = 0; int sec = 0;   /* 1 out, 2 in, 3 filter */
    char *s = st, *line;
    while ((line = strsep(&s, "\n"))) {
        /* strip the tree drawing (│├└─) and spaces from both ends */
        for (;;) { if (*line == ' ') line++; else if (starts(line, "│") || starts(line, "├") || starts(line, "└") || starts(line, "─")) line += 3; else break; }
        char *e = line + strlen(line);
        for (;;) { if (e > line && e[-1] == ' ') e--; else if (e - line >= 3 && (!strncmp(e - 3, "│", 3) || !strncmp(e - 3, "─", 3))) e -= 3; else break; }
        *e = 0;
        if (starts(line, "Sinks:")) { sec = 1; continue; }
        if (starts(line, "Sources:")) { sec = 2; continue; }
        if (starts(line, "Filters:")) { sec = 3; continue; }
        if (starts(line, "Devices:") || starts(line, "Streams:")) { sec = 0; continue; }
        if (!sec) continue;
        int star = 0; char *p = line;
        if (*p == '*') { star = 1; p++; }
        while (*p == ' ') p++;
        if (!isdigit((unsigned char)*p)) continue;
        char *idp = p; while (isdigit((unsigned char)*p)) p++;
        if (*p != '.') continue;
        *p++ = 0; while (*p == ' ') p++;
        if (!*p) continue;
        char *name = p, *tag = "";
        if (e > p && e[-1] == ']') { char *b = strchr(p + 1, '['); if (b) { tag = b; *b = 0; } }
        name = trim(name);
        if (strstr(name, "Easy Effects") || starts(name, "capture.") || starts(name, "echo-cancel-sink") || starts(name, "- ")) continue;
        int out = sec == 1;
        if (sec == 3) { if (strstr(tag, "Audio/Source")) out = 0; else if (strstr(tag, "Audio/Sink")) out = 1; else continue; }
        Dev d = {0}; snapf(d.id, sizeof d.id, "%s", idp); d.def = star; d.out = out;
        char *vv = strstr(tag, "vol: "), *vtxt = NULL;
        if (vv) { d.vol = (int)(atof(vv + 5) * 100 + 0.5); d.muted = strstr(tag, "MUTED") != NULL; }
        else {   /* filters don't show their volume in the status tree */
            vtxt = RUN(0, 5000, NULL, "wpctl", "get-volume", idp);
            char *q = strpbrk(vtxt, "0123456789"); d.vol = q ? (int)(atof(q) * 100 + 0.5) : 0; d.muted = strstr(vtxt, "MUTED") != NULL;
            free(vtxt);
        }
        nicename(name, out, d.name, sizeof d.name);
        if (out && no < 32) outs[no++] = d; else if (!out && ni < 32) ins[ni++] = d;
    }
    free(st);
    if (sel >= nitems()) sel = nitems() ? nitems() - 1 : 0;
    loaded = 1;
}
static void row(int y, Dev *d, int on) {
    int inner = W - 2, bw = 10, n = d->muted ? 0 : (int)(d->vol / 100.0 * bw + 0.5); if (n > bw) n = bw;
    char pct[16]; if (d->muted) snapf(pct, sizeof pct, "muted"); else snapf(pct, sizeof pct, "%d%%", d->vol);
    Str r = {0}; sprintf_(&r, "%5s ", pct); rep(&r, "■", n); rep(&r, "·", bw - n);
    int rl = u8len(r.s);
    char name[256]; cut(name, sizeof name, d->name, inner - rl - 6);
    char left[300]; snapf(left, sizeof left, " %s %s", d->def ? "●" : " ", name);
    int w = inner - rl - 1; if (w < u8len(left)) w = u8len(left);
    char padl[400]; fit(padl, sizeof padl, left, w);
    char line[700]; snapf(line, sizeof line, "%s%s ", padl, r.s); free(r.s);
    putn(y, 1, line, on ? A_REV : d->def ? A_BOLD : 0, inner);
}
static void draw(void) {
    clr(); frame(" Sound ", " h/l volume  m mute  ⏎ use  q quit ");
    if (!loaded) { put(2, 3, "loading…", A_GREY); flush(); return; }
    int y = 1;
    put(y++, 2, "Output", A_GREY | A_BOLD);
    for (int i = 0; i < no && y < H - 2; i++) row(y++, &outs[i], sel == i);
    y++;
    if (y < H - 2) put(y++, 2, "Input", A_GREY | A_BOLD);
    for (int i = 0; i < ni && y < H - 2; i++) row(y++, &ins[i], sel == no + i);
    if (msg[0]) putn(H - 2, 2, msg, A_GREY, W - 4);
    flush();
}
static void vol(int delta) {
    Dev *d = item(sel); if (!d) return;
    char amt[16]; snapf(amt, sizeof amt, "%d%%%c", abs(delta), delta > 0 ? '+' : '-');
    free(RUN(0, 5000, NULL, "wpctl", "set-volume", "-l", d->out ? "1.5" : "1.0", d->id, amt));
    load();
}

int main(void) {
    setenv("LC_ALL", "C.UTF-8", 0);
    tui_begin(0);
    draw();   /* frame first, then the data */
    load();
    for (int i = 0; i < no; i++) if (outs[i].def) sel = i;   /* start on the output in use */
    for (;;) {
        draw();
        int k = tui_key(1000);
        if (k == K_NONE) { load(); continue; }
        Dev *d = item(sel);
        if (k == 'q' || k == K_ESC) return 0;
        else if (k == 'j' || k == K_DOWN) sel = sel + 1 < nitems() ? sel + 1 : sel;
        else if (k == 'k' || k == K_UP) sel = sel > 0 ? sel - 1 : 0;
        else if (k == 'l' || k == '+' || k == '=' || k == K_RIGHT) vol(5);
        else if (k == 'h' || k == '-' || k == '_' || k == K_LEFT) vol(-5);
        else if (k == 'm' && d) { free(RUN(0, 5000, NULL, "wpctl", "set-mute", d->id, "toggle")); load(); }
        else if (k == K_ENTER && d) {
            free(RUN(0, 5000, NULL, "wpctl", "set-default", d->id));
            snapf(msg, sizeof msg, "using %s", d->name); sleep_ms(200); load();
        }
    }
}
