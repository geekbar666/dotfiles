/* flash: flashcards in the terminal, lite look (2026-12-15).
 * flash [DECK.txt]   no argument = the decks in ~/flashcards (one is opened right away, several = pick one).
 * Deck file: one card per line, "question - answer" (split at the first " - "); blank lines and # lines skipped.
 * Indented lines under a card = its own wrong answers for multiple choice (up to 3; missing ones are taken from other cards).
 * a^2, A^T, A^-1, r^(1/n) are shown as superscripts.
 * Modes: Flashcards (up/down flip, left/right move, m mix, o order), Multiple choice (1-4), Quiz (type, Enter, y/n). */
#include "lt.h"
#include <glob.h>

#define MAXC 2000
typedef struct { char *q, *a, *w[3]; int nw; } Card;
static Card deck[MAXC]; static int nd;
static char deckname[256];

/* ---------------------------------------------------------------- loading */
static const char *supc(char c) {
    static const char *dig[] = { "⁰", "¹", "²", "³", "⁴", "⁵", "⁶", "⁷", "⁸", "⁹" };
    if (c >= '0' && c <= '9') return dig[c - '0'];
    switch (c) { case 'n': return "ⁿ"; case 'T': return "ᵀ"; case 'i': return "ⁱ"; case 'k': return "ᵏ";
                 case '-': return "⁻"; case '+': return "⁺"; case '/': return "ᐟ"; }
    return NULL;
}
static char *supify(const char *s) {   /* "A^-1" -> "A⁻¹", "r^(1/n)" -> "r¹ᐟⁿ"; anything unmappable stays as typed */
    Str o = {0};
    while (*s) {
        if (*s == '^') {
            const char *a = s + 1, *b;
            if (*a == '(') { a++; b = strchr(a, ')'); }
            else { b = a; if (*b == '-') b++; while (isalnum((unsigned char)*b)) b++; }
            int ok = b && b > a;
            for (const char *p = a; ok && p < b; p++) if (!supc(*p)) ok = 0;
            if (ok) { for (const char *p = a; p < b; p++) sputs(&o, supc(*p)); s = *b == ')' ? b + 1 : b; continue; }
        }
        sadd(&o, s, 1); s++;
    }
    sadd(&o, "", 0);
    return o.s;
}
static int load(const char *path) {
    char *t = slurp(path); if (!t) return 0;
    nd = 0;
    for (char *l = strtok(t, "\n"); l && nd < MAXC; l = strtok(NULL, "\n")) {
        int indented = *l == ' ' || *l == '\t';
        l = trim(l); if (!*l || *l == '#') continue;
        if (indented) { if (nd && deck[nd - 1].nw < 3) { Card *c = &deck[nd - 1]; c->w[c->nw++] = supify(l); } continue; }
        char *m = strstr(l, " - "); if (!m) continue;
        *m = 0;
        deck[nd].q = supify(trim(l)); deck[nd].a = supify(trim(m + 3)); deck[nd].nw = 0; nd++;
    }
    free(t);
    const char *b = strrchr(path, '/'); b = b ? b + 1 : path;
    snapf(deckname, sizeof deckname, "%s", b);
    char *dot = strrchr(deckname, '.'); if (dot) *dot = 0;
    for (char *p = deckname; *p; p++) if (*p == '-' || *p == '_') *p = ' ';
    if (*deckname) *deckname = toupper((unsigned char)*deckname);
    return nd;
}

