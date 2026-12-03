/* vpn-tui: black & white Proton VPN for the lite bar (replaces the Proton VPN GTK app, 2026-12-03).
 * State comes from vpn-state (Proton's own Python library, read only); actions run the protonvpn CLI,
 * so sign-in, servers and the NetworkManager connection work exactly like Proton's apps. The VPN keeps
 * running after this closes. Keys: j/k or arrows move · Enter/l choose · c connect · d disconnect ·
 * r refresh · q/Esc quit */
#include "lt.h"

enum { R_CONNECT, R_DISCONNECT, R_COUNTRY, R_KS, R_AUTO, R_IPV6, R_SIGNIN, R_SIGNOUT, R_INFO, R_HEAD };
typedef struct { int kind; char label[96], right[48], code[8]; } Row;
static Row rows[160]; static int nr, sel, off;

static int logged = -1, tier, have_error;
static char account[96], status[32] = "", server[48], country[64], city[64], load[8], proto[24], ks[16], ipv6[8], autoc[8];
static char msg[256] = "loading…", busy_text[96];
static Job state_job, act_job, nm_job;
static char nm_seen[256];

static const char *state_cmd(void) {
    static char p[512]; const char *h = getenv("HOME");
    snapf(p, sizeof p, "%s/.local/bin/vpn-state", h ? h : "");
    return access(p, X_OK) ? "vpn-state" : p;
}
static void refresh(void) { JOB(&state_job, (char *)state_cmd()); }

static int fields(char *line, char *f[], int max) {
    int n = 0; char *t;
    while (n < max && (t = strsep(&line, "\t"))) f[n++] = t;
    return n;
}
static void add(int kind, const char *label, const char *right, const char *code) {
    if (nr >= (int)(sizeof rows / sizeof *rows)) return;
    Row *r = &rows[nr++]; r->kind = kind;
    snapf(r->label, sizeof r->label, "%s", label); snapf(r->right, sizeof r->right, "%s", right ? right : "");
    snapf(r->code, sizeof r->code, "%s", code ? code : "");
}
static int selectable(int i) { return i >= 0 && i < nr && rows[i].kind != R_INFO && rows[i].kind != R_HEAD; }

