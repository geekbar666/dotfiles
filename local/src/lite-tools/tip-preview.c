/* tip-preview OUTDIR: draws litebar's hover panels to PNGs (no Wayland), to check their look (2026-11-30).
 * Build: make tip-preview. Not installed. */
#define main litebar_main
#include "litebar.c"
#undef main
static void save_png(pixman_image_t *img, const char *path) {
    int w = pixman_image_get_width(img), h = pixman_image_get_height(img), st = pixman_image_get_stride(img);
    uint8_t *d = (uint8_t *)pixman_image_get_data(img);
    FILE *f = fopen(path, "wb"); if (!f) return;
    png_structp p = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL); png_infop in = png_create_info_struct(p);
    png_init_io(p, f); png_set_IHDR(p, in, w, h, 8, PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(p, in);
    uint8_t *row = malloc(w * 3);
    for (int y = 0; y < h; y++) { uint32_t *s = (uint32_t *)(d + y * st); for (int x = 0; x < w; x++) { row[x*3] = s[x] >> 16; row[x*3+1] = s[x] >> 8; row[x*3+2] = s[x]; } png_write_row(p, row); }
    png_write_end(p, in); png_destroy_write_struct(&p, &in); fclose(f); free(row);
}
int main(int argc, char **argv) {
    const char *out = argc > 1 ? argv[1] : ".";
    fcft_init(FCFT_LOG_COLORIZE_NEVER, false, FCFT_LOG_CLASS_ERROR);
    settings_load(); if (!font) return 1;
    net = NET_WIFI; bt = BT_ON; vol = 45; muted = 0;
    const char *h = getenv("HOME");
    snprintf(notif_path, sizeof notif_path, "%s/.local/state/lite/notifications.tsv", h);
    snprintf(notif_seen_path, sizeof notif_seen_path, "%s/.local/state/lite/notifications.seen", h);
    notif_load();
    static const struct { int k; const char *n; } ks[] = { { A_BAT, "bat" }, { A_NET, "net" }, { A_BT, "bt" }, { A_VOL, "vol" }, { A_BELL, "bell" }, { A_CLOCK, "clock" } };
    for (size_t i = 0; i < sizeof ks / sizeof *ks; i++) {
        tip_kind = ks[i].k; Row rows[TIP_ROWS]; int n = tip_rows(rows); if (!n) continue;
        int w, hh; tip_layout(rows, n, &w, &hh);
        pixman_image_t *img = pixman_image_create_bits(PIXMAN_x8r8g8b8, w + 40, hh + 40, NULL, 0);
        fill(img, 0, 0, w + 40, hh + 40, 0x202020);   /* grey surround so the edges show */
        pixman_image_t *sub = pixman_image_create_bits(PIXMAN_x8r8g8b8, w, hh, NULL, 0);
        tip_render(sub, rows, n, w, hh);
        pixman_image_composite32(PIXMAN_OP_SRC, sub, NULL, img, 0, 0, 0, 0, 20, 20, w, hh);
        char p[600]; snprintf(p, sizeof p, "%s/tip-%s.png", out, ks[i].n); save_png(img, p);
        pixman_image_unref(sub); pixman_image_unref(img);
    }
    return 0;
}