/* ---------------------------------------------------------------- drawing helpers */
#define LMAX 64
static char wl[LMAX][1024];
static int wrap(const char *s, int w) {   /* word-wrap s into wl[], returns the line count */
    int n = 0; if (w < 4) w = 4;
    while (*s && n < LMAX) {
        while (*s == ' ') s++;
        if (!*s) break;
        const char *q = s, *sp = NULL; int cols = 0;
        while (*q && cols < w) { if (*q == ' ') sp = q; q = u8skip(q, 1); cols++; }
        const char *e = !*q || *q == ' ' || !sp ? q : sp;
        size_t len = e - s; if (len > sizeof wl[0] - 1) len = sizeof wl[0] - 1;
        memcpy(wl[n], s, len); wl[n][len] = 0; n++;
        s = e;
    }
    return n;
}
static void center(int y, const char *s, int a) { int x = (W - u8len(s)) / 2; put(y, x < 1 ? 1 : x, s, a); }
static void box(int y0, int x0, int h, int w, int a) {
    Str t = {0};
    sputs(&t, "╭"); rep(&t, "─", w - 2); sputs(&t, "╮"); put(y0, x0, t.s, a); t.n = 0;
    sputs(&t, "╰"); rep(&t, "─", w - 2); sputs(&t, "╯"); put(y0 + h - 1, x0, t.s, a);
    for (int y = y0 + 1; y < y0 + h - 1; y++) { put(y, x0, "│", a); put(y, x0 + w - 1, "│", a); }
    free(t.s);
}
static void progress(int y, int done, int total, const char *right) {   /* ━━━━──── 12 / 62 */
    char c[64]; snapf(c, sizeof c, " %d / %d%s", done, total, right ? right : "");
    int bw = W - 6 - u8len(c); if (bw < 4) bw = 4;
    int f = total ? bw * done / total : 0;
    Str t = {0}; rep(&t, "━", f); sadd(&t, "", 0); put(y, 3, t.s, 0); t.n = 0;
    rep(&t, "─", bw - f); sadd(&t, "", 0); put(y, 3 + f, t.s, A_GREY); free(t.s);
    put(y, 3 + bw, c, A_GREY);
}
static int too_small(void) {
    if (W >= 40 && H >= 14) return 0;
    clr(); center(H / 2, "Make the window bigger", A_BOLD); flush(); return 1;
}

/* ---------------------------------------------------------------- state */
enum { MENU, CARDS, MC, QUIZ, DONE };
static int mode = MENU, menu_sel;
static int ord[MAXC], ci, flipped;                  /* flashcards */
static int list[MAXC], nl, pos, right, missed[MAXC], nmiss, runmode;   /* mc + quiz runs */
static int opt[4], nopt, picked = -1;               /* mc */
static int opt_y0[4], opt_y1[4];
static char typed[1024]; static int shown;          /* quiz */
static int scroll;                                  /* done screen */

static void shuffle(int *a, int n) { for (int i = n - 1; i > 0; i--) { int j = rand() % (i + 1), t = a[i]; a[i] = a[j]; a[j] = t; } }
static void cards_order(int mix) { for (int i = 0; i < nd; i++) ord[i] = i; if (mix) shuffle(ord, nd); ci = 0; flipped = 0; }
static void mc_setup(void) {
    /* options: the answer (opt = -1), the card's own wrong answers (opt = -2 - k), then other cards' answers */
    int c = list[pos]; opt[0] = -1; nopt = 1;
    for (int k = 0; k < deck[c].nw && nopt < 4; k++) opt[nopt++] = -2 - k;
    int pool[MAXC], np = 0; for (int i = 0; i < nd; i++) if (i != c && strcmp(deck[i].a, deck[c].a)) pool[np++] = i;
    shuffle(pool, np);
    for (int i = 0; i < np && nopt < 4; i++) opt[nopt++] = pool[i];
    shuffle(opt, nopt); picked = -1;
}
static void run_start(int m, int only_missed) {
    if (only_missed) { memcpy(list, missed, sizeof(int) * nmiss); nl = nmiss; }
    else { nl = nd; for (int i = 0; i < nd; i++) list[i] = i; }
    shuffle(list, nl);
    pos = right = nmiss = 0; runmode = mode = m; typed[0] = 0; shown = 0; scroll = 0;
    if (m == MC) mc_setup();
}
static void run_next(void) {
    pos++; typed[0] = 0; shown = 0;
    if (pos >= nl) { mode = DONE; scroll = 0; return; }
    if (runmode == MC) mc_setup();
}

/* ---------------------------------------------------------------- screens */
static const char *menu_items[] = { "Flashcards", "Multiple choice", "Quiz" };
static const char *menu_desc[] = { "flip through the cards", "pick the right answer out of 4", "write it, check it, mark yourself" };

