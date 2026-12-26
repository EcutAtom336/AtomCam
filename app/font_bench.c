#include "font_bench.h"
#include "font_internal.h"
#ifdef ATOMCAM_EMBEDDED
#include "bsp_font.h"
#include <components/system.h>
#include <driver/aon_rtc.h>
#define REPORT(fmt, ...) BK_LOGI("FontBench", fmt "\r\n", __VA_ARGS__)
static uint32_t now_us(void) { return (uint32_t)bk_aon_rtc_get_us(); }
#else
#include <stdio.h>
#include <time.h>
#define REPORT(fmt, ...) printf(fmt "\n", __VA_ARGS__)
static uint32_t now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)((uint64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000);
}
#endif

/* Shared CJK sample, permuted to avoid benchmarking only sequential reads.
 * Call each font directly; normal UI fallback would hit the built-in subset. */
static const uint16_t sample[100] = {
    0x4e0a, 0x4eab, 0x4fdd, 0x5171, 0x51fa, 0x52a0, 0x53d6, 0x5411,
    0x56de, 0x59cb, 0x5bc6, 0x5f00, 0x5f84, 0x6162, 0x62e9, 0x64ad,
    0x65b0, 0x6682, 0x677e, 0x6b63, 0x706f, 0x753b, 0x7720, 0x793a,
    0x7ea7, 0x7f6e, 0x89c6, 0x8bf7, 0x8f83, 0x8fdc, 0x949f, 0x9664,
    0x4e0d, 0x4e2d, 0x4e32, 0x4e3b, 0x4ec5, 0x4ef6, 0x4f11, 0x4f4d,
    0x505c, 0x50a8, 0x5149, 0x5165, 0x5173, 0x5185, 0x518c, 0x5199,
    0x5206, 0x521d, 0x5220, 0x524d, 0x52a8, 0x52ff, 0x5316, 0x5361,
    0x53e3, 0x53ef, 0x53f3, 0x540e, 0x5417, 0x542f, 0x548c, 0x5668,
    0x5728, 0x5907, 0x5916, 0x5931, 0x5b58, 0x5b89, 0x5b8c, 0x5b9a,
    0x5c0f, 0x5c31, 0x5df2, 0x5e76, 0x5f0f, 0x5f20, 0x5f39, 0x5f55,
    0x5fd7, 0x5fd9, 0x5feb, 0x603b, 0x6210, 0x6216, 0x6253, 0x62d4,
    0x6301, 0x6302, 0x6309, 0x63d2, 0x652f, 0x653e, 0x6587, 0x65ad,
    0x65e0, 0x65e5, 0x65f6, 0x663e
};

static bool measure(const char *name, const lv_font_t *font, lv_draw_buf_t *buf, const char *phase,
                    unsigned distinct, unsigned total)
{
    font_stats_t before = font_stats;
#ifdef ATOMCAM_EMBEDDED
    bsp_font_io_t io = bsp_font_io();
#endif
    uint32_t start = now_us();
    unsigned done = 0;
    for(; done < total; ++done) {
        lv_font_glyph_dsc_t g;
        uint32_t cp = sample[(done * 13) % distinct];
        if(!lv_font_get_glyph_dsc(font, &g, cp, 0) || g.resolved_font != font || g.is_placeholder ||
           !g.box_w || !g.box_h || !lv_draw_buf_reshape(buf, LV_COLOR_FORMAT_A8, g.box_w, g.box_h, 0) ||
           !lv_font_get_glyph_bitmap(&g, buf)) break;
        lv_font_glyph_release_draw_data(&g);
    }
    uint32_t elapsed = now_us() - start;
    REPORT("%s %s n=%u us=%u reads=%u bytes=%u misses=%u peak_alloc=%u", name,
           phase, done, (unsigned)elapsed,
           (unsigned)(font_stats.reads - before.reads), (unsigned)(font_stats.bytes - before.bytes),
           (unsigned)(font_stats.misses - before.misses), (unsigned)font_stats.peak_alloc);
#ifdef ATOMCAM_EMBEDDED
    if(font_stats.reads != before.reads) {
        bsp_font_io_t after = bsp_font_io();
        REPORT("%s %s seek_us=%u read_us=%u", name, phase,
               (unsigned)(after.seek_us - io.seek_us), (unsigned)(after.read_us - io.read_us));
    }
#endif
    return done == total;
}

bool font_bench_run(void)
{
    if(font_backend() != FONT_NONE) return false;
    lv_draw_buf_t *buf = lv_draw_buf_create(32, 32, LV_COLOR_FORMAT_A8, 0);
    if(!buf) return false;
    static const struct { const char *name; font_backend_t backend; bool fast; } runs[] = {
        {"builtin", FONT_NONE, false},
        {"acf", FONT_ACF, false},
#ifdef ATOMCAM_EMBEDDED
        {"acf-fast", FONT_ACF, true},
#endif
        {"freetype", FONT_FREETYPE, false},
#ifdef ATOMCAM_EMBEDDED
        {"freetype-fast", FONT_FREETYPE, true},
#endif
        {"tf-ttf", FONT_TF_TTF, true},
    };
    bool ok = true;
    font_stats = (font_stats_t){0};
    for(unsigned i = 0; i < sizeof(runs) / sizeof(runs[0]); ++i) {
        const char *name = runs[i].name;
        bool external = runs[i].backend != FONT_NONE;
        uint32_t start = now_us();
        if(external && !font_open_backend(runs[i].backend, runs[i].fast)) {
            if(runs[i].backend == FONT_TF_TTF) {
                REPORT("%s unavailable (optional)", name);
                continue;
            }
            REPORT("%s unavailable", name);
            ok = false;
            continue;
        }
        uint32_t elapsed = now_us() - start;
        REPORT("%s init us=%u reads=%u bytes=%u", name, (unsigned)elapsed,
               (unsigned)font_stats.reads, (unsigned)font_stats.bytes);
#ifdef ATOMCAM_EMBEDDED
        if(external) {
            bsp_font_io_t io = bsp_font_io();
            REPORT("%s init clmt_words=%u map_us=%u seek_us=%u read_us=%u", name,
                   (unsigned)io.clmt_words, (unsigned)io.map_us, (unsigned)io.seek_us, (unsigned)io.read_us);
        }
#endif
        const lv_font_t *font = external && runs[i].backend != FONT_TF_TTF ? APP_FONT_BODY->fallback : APP_FONT_BODY;
        if(!measure(name, font, buf, "cold", 32, 32) ||
           !measure(name, font, buf, "warm", 32, 1024) ||
           !measure(name, font, buf, "mixed", 100, 100) ||
           !measure(name, font, buf, "repeat", 100, 100)) ok = false;
        app_font_deinit();
    }
    lv_draw_buf_destroy(buf);
    return ok;
}
