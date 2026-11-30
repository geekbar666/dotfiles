/* menu-tui OUTFILE "Label|Shortcut" ... : black & white dropdown menu for the lite bar (C rewrite 2026-11-29).
 * "-" = separator. Click an item (or j/k + Enter) to choose; Esc/q or clicking elsewhere chooses nothing.
 * The chosen label is written to OUTFILE; the caller (ds) does the action after the menu has closed. */
#include "lt.h"

static char *lab[64], *sc[64];   /* lab[i] == NULL: separator */
static int n, sel[64], nsel, cur = -1;   /* nothing highlighted until hover / keys, like macOS */
static const char *out;

static void choose(int i) { FILE *f = fopen(out, "w"); if (f) { fputs(lab[i], f); fclose(f); } }
static int sel_index(int item) { for (int k = 0; k < nsel; k++) if (sel[k] == item) return k; return -1; }

static void draw(void) {
    clr(); frame(NULL, NULL);
    for (int i = 0; i < n; i++) {
        int y = 1 + i;
        if (!lab[i]) { Str t = {0}; sputs(&t, " "); rep(&t, "─", W - 4); sputs(&t, " "); put(y, 1, t.s, A_GREY); free(t.s); continue; }
        int on = cur >= 0 && sel[cur] == i;
        int gap = W - 4 - u8len(lab[i]) - u8len(sc[i]); if (gap < 1) gap = 1;
        Str t = {0}; sputs(&t, " "); sputs(&t, lab[i]); rep(&t, " ", gap); sputs(&t, sc[i]); sputs(&t, " ");
        putn(y, 1, t.s, on ? A_REV : 0, W - 2);
        if (*sc[i] && !on) put(y, 1 + u8len(t.s) - u8len(sc[i]) - 1, sc[i], A_GREY);
        free(t.s);
    }
    flush();
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    out = argv[1];
    FILE *f = fopen(out, "w"); if (f) fclose(f);
    for (int i = 2; i < argc && n < 64; i++, n++) {
        if (!strcmp(argv[i], "-")) { lab[n] = NULL; continue; }
        lab[n] = argv[i]; char *b = strchr(argv[i], '|');
        if (b) { *b = 0; sc[n] = b + 1; } else sc[n] = "";
        sel[nsel++] = n;
    }
    tui_begin(2);   /* mouse incl. motion (hover highlight) */
    for (;;) {
        draw();
        int k = tui_key(-1);
        if (k == 'q' || k == K_ESC) return 0;
        if ((k == 'j' || k == K_DOWN) && nsel) { cur = cur + 1 < nsel ? cur + 1 : nsel - 1; }
        else if (k == 'k' || k == K_UP) cur = cur > 0 ? cur - 1 : 0;
        else if (k == K_ENTER || k == 'l') { if (cur >= 0) { choose(sel[cur]); return 0; } }
        else if (k == K_MOUSE) {
            int i = m_y - 1;
            if (i >= 0 && i < n && lab[i] && m_x > 0 && m_x < W - 1) {
                cur = sel_index(i);
                if ((m_btn & ~32) == 0) { choose(i); return 0; }   /* left button press / release / drag */
            }
        }
    }
}
