/* bt-tui: black & white Bluetooth manager for the lite bar (C rewrite 2026-11-29).
 * Device list comes from one BlueZ D-Bus call (busctl) instead of one bluetoothctl per device; actions use bluetoothctl.
 * Keys: j/k move · Enter/l connect or disconnect · s scan for new devices · x forget · b Bluetooth on/off · q quit */
#include "lt.h"

typedef struct { char path[128], mac[32], name[128], icon[64]; int connected, paired, batt; } Dev;
static Dev devs[128]; static int nd, sel, off, on = 1, busy = 1, scanning;
static char msg[256];
static Job list_job, scan_job;

static void start_list(void) {
    busy = 1;
    JOB(&list_job, "busctl", "--json=short", "call", "org.bluez", "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects");
}
/* path: data / 0 / OBJPATH / IFACE / PROP / data */
typedef struct { Dev d[128]; int n, on; } Acc;
static Dev *dev_for(Acc *a, const char *p) {
    for (int i = 0; i < a->n; i++) if (!strcmp(a->d[i].path, p)) return &a->d[i];
    if (a->n >= 128) return NULL;
    Dev *d = &a->d[a->n++]; memset(d, 0, sizeof *d); d->batt = -1; snapf(d->path, sizeof d->path, "%s", p); return d;
}
static void list_cb(void *ctx, char path[][128], int dep, const char *v, int s) {
    Acc *a = ctx; (void)s;
    if (dep != 6 || strcmp(path[5], "data")) return;
    const char *iface = path[3], *prop = path[4];
    if (!strcmp(iface, "org.bluez.Adapter1") && !strcmp(prop, "Powered")) { if (!strcmp(v, "true")) a->on = 1; return; }
    if (!strcmp(iface, "org.bluez.Device1")) {
        Dev *d = dev_for(a, path[2]); if (!d) return;
        if (!strcmp(prop, "Address")) snapf(d->mac, sizeof d->mac, "%s", v);
        else if (!strcmp(prop, "Alias")) snapf(d->name, sizeof d->name, "%s", v);
        else if (!strcmp(prop, "Icon")) snapf(d->icon, sizeof d->icon, "%s", v);
        else if (!strcmp(prop, "Connected")) d->connected = !strcmp(v, "true");
        else if (!strcmp(prop, "Paired")) d->paired = !strcmp(v, "true");
    } else if (!strcmp(iface, "org.bluez.Battery1") && !strcmp(prop, "Percentage")) {
        Dev *d = dev_for(a, path[2]); if (d) d->batt = atoi(v);
    }
}
static int cmp(const void *x, const void *y) {
    const Dev *a = x, *b = y;
    if (a->connected != b->connected) return b->connected - a->connected;
    if (a->paired != b->paired) return b->paired - a->paired;
    return strcasecmp(a->name, b->name);
}
static void parse_list(void) {
    static Acc a; a.n = 0; a.on = 0;
    json_walk(list_job.out.s, list_cb, &a);
    char cur[32] = ""; if (nd && sel < nd) snapf(cur, sizeof cur, "%s", devs[sel].mac);
    on = a.on; nd = 0;
    if (on) for (int i = 0; i < a.n; i++) if (a.d[i].mac[0]) devs[nd++] = a.d[i];   /* drops Battery1-only leftovers */
    qsort(devs, nd, sizeof(Dev), cmp);
    sel = 0; for (int i = 0; i < nd; i++) if (!strcmp(devs[i].mac, cur)) sel = i;
    busy = 0;
}
static void refresh_now(void) {   /* synchronous refresh after an action */
    while (list_job.active) tui_key(100);
    start_list(); while (list_job.active) tui_key(100);
    if (list_job.done) { list_job.done = 0; parse_list(); }
}
static const char *icon(const char *i) {
    static const char *m[][2] = { { "audio-headset", "󰋋" }, { "audio-headphones", "󰋋" }, { "audio-card", "󰓃" }, { "input-mouse", "󰍽" },
        { "input-keyboard", "󰌌" }, { "phone", "󰏲" }, { "input-gaming", "󰊴" }, { "computer", "󰌢" } };
    for (size_t k = 0; k < sizeof m / sizeof *m; k++) if (!strcmp(i, m[k][0])) return m[k][1];
    return "󰂯";
}