static void draw_menu(void) {
    char t[300]; snapf(t, sizeof t, " %s ", deckname);
    frame(t, " ↑↓ choose  enter start  q quit ");
    int y = H / 2 - 4;
    char n[64]; snapf(n, sizeof n, "%d cards", nd); center(y, n, A_GREY);
    for (int i = 0; i < 3; i++) {
        char l[128]; snapf(l, sizeof l, "  %d  %-17s ", i + 1, menu_items[i]);
        int x = (W - 36) / 2; if (x < 2) x = 2;
        put(y + 2 + i * 2, x, l, i == menu_sel ? A_REV | A_BOLD : A_BOLD);
        put(y + 2 + i * 2 + 1, x + 5, menu_desc[i], A_GREY);
    }
}
static void draw_cards(void) {
    char t[300]; snapf(t, sizeof t, " %s · Flashcards ", deckname);
    frame(t, " ↑↓ flip  ←→ move  m mix  o in order  esc back ");
    progress(2, ci + 1, nd, NULL);
    int bx = 3, bw = W - 6, by = 4, bh = H - 6;
    box(by, bx, bh, bw, flipped ? 0 : A_GREY);
    put(by, bx + 2, flipped ? " Answer " : " Term ", flipped ? A_BOLD : A_GREY);
    Card *c = &deck[ord[ci]];
    int n = wrap(flipped ? c->a : c->q, bw - 8);
    int y = by + (bh - n) / 2;
    for (int i = 0; i < n; i++) center(y + i, wl[i], flipped ? 0 : A_BOLD);
}
static const char *opt_text(int o) { Card *c = &deck[list[pos]]; return o == -1 ? c->a : o <= -2 ? c->w[-2 - o] : deck[o].a; }
static void draw_mc(void) {
    char t[300], r[64]; snapf(t, sizeof t, " %s · Multiple choice ", deckname);
    frame(t, picked < 0 ? " 1-4 pick  esc back " : " enter next  esc back ");
    snapf(r, sizeof r, " · %d right", right); progress(2, pos + 1, nl, r);
    Card *c = &deck[list[pos]];
    int y = 4, n = wrap(c->q, W - 8);
    for (int i = 0; i < n; i++) put(y++, 4, wl[i], A_BOLD);
    y++;
    for (int k = 0; k < nopt; k++) {
        int ok = opt[k] == -1, a = 0;
        char mark[16]; snapf(mark, sizeof mark, " %d ", k + 1);
        if (picked >= 0 && ok) { snapf(mark, sizeof mark, " ✓ "); a = A_BOLD; }
        else if (picked == k) { snapf(mark, sizeof mark, " ✗ "); a = A_GREY; }
        else if (picked >= 0) a = A_GREY;
        n = wrap(opt_text(opt[k]), W - 12);
        opt_y0[k] = y;
        put(y, 4, mark, picked >= 0 && ok ? A_REV | A_BOLD : A_REV * (picked < 0) | A_GREY * (picked >= 0));
        for (int i = 0; i < n && y < H - 2; i++) put(y++, 8, wl[i], a);
        opt_y1[k] = y; y++;
    }
    if (picked >= 0 && y < H - 1) put(H - 3 < y ? y : H - 3, 4, opt[picked] == -1 ? "Right." : "Not that one.", A_BOLD);
}
static void draw_quiz(void) {
    char t[300], r[64]; snapf(t, sizeof t, " %s · Quiz ", deckname);
    frame(t, shown ? " y got it  n missed it  esc back " : " type it (or think it)  enter check  esc back ");
    snapf(r, sizeof r, " · %d right", right); progress(2, pos + 1, nl, r);
    Card *c = &deck[list[pos]];
    int y = 4, n = wrap(c->q, W - 8);
    for (int i = 0; i < n; i++) put(y++, 4, wl[i], A_BOLD);
    y++;
    put(y++, 4, "Your answer", A_GREY);
    n = wrap(*typed ? typed : " ", W - 8);
    for (int i = 0; i < n; i++) put(y++, 4, wl[i], 0);
    if (!shown) { int ly = y - 1; cursor(ly, 4 + (*typed ? u8len(wl[n - 1]) : 0)); return; }
    cursor(-1, -1);
    y++;
    put(y++, 4, "Answer", A_BOLD);
    n = wrap(c->a, W - 8);
    for (int i = 0; i < n; i++) put(y++, 4, wl[i], 0);
}
static void draw_done(void) {
    char t[300]; snapf(t, sizeof t, " %s · %s ", deckname, runmode == MC ? "Multiple choice" : "Quiz");
    frame(t, nmiss ? " r redo missed  enter new run  ↑↓ scroll  esc back " : " enter new run  esc back ");
    char s[128]; int pct = nl ? right * 100 / nl : 0;
    snapf(s, sizeof s, "%d / %d  ·  %d%%", right, nl, pct);
    center(2, s, A_BOLD);
    center(3, pct == 100 ? "Perfect run." : pct >= 80 ? "Nearly there." : "Keep going, run it again.", A_GREY);
    if (!nmiss) return;
    put(5, 4, "Missed", A_BOLD);
    /* missed cards as wrapped rows, scrollable */
    static char rows[MAXC * 4][1024]; static int ra[MAXC * 4]; int nr = 0;
    for (int i = 0; i < nmiss && nr < MAXC * 4 - LMAX * 2; i++) {
        int n = wrap(deck[missed[i]].q, W - 8); for (int k = 0; k < n; k++) { strcpy(rows[nr], wl[k]); ra[nr++] = A_BOLD; }
        n = wrap(deck[missed[i]].a, W - 10); for (int k = 0; k < n; k++) { snapf(rows[nr], sizeof rows[0], "  %s", wl[k]); ra[nr++] = A_GREY; }
        rows[nr][0] = 0; ra[nr++] = 0;
    }
    int vis = H - 8; if (scroll > nr - vis) scroll = nr - vis; if (scroll < 0) scroll = 0;
    for (int i = 0; i < vis && scroll + i < nr; i++) put(6 + i, 4, rows[scroll + i], ra[scroll + i]);
}