static void parse_state(void) {
    int keep_kind = nr && sel < nr ? rows[sel].kind : -1; char keep_code[8] = "";
    if (nr && sel < nr) snapf(keep_code, sizeof keep_code, "%s", rows[sel].code);
    char codes[40][8], names[40][64], nsrv[40][8], loads[40][8]; int nc = 0;
    server[0] = country[0] = city[0] = load[0] = proto[0] = 0; have_error = 0; logged = 0;
    char *s = state_job.out.s, *line, *f[8];
    while ((line = strsep(&s, "\n"))) {
        int k = fields(line, f, 8); if (k < 2) continue;
        if (!strcmp(f[0], "login")) logged = atoi(f[1]);
        else if (!strcmp(f[0], "account")) snapf(account, sizeof account, "%s", f[1]);
        else if (!strcmp(f[0], "tier")) tier = atoi(f[1]);
        else if (!strcmp(f[0], "status")) snapf(status, sizeof status, "%s", f[1]);
        else if (!strcmp(f[0], "ks")) snapf(ks, sizeof ks, "%s", f[1]);
        else if (!strcmp(f[0], "auto")) snapf(autoc, sizeof autoc, "%s", f[1]);
        else if (!strcmp(f[0], "ipv6")) snapf(ipv6, sizeof ipv6, "%s", f[1]);
        else if (!strcmp(f[0], "server") && k >= 6) {
            snapf(server, sizeof server, "%s", f[1]); snapf(country, sizeof country, "%s", f[2]);
            snapf(city, sizeof city, "%s", f[3]); snapf(load, sizeof load, "%s", f[4]); snapf(proto, sizeof proto, "%s", f[5]);
        } else if (!strcmp(f[0], "country") && k >= 5 && nc < 40) {
            snapf(codes[nc], 8, "%s", f[1]); snapf(names[nc], 64, "%s", f[2]);
            snapf(nsrv[nc], 8, "%s", f[3]); snapf(loads[nc], 8, "%s", f[4]); nc++;
        } else if (!strcmp(f[0], "error")) { have_error = 1; snapf(msg, sizeof msg, "%s", f[1]); }
    }
    nr = 0;
    if (!logged) {
        if (!have_error) add(R_SIGNIN, "Sign in", "", "");
    } else {
        int on = !strcmp(status, "Connected") || !strcmp(status, "Connecting");
        if (on) add(R_DISCONNECT, "Disconnect", "", "");
        add(R_CONNECT, on ? "Change server (fastest)" : "Connect (fastest)", "", "");
        if (tier > 0) {
            add(R_HEAD, "", "", "");
            for (int i = 0; i < nc; i++) {
                char r[48]; snapf(r, sizeof r, "%3s%%  %4s", loads[i], nsrv[i]);
                add(R_COUNTRY, names[i], r, codes[i]);
            }
        } else if (nc) {
            Str t = {0}; sputs(&t, "free servers in");
            for (int i = 0; i < nc; i++) { sputs(&t, " "); sputs(&t, codes[i]); }
            add(R_INFO, t.s, "", ""); free(t.s);
        }
        add(R_HEAD, "", "", "");
        add(R_AUTO, "Connect at login", autoc, "");
        add(R_KS, "Kill switch", ks, "");
        add(R_IPV6, "IPv6", ipv6, "");
        add(R_SIGNOUT, "Sign out", account, "");
    }
    sel = 0;
    for (int i = 0; i < nr; i++) if (rows[i].kind == keep_kind && !strcmp(rows[i].code, keep_code)) { sel = i; break; }
    while (sel < nr && !selectable(sel)) sel++;
    if (sel >= nr) sel = 0;
    if (!strcmp(msg, "loading…") || !strcmp(msg, "refreshing…")) msg[0] = 0;
    if (!act_job.active) busy_text[0] = 0;   /* keep "Connecting…" until the new state is in */
}

static void draw(const char *prompt_line, int curx) {
    clr(); frame(" VPN ", " ⏎ choose  c connect  d off  q quit ");
    int inner = W - 2;
    char l[256];
    if (logged < 0) put(2, 3, "loading…", A_GREY);
    else if (!logged) put(2, 3, have_error ? "Proton VPN isn't working" : "○ Not signed in", A_GREY);
    else {
        int on = !strcmp(status, "Connected");
        const char *word = busy_text[0] ? busy_text : status[0] ? status : "…";
        snapf(l, sizeof l, "%s %s", on ? "●" : busy_text[0] || !strcmp(status, "Connecting") ? "◌" : "○", word);
        put(2, 3, l, on ? A_BOLD : A_GREY);
        if (server[0]) {
            snapf(l, sizeof l, "%s · %s%s%s", server, city, city[0] ? ", " : "", country); putn(3, 5, l, 0, inner - 5);
            snapf(l, sizeof l, "load %s%% · %s", load, proto); putn(4, 5, l, A_GREY, inner - 5);
        } else if (!strcmp(ks, "always")) putn(3, 5, "internet blocked until you connect", A_GREY, inner - 5);
        else putn(3, 5, tier ? "Plus plan" : "free plan", A_GREY, inner - 5);
    }
    int top = 6, nrows = H - 2 - top;
    if (sel < off) off = sel;
    if (sel >= off + nrows) off = sel - nrows + 1;
    for (int i = 0; i < nrows && i + off < nr; i++) {
        Row *r = &rows[i + off];
        if (r->kind == R_HEAD) continue;
        if (r->kind == R_INFO) { putn(top + i, 3, r->label, A_GREY, inner - 3); continue; }
        int rl = u8len(r->right);
        char name[128]; cut(name, sizeof name, r->label, inner - rl - 5);
        char left[160]; snapf(left, sizeof left, "  %s", name);
        char padl[300]; fit(padl, sizeof padl, left, inner - rl - 1 > u8len(left) ? inner - rl - 1 : u8len(left));
        snapf(l, sizeof l, "%s%s ", padl, r->right);
        putn(top + i, 1, l, i + off == sel ? A_REV : 0, inner);
    }
    if (prompt_line) { putn(H - 2, 2, prompt_line, 0, W - 4); cursor(H - 2, curx < W - 2 ? curx : W - 2); }
    else { cursor(-1, -1); if (msg[0]) putn(H - 2, 2, msg, A_GREY, inner - 2); }
    flush();
}