static void draw(void) {
    clr();
    const char *hint = " ⏎ connect  s scan  x forget  b on/off  q quit ";
    if (u8len(hint) > W - 4) hint = " ⏎ connect  s scan  b on/off  q ";
    frame(on ? " Bluetooth " : " Bluetooth (off) ", hint);
    int top = 1, rows = H - 3, inner = W - 2;
    if (!on) put(top + 1, 3, "Bluetooth is off. Press b to turn it on.", A_GREY);
    else {
        if (sel < off) off = sel;
        if (sel >= off + rows) off = sel - rows + 1;
        for (int i = 0; i < rows && i + off < nd; i++) {
            Dev *d = &devs[i + off];
            char right[64]; if (d->batt >= 0) snapf(right, sizeof right, "%d%% %s", d->batt, icon(d->icon)); else snapf(right, sizeof right, "%s", icon(d->icon));
            int rl = u8len(right);
            char name[256]; cut(name, sizeof name, d->name, inner - rl - 6);
            char left[300]; snapf(left, sizeof left, " %s %s", d->connected ? "●" : d->paired ? "·" : " ", name);
            int w = inner - rl - 1; if (w < u8len(left)) w = u8len(left);
            char padl[400]; fit(padl, sizeof padl, left, w);
            char line[600]; snapf(line, sizeof line, "%s%s ", padl, right);
            putn(top + i, 1, line, i + off == sel ? A_REV : d->connected ? A_BOLD : 0, inner);
        }
        if (!nd) put(top + 1, 3, busy ? "loading…" : "no devices yet. Press s to scan.", A_GREY);
    }
    const char *st = scanning ? "scanning for devices…" : msg;
    if (*st) putn(H - 2, 2, st, A_GREY, inner - 2);
    flush();
}
static int bt(int timeout, char *const argv[]) { int rc; char *o = run_argv(argv, 1, timeout, &rc); int already = strstr(o, "AlreadyExists") != NULL; free(o); return rc == 0 ? 0 : already ? 2 : 1; }
#define BT(to, ...) bt(to, (char *const[]){ "bluetoothctl", __VA_ARGS__, NULL })

static void toggle(void) {
    if (!nd) return;
    Dev d = devs[sel];
    if (d.connected) {
        snapf(msg, sizeof msg, "disconnecting %s…", d.name); draw();
        snapf(msg, sizeof msg, "%s", BT(20000, "disconnect", d.mac) ? "could not disconnect" : "disconnected");
    } else {
        if (!d.paired) {
            snapf(msg, sizeof msg, "pairing %s…", d.name); draw();
            if (BT(40000, "pair", d.mac) == 1) { snapf(msg, sizeof msg, "pairing failed (is the device in pairing mode?)"); refresh_now(); return; }
            BT(20000, "trust", d.mac);
        }
        snapf(msg, sizeof msg, "connecting %s…", d.name); draw();
        snapf(msg, sizeof msg, "%s", BT(40000, "connect", d.mac) ? "could not connect (is it on and nearby?)" : "connected");
    }
    refresh_now();
}
static void forget(void) {
    if (!nd) return;
    Dev d = devs[sel];
    snapf(msg, sizeof msg, "forget %s? (y/n)", d.name); draw();
    int k; do k = tui_key(-1); while (k == K_JOB || k == K_RESIZE || k == K_NONE);
    if (k == 'y' || k == 'Y') { snapf(msg, sizeof msg, "%s", BT(20000, "remove", d.mac) ? "could not remove" : "forgotten"); refresh_now(); }
    else msg[0] = 0;
}
static void power(void) {
    snapf(msg, sizeof msg, "turning Bluetooth %s", on ? "off…" : "on…"); draw();
    BT(20000, "power", on ? "off" : "on"); sleep_ms(500);
    msg[0] = 0; refresh_now();
}

int main(void) {
    setenv("LC_ALL", "C.UTF-8", 0);
    tui_begin(0);
    start_list();
    long long last = now_ms();
    for (;;) {
        draw();
        int k = tui_key(500);
        if (list_job.done) { list_job.done = 0; parse_list(); last = now_ms(); }
        if (scan_job.done) { scan_job.done = 0; scanning = 0; snapf(msg, sizeof msg, "scan done"); start_list(); }
        if (k == K_NONE || k == K_JOB) {
            /* refresh every 5 s, every 2 s while scanning so new devices show up live */
            if (now_ms() - last > (scanning ? 2000 : 5000) && !list_job.active) { last = now_ms(); start_list(); }
            continue;
        }
        if (k == 'q' || k == K_ESC) { jobs_kill(); return 0; }
        else if (k == 'j' || k == K_DOWN) sel = nd ? (sel + 1 < nd ? sel + 1 : nd - 1) : 0;
        else if (k == 'k' || k == K_UP) sel = sel > 0 ? sel - 1 : 0;
        else if (k == 'l' || k == K_ENTER || k == K_RIGHT) toggle();
        else if (k == 's' && !scanning && on) { scanning = 1; JOB(&scan_job, "bluetoothctl", "--timeout", "10", "scan", "on"); }
        else if (k == 'x') forget();
        else if (k == 'b') power();
    }
}