/* ---------------------------------------------------------------- deck picker (several decks in ~/flashcards) */
static char *pick_deck(char **paths, int n) {
    int sel = 0;
    for (;;) {
        if (!too_small()) {
            clr(); frame(" Flashcards ", " ↑↓ choose  enter open  q quit ");
            int y = H / 2 - n; if (y < 2) y = 2;
            for (int i = 0; i < n && y + i * 2 < H - 1; i++) {
                const char *b = strrchr(paths[i], '/'); b = b ? b + 1 : paths[i];
                char l[300]; snapf(l, sizeof l, "  %-30s ", b);
                put(y + i * 2, (W - 34) / 2, l, i == sel ? A_REV | A_BOLD : A_BOLD);
            }
            flush();
        }
        int k = tui_key(-1);
        if (k == 'q' || k == K_ESC) exit(0);
        if (k == K_DOWN || k == 'j') sel = (sel + 1) % n;
        if (k == K_UP || k == 'k') sel = (sel + n - 1) % n;
        if (k == K_ENTER) return paths[sel];
    }
}

int main(int argc, char **argv) {
    srand((unsigned)time(NULL) ^ (unsigned)getpid());
    const char *path = argc > 1 ? argv[1] : NULL;
    glob_t g = {0};
    if (!path) {
        char pat[1024]; snapf(pat, sizeof pat, "%s/flashcards/*.txt", getenv("HOME") ? getenv("HOME") : "");
        if (glob(pat, 0, NULL, &g) || !g.gl_pathc) { fprintf(stderr, "flash: no decks in ~/flashcards (one card per line: question - answer)\n"); return 1; }
        if (g.gl_pathc == 1) path = g.gl_pathv[0];
    }
    if (path && !load(path)) { fprintf(stderr, "flash: no cards in %s (one per line: question - answer)\n", path); return 1; }
    tui_begin(1);
    if (!path) { path = pick_deck(g.gl_pathv, (int)g.gl_pathc); if (!load(path)) { tui_end(); fprintf(stderr, "flash: no cards in %s\n", path); return 1; } }
    cards_order(0);

    for (;;) {
        if (!too_small()) {
            clr(); cursor(-1, -1);
            switch (mode) {
            case MENU: draw_menu(); break;
            case CARDS: draw_cards(); break;
            case MC: draw_mc(); break;
            case QUIZ: draw_quiz(); break;
            case DONE: draw_done(); break;
            }
            flush();
        }
        int k = tui_key(-1);
        if (k == K_RESIZE || k == K_NONE) continue;
        int click = k == K_MOUSE && m_press && (m_btn & ~32) == 0;
        int wheel_up = k == K_MOUSE && m_btn == 64, wheel_dn = k == K_MOUSE && m_btn == 65;

        if (mode == MENU) {
            if (k == 'q' || k == K_ESC) return 0;
            if (k == K_DOWN || k == 'j') menu_sel = (menu_sel + 1) % 3;
            if (k == K_UP || k == 'k') menu_sel = (menu_sel + 2) % 3;
            if (k >= '1' && k <= '3') { menu_sel = k - '1'; k = K_ENTER; }
            if (click) { int y0 = H / 2 - 2, i = (m_y - y0) / 2; if (m_y >= y0 && i >= 0 && i < 3) { menu_sel = i; k = K_ENTER; } }
            if (k == K_ENTER) {
                if (menu_sel == 0) { mode = CARDS; flipped = 0; }
                else run_start(menu_sel == 1 ? MC : QUIZ, 0);
            }
        } else if (mode == CARDS) {
            if (k == K_ESC || k == 'q') mode = MENU;
            else if (k == K_UP || k == K_DOWN || k == ' ' || k == K_ENTER || click || wheel_up || wheel_dn) flipped = !flipped;
            else if (k == K_RIGHT || k == 'l') { ci = (ci + 1) % nd; flipped = 0; }
            else if (k == K_LEFT || k == 'h') { ci = (ci + nd - 1) % nd; flipped = 0; }
            else if (k == 'm') cards_order(1);
            else if (k == 'o') cards_order(0);
        } else if (mode == MC) {
            if (k == K_ESC || k == 'q') mode = MENU;
            else if (picked < 0) {
                int p = -1;
                if (k >= '1' && k < '1' + nopt) p = k - '1';
                if (click) for (int i = 0; i < nopt; i++) if (m_y >= opt_y0[i] && m_y < opt_y1[i]) p = i;
                if (p >= 0) { picked = p; if (opt[p] == -1) right++; else missed[nmiss++] = list[pos]; }
            } else if (k == K_ENTER || k == K_RIGHT || k == ' ' || k == 'l' || click) run_next();
        } else if (mode == QUIZ) {
            if (k == K_ESC) mode = MENU;
            else if (!shown) {
                size_t L = strlen(typed);
                if (k == K_ENTER) shown = 1;
                else if (k == K_BS) { while (L && ((unsigned char)typed[L - 1] & 0xC0) == 0x80) L--; if (L) L--; typed[L] = 0; }
                else if (k >= 32 && k < 0x110000 && k != 127 && L + 5 < sizeof typed) { char e[5]; int n = u8enc(k, e); memcpy(typed + L, e, n); typed[L + n] = 0; }
            } else if (k == 'y' || k == 'Y') { right++; run_next(); }
            else if (k == 'n' || k == 'N') { missed[nmiss++] = list[pos]; run_next(); }
        } else if (mode == DONE) {
            if (k == K_ESC || k == 'q') mode = MENU;
            else if (k == K_ENTER) run_start(runmode, 0);
            else if ((k == 'r' || k == 'R') && nmiss) run_start(runmode, 1);
            else if (k == K_DOWN || k == 'j' || wheel_dn) scroll++;
            else if (k == K_UP || k == 'k' || wheel_up) { if (scroll) scroll--; }
            else if (k == K_PGDN) scroll += H - 9;
            else if (k == K_PGUP) { scroll -= H - 9; if (scroll < 0) scroll = 0; }
        }
    }
}