static int prompt(const char *title, char *buf, size_t bn) {   /* one line of text at the bottom */
    buf[0] = 0;
    for (;;) {
        char l[400]; snapf(l, sizeof l, "%s %s", title, buf);
        draw(l, 2 + u8len(l));
        int k = tui_key(-1);
        if (k == K_ENTER) return buf[0] != 0;
        if (k == K_ESC) return 0;
        if (k == K_BS || k == 127) { size_t n = strlen(buf); while (n && ((unsigned char)buf[n - 1] & 0xC0) == 0x80) n--; if (n) n--; buf[n] = 0; }
        else if (k >= 32 && k < K_UP) { char e[5]; int n = u8enc(k, e); size_t m = strlen(buf); if (m + n < bn) { memcpy(buf + m, e, n); buf[m + n] = 0; } }
    }
}

/* run a protonvpn command in the background, keep drawing meanwhile */
static void act(const char *doing, const char *cmd) {
    if (act_job.active) { snapf(msg, sizeof msg, "busy, wait a moment"); return; }
    snapf(busy_text, sizeof busy_text, "%s", doing); msg[0] = 0;
    char full[512]; snapf(full, sizeof full, "%s 2>&1", cmd);
    JOB(&act_job, "sh", "-c", full);
}
static void act_done(void) {
    char *t = trim(act_job.out.s), *last = NULL, *line;
    for (char *s = t; (line = strsep(&s, "\n"));) { line = trim(line); if (*line && !strstr(line, "backend not found")) last = line; }
    if (act_job.rc && last && strstr(last, "connectivity") && !strcmp(ks, "always") && strstr(busy_text, "Disconnect"))
        snapf(msg, sizeof msg, "off · internet blocked (kill switch: always)");   /* the CLI checks the net after, which the kill switch blocks */
    else if (act_job.rc) snapf(msg, sizeof msg, "%s", last ? last : "failed");
    else msg[0] = 0;
    refresh();
}

static void sign_in(void) {   /* password and 2FA are asked by the CLI itself, right here in the terminal */
    char user[128];
    if (!prompt("username:", user, sizeof user)) return;
    tui_end();
    printf("\n"); fflush(stdout);
    pid_t p = fork();
    if (p == 0) { execlp("protonvpn", "protonvpn", "signin", user, (char *)NULL); _exit(127); }
    int st; if (p > 0) while (waitpid(p, &st, 0) < 0 && errno == EINTR);
    tui_begin(0);
    logged = -1; snapf(msg, sizeof msg, "loading…"); refresh();
}

