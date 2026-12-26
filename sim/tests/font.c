#include "font_internal.h"
#include "bsp_font.h"
#include "simulator_disk.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(expr) do { if(!(expr)) { fprintf(stderr, "failed: %s\n", #expr); return 1; } } while(0)
#define PACK SIM_INTERNAL_DISK BSP_FONT_PATH

int main(int argc, char **argv)
{
    lv_init();
    bool fixture = argc == 2 && !strcmp(argv[1], "--fixture");
    bool require_ft = argc == 2 && !strcmp(argv[1], "--freetype");
    bool tf = argc == 2 && !strcmp(argv[1], "--tf");
    const unsigned cp = require_ft || tf ? 0x03A9 : 0x732B; /* Ω or 猫, outside the UI subset */
    char dir[] = "font-fixture-XXXXXX";
    if(fixture) {
        CHECK(mkdtemp(dir) && chdir(dir) == 0);
        CHECK(mkdir(SIM_INTERNAL_DISK, 0700) == 0 && mkdir(SIM_INTERNAL_DISK "/system", 0700) == 0);
        CHECK(mkdir(SIM_INTERNAL_DISK "/system/fonts", 0700) == 0);
        CHECK(!mkdir(SIM_EXTERNAL_DISK, 0700) && !mkdir(SIM_EXTERNAL_DISK "/system", 0700));
        CHECK(!mkdir(SIM_EXTERNAL_DISK "/system/fonts", 0700));
        FILE *bad = fopen(SIM_EXTERNAL_DISK BSP_TTF_PATH, "wb");
        CHECK(bad && fputs("not a TF font", bad) >= 0 && fclose(bad) == 0);
        bad = fopen(SIM_INTERNAL_DISK BSP_TTF_PATH, "wb");
        CHECK(bad && fputs("invalid font", bad) >= 0 && fclose(bad) == 0);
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
    if(require_ft) CHECK(font_backend() == FONT_FREETYPE);
    if(tf) CHECK(font_backend() == FONT_TF_TTF);
    if(fixture) CHECK(font_backend() == FONT_ACF);
    for(int role = 0; role < 5; ++role) {
        const lv_font_t *font = app_font_get(role);
        lv_font_glyph_dsc_t g;
        bool from_tf = font_backend() == FONT_TF_TTF;
        CHECK(lv_font_get_glyph_dsc(font, &g, '5', 0) && g.resolved_font == (from_tf ? font->fallback : font));
        CHECK(lv_font_get_glyph_dsc(font, &g, 0x76F8, 0));
        if(!tf) CHECK(g.resolved_font == font);
        else CHECK(g.resolved_font == font || g.resolved_font == font->fallback);
        CHECK(lv_font_get_glyph_dsc(font, &g, 0xF03E, 0) && g.resolved_font == font->fallback->fallback);
        CHECK(lv_font_get_glyph_dsc(font, &g, cp, 0) && g.resolved_font == (from_tf ? font : font->fallback));
        unsigned n = 12 + role * 2;
        if(font_backend() == FONT_ACF) CHECK(g.box_w == n && g.box_h == n && g.adv_w == n);
        else CHECK(g.format == LV_FONT_GLYPH_FORMAT_A8 && g.box_w && g.box_h && g.adv_w);
        lv_draw_buf_t *buf = lv_draw_buf_create(g.box_w, g.box_h, LV_COLOR_FORMAT_A8, 0);
        CHECK(buf && lv_font_get_glyph_bitmap(&g, buf) == buf);
        unsigned ink = 0;
        for(unsigned y = 0; y < g.box_h; ++y)
            for(unsigned x = 0; x < g.box_w; ++x) {
                unsigned pixel = buf->data[y * buf->header.stride + x];
                if(fixture) CHECK(pixel == (x % 2 ? 3 : n / 2) * 17);
                ink += pixel;
            }
        CHECK(ink);
        uint32_t misses = font_stats.misses, reads = font_stats.reads;
        CHECK(lv_font_get_glyph_dsc(font, &g, cp, 0));
        CHECK(lv_font_get_glyph_bitmap(&g, buf) == buf);
        CHECK(font_stats.misses == misses && font_stats.reads == reads);
        lv_draw_buf_destroy(buf);
    }
    app_font_deinit();
    CHECK(APP_FONT_BODY == &atomcam_font_16);
    if(require_ft) {
        /* Fill a fresh LRU, refresh the oldest, then force one eviction. */
        CHECK(app_font_init() && font_backend() == FONT_FREETYPE);
        const lv_font_t *font = APP_FONT_BODY->fallback;
        lv_font_glyph_dsc_t g;
        uint32_t codes[257];
        unsigned count = 0;
        for(uint32_t c = 0xA1; c < 0x500 && count < 257; ++c) {
            if(lv_font_get_glyph_dsc(font, &g, c, 0) && g.resolved_font == font) codes[count++] = c;
        }
        CHECK(count == 257);
        /* Reinserting code 0 now evicts 1; the resident set is 2..256, 0. */
        CHECK(lv_font_get_glyph_dsc(font, &g, codes[0], 0));
        uint32_t misses = font_stats.misses;
        CHECK(lv_font_get_glyph_dsc(font, &g, codes[2], 0));
        CHECK(font_stats.misses == misses);
        CHECK(lv_font_get_glyph_dsc(font, &g, codes[1], 0));
        CHECK(font_stats.misses == ++misses);
        CHECK(lv_font_get_glyph_dsc(font, &g, codes[2], 0));
        CHECK(font_stats.misses == misses);
        CHECK(lv_font_get_glyph_dsc(font, &g, codes[3], 0));
        CHECK(font_stats.misses == misses + 1);
        app_font_deinit();
    }
    if(fixture) {
        CHECK(remove(SIM_EXTERNAL_DISK BSP_TTF_PATH) == 0);
        CHECK(!rmdir(SIM_EXTERNAL_DISK "/system/fonts") && !rmdir(SIM_EXTERNAL_DISK "/system"));
        CHECK(!rmdir(SIM_EXTERNAL_DISK));
        CHECK(remove(PACK) == 0);
        CHECK(remove(SIM_INTERNAL_DISK BSP_TTF_PATH) == 0);
        CHECK(!rmdir(SIM_INTERNAL_DISK "/system/fonts") && !rmdir(SIM_INTERNAL_DISK "/system"));
        CHECK(!rmdir(SIM_INTERNAL_DISK) && !chdir("..") && !rmdir(dir));
    }
    lv_deinit();
    return 0;
}
