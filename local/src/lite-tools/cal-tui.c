/* cal-tui: calendar popup for the lite bar clock (C rewrite 2026-11-29).
 * Last, this and next month; today highlighted; weeks start on Sunday. h/l or arrows change month, t today, q/Esc closes. */
#include "lt.h"

int main(void) {
    tui_begin(0);
    int off = 0;
    for (;;) {
        time_t now = time(NULL); struct tm t = *localtime(&now);
        clr(); frame(NULL, " h/l month  t today  q close ");
        char title[128]; strftime(title, sizeof title, " %A, %B %-d, %Y ", &t); put(0, 2, title, A_BOLD);
        int base = t.tm_mon + off;
        for (int k = 0; k < 3; k++) {
            int m0 = base - 1 + k;
            int yr = t.tm_year + 1900 + (m0 >= 0 ? m0 / 12 : -((11 - m0) / 12)), mo = ((m0 % 12) + 12) % 12;
            struct tm f = { .tm_year = yr - 1900, .tm_mon = mo, .tm_mday = 1, .tm_hour = 12 }; mktime(&f);
            struct tm l = { .tm_year = yr - 1900, .tm_mon = mo + 1, .tm_mday = 0, .tm_hour = 12 }; mktime(&l);
            int x0 = 3 + k * 22;
            char mt[64]; strftime(mt, sizeof mt, "%B %Y", &f);
            put(2, x0 + (20 - u8len(mt)) / 2, mt, k == 1 ? A_BOLD : 0);
            put(3, x0, "Su Mo Tu We Th Fr Sa", A_GREY);
            for (int d = 1; d <= l.tm_mday; d++) {
                int pos = f.tm_wday + d - 1, r = pos / 7, c = pos % 7;
                char s[4]; snapf(s, sizeof s, "%2d", d);
                int today = yr == t.tm_year + 1900 && mo == t.tm_mon && d == t.tm_mday;
                put(4 + r, x0 + c * 3, s, today ? A_REV : 0);
            }
        }
        flush();
        int k = tui_key(30000);
        if (k == 'q' || k == K_ESC || k == K_ENTER || k == ' ') return 0;
        if (k == 'l' || k == K_RIGHT || k == 'j' || k == K_DOWN) off++;
        else if (k == 'h' || k == K_LEFT || k == 'k' || k == K_UP) off--;
        else if (k == 't') off = 0;
    }
}