static void choose(void) {
    if (!selectable(sel)) return;
    Row *r = &rows[sel]; char cmd[128];
    switch (r->kind) {
    case R_CONNECT: act("Connecting…", "protonvpn connect"); break;
    case R_DISCONNECT: act("Disconnecting…", "protonvpn disconnect"); break;
    case R_COUNTRY:
        snapf(cmd, sizeof cmd, "protonvpn connect --country %s", r->code);
        { char d[96]; snapf(d, sizeof d, "Connecting to %s…", r->label); act(d, cmd); } break;
    case R_KS: {   /* off → on → always (always = blocks the internet whenever the VPN is off, even at boot) */
        const char *next = !strcmp(ks, "off") ? "on" : !strcmp(ks, "on") ? "always" : "off";
        snapf(cmd, sizeof cmd, "\"%s\" ks %s", state_cmd(), next);
        act("Saving…", cmd); break; }
    case R_AUTO: {   /* a flag file read by ~/.local/bin/vpn-autoconnect (started from hyprland.lua) */
        char f[512]; const char *h = getenv("HOME");
        snapf(f, sizeof f, "%s/.config/lite/vpn-autoconnect", h ? h : "");
        if (!strcmp(autoc, "on")) { unlink(f); snapf(autoc, sizeof autoc, "off"); }
        else { int fd = open(f, O_CREAT | O_WRONLY, 0644); if (fd >= 0) close(fd); snapf(autoc, sizeof autoc, "on"); }
        snapf(rows[sel].right, sizeof rows[sel].right, "%s", autoc);
        snapf(msg, sizeof msg, "%s", !strcmp(autoc, "on") ? "connects after you unlock at login" : "won't connect at login");
        break; }
    case R_IPV6:
        snapf(cmd, sizeof cmd, "protonvpn config set ipv6 %s", strcmp(ipv6, "on") ? "on" : "off");
        act("Saving…", cmd); break;
    case R_SIGNOUT: {
        char yn[8];
        if (prompt("sign out? (y/n)", yn, sizeof yn) && (yn[0] == 'y' || yn[0] == 'Y')) act("Signing out…", "protonvpn signout");
        break; }
    case R_SIGNIN: sign_in(); break;
    }
}
static void move(int d) {
    for (int i = sel + d; i >= 0 && i < nr; i += d) if (selectable(i)) { sel = i; return; }
}

int main(void) {
    setenv("LC_ALL", "C.UTF-8", 0);
    setenv("PYTHONWARNINGS", "ignore", 0);
    tui_begin(0);
    refresh();
    long long last_nm = now_ms();
    for (;;) {
        draw(NULL, 0);
        int k = tui_key(250);
        if (state_job.done) { state_job.done = 0; parse_state(); }
        if (act_job.done) { act_job.done = 0; act_done(); }
        if (nm_job.done) {   /* cheap check: did the VPN come up / go down outside of us? then reread everything */
            nm_job.done = 0;
            char *o = trim(nm_job.out.s);
            if (strcmp(o, nm_seen)) { int first = !nm_seen[0] && logged < 0; snapf(nm_seen, sizeof nm_seen, "%s", o); if (!first && !state_job.active && !act_job.active) refresh(); }
        }
        if (now_ms() - last_nm > 3000 && !nm_job.active) {
            last_nm = now_ms();
            JOB(&nm_job, "sh", "-c", "nmcli -t -f NAME,TYPE con show --active | grep -E ':(wireguard|vpn|tun)$' ; echo .");
        }
        if (k == K_NONE || k == K_JOB || k == K_RESIZE) continue;
        if (k == 'q' || k == K_ESC) return 0;
        else if (k == 'j' || k == K_DOWN) move(1);
        else if (k == 'k' || k == K_UP) move(-1);
        else if (k == 'g' || k == K_HOME) { sel = 0; if (!selectable(sel)) move(1); }
        else if (k == 'G' || k == K_END) { sel = nr - 1; if (!selectable(sel)) move(-1); }
        else if (k == 'l' || k == K_ENTER || k == K_RIGHT) choose();
        else if (k == 'c' && logged == 1) act("Connecting…", "protonvpn connect");
        else if (k == 'd' && logged == 1) act("Disconnecting…", "protonvpn disconnect");
        else if (k == 'r' && !state_job.active) { snapf(msg, sizeof msg, "refreshing…"); refresh(); }
    }
}
