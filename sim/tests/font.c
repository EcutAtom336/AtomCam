#include "app_font.h"
#include "bsp_font.h"
#include "simulator_disk.h"
#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if(!(expr)) { fprintf(stderr, "failed: %s\n", #expr); return 1; } } while(0)
#define PACK SIM_INTERNAL_DISK BSP_FONT_PATH

int main(int argc, char **argv)
{
    lv_init();
    bool fixture = argc == 2 && !strcmp(argv[1], "--fixture");
    const unsigned cp = 0x732B; /* 猫, not in the built-in UI subset */
    if(fixture) {
        FILE *out = fopen(PACK, "wb");
        CHECK(out);
        uint8_t bits[8192] = {0};
        bits[0x3001 / 8] = 2;
        bits[cp / 8] = 1 << (cp % 8);
        CHECK(fwrite("ACFONT01", 1, 8, out) == 8);
        CHECK(fwrite(bits, 1, sizeof(bits), out) == sizeof(bits));
        CHECK(fclose(out) == 0);
        CHECK(!app_font_init() && APP_FONT_BODY == &atomcam_font_16);
        out = fopen(PACK, "ab");
        CHECK(out);
        for(int i = 0; i < 660; ++i) fputc(0, out);
        for(int n = 12; n <= 20; n += 2)
            for(int i = 0; i < n * n / 2; ++i) fputc(((n / 2) << 4) | 3, out);
        CHECK(fclose(out) == 0);
    }
    CHECK(app_font_init());
    for(int role = 0; role < 5; ++role) {
        const lv_font_t *font = app_font_get(role);
        lv_font_glyph_dsc_t g;
        CHECK(lv_font_get_glyph_dsc(font, &g, 0x76F8, 0) && g.resolved_font == font);
        CHECK(lv_font_get_glyph_dsc(font, &g, 0xF03E, 0) && g.resolved_font == font->fallback->fallback);
        CHECK(lv_font_get_glyph_dsc(font, &g, cp, 0) && g.resolved_font == font->fallback);
        unsigned n = 12 + role * 2;
        CHECK(g.box_w == n && g.box_h == n && g.adv_w == n);
        lv_draw_buf_t *buf = lv_draw_buf_create(n, n, LV_COLOR_FORMAT_A8, 0);
        CHECK(buf && lv_font_get_glyph_bitmap(&g, buf) == buf);
        unsigned ink = 0;
        for(unsigned y = 0; y < n; ++y)
            for(unsigned x = 0; x < n; ++x) {
                unsigned pixel = buf->data[y * buf->header.stride + x];
                if(fixture) CHECK(pixel == (x % 2 ? 3 : n / 2) * 17);
                ink += pixel;
            }
        CHECK(ink);
        lv_draw_buf_destroy(buf);
    }
    app_font_deinit();
    CHECK(APP_FONT_BODY == &atomcam_font_16);
    if(fixture) CHECK(remove(PACK) == 0);
    lv_deinit();
    return 0;
}
