/* Standalone: exercises both firmware's real strip layout and simulator BGR. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "preview.h"

enum { W = FOCUS_WIDTH, H = FOCUS_HEIGHT };
static focus_filter_t filter;
static uint32_t samples[W * H], pixels[W * H / 2];

static void crop(unsigned col, unsigned row)
{
    focus_view_t v = {.zoom = true, .row = row, .col = col};
    uint32_t bank[8 * 800];
    memset(samples, 0xff, sizeof(samples));
    for(unsigned n = 0; n < 150; ++n) {
        if(!preview_strip_visible(v, n)) continue;
        for(unsigned i = 0; i < 8 * 800; ++i) bank[i] = n * 8 * 800 + i;
        preview_pick_strip(samples, bank, n, v);
    }
    for(unsigned y = 0; y < H; ++y)
        for(unsigned x = 0; x < W / 2; ++x)
            assert(samples[y * W / 2 + x] == (row * 60 + y) * 800 + col * 40 + x);
    assert(samples[W * H / 2] == UINT32_MAX);
}

static uint16_t pixel(unsigned x, unsigned y)
{
    return pixels[(y * W + x) / 2] >> (16 * (x % 2));
}

/* 4:2:2 words in little-endian SRAM order V,Y1,U,Y0. For the full view
 * put a decoy in the unselected byte; a byte swap must fail this test. */
static unsigned edge(bool packed, unsigned level, unsigned step, bool red)
{
    focus_view_t v = {.peaking = true, .zoom = packed, .sensitivity = level};
    for(unsigned y = 0; y < H; ++y) for(unsigned x = 0; x < W; x += 2) {
        unsigned a = 32 + (x >= 161 ? step : 0), b = 32 + (x + 1 >= 161 ? step : 0);
        if(packed) samples[(y * W + x) / 2] = (a << 24) | (b << 8) | 0x00800080u;
        else {
            samples[y * W + x] = (a << 24) | 0x0080ec80u;
            samples[y * W + x + 1] = (b << 8) | 0x10800080u;
        }
    }
    unsigned score = preview_render(pixels, samples, v, &filter);
    for(unsigned y = 0; y < H; ++y) for(unsigned x = 0; x < W; ++x) {
        bool peak = red && x == 160 && y >= 2 && y < H - 2;
        uint16_t color = photo_rgb565(32 + (x >= 161 ? step : 0), 128, 128);
        assert(pixel(x, y) == (peak ? 0xf800 : color));
    }
    v.peaking = false;
    assert(preview_render(pixels, samples, v, NULL) == 0);
    assert(pixel(160, 10) == photo_rgb565(32, 128, 128));
    return score;
}

static void image_test(void)
{
    /* Include partial first/last banks as well as every edge of the sensor. */
    for(unsigned y = 0; y <= 16; ++y) for(unsigned x = 0; x <= 16; ++x) crop(x, y);
    assert(!edge(false, 2, 0, false));
    assert(edge(true, 2, 20, true) == edge(false, 1, 20, false));
    assert(edge(false, 1, 36, true) == edge(true, 0, 36, false));
    assert(edge(false, 0, 180, true) == edge(true, 2, 180, true));
    /* Horizontal step, including odd pixels in each output word. */
    for(unsigned y = 0; y < H; ++y) for(unsigned x = 0; x < W / 2; ++x)
        samples[y * W / 2 + x] = y < 120 ? 0x10801080 : 0xeb80eb80;
    focus_view_t v = {.peaking = true, .zoom = true};
    unsigned sharp = preview_render(pixels, samples, v, &filter);
    for(unsigned y = 0; y < H; ++y) for(unsigned x = 0; x < W; ++x)
        assert((pixel(x, y) == 0xf800) == (y == 119 && x >= 2 && x < W - 2));
    /* Same contrast spread across 16 rows scores lower. */
    for(unsigned y = 112; y < 128; ++y) for(unsigned x = 0; x < W / 2; ++x)
        samples[y * W / 2 + x] = 0x00800080u | ((16 + (y - 112) * 13) * 0x01000100u);
    assert(preview_render(pixels, samples, v, &filter) < sharp);
    /* ±3 codes plus one hot pixel, highest sensitivity: no red speckle. */
    for(unsigned i = 0; i < W * H / 2; ++i)
        samples[i] = 0x00800080u | ((90u + i % 7) << 24) | ((90u + i % 5) << 8);
    samples[120 * W / 2 + 75] = 0xeb805c80u;
    v.sensitivity = 2;
    assert(preview_render(pixels, samples, v, &filter) < sharp);
    for(unsigned y = 0; y < H; ++y) for(unsigned x = 0; x < W; ++x)
        assert(pixel(x, y) != 0xf800);
    /* A 3-code/pixel ramp verifies the displayed unit. */
    for(unsigned y = 0; y < 16; ++y) {
        memset(filter.luma[y % 3], y * 3, W);
        focus_row(&filter, y, W, 1);
    }
    assert(focus_score(&filter, W, 16) == 30);
}

#ifndef ATOMCAM_EMBEDDED
static void simulator_test(void)
{
    uint8_t src[40][50][3], dst[8][32];
    for(unsigned y = 0; y < 40; ++y) for(unsigned x = 0; x < 50; ++x)
        memset(src[y][x], 4 * y + x, 3);
    focus_view_t v = {.zoom = true, .row = 16, .col = 16};
    memset(dst, 0xaa, sizeof(dst));
    focus_sim_preview(v, dst[0], 10, 8, 32, src[0][0], 50, 40);
    for(unsigned y = 0; y < 8; ++y) {
        assert(!memcmp(dst[y], src[y + 32][40], 30));
        assert(dst[y][30] == 0xaa && dst[y][31] == 0xaa);
    }
    for(unsigned y = 0; y < 40; ++y) memset(src[y][45], 255, 15);
    v.peaking = true;
    assert(focus_sim_preview(v, dst[0], 10, 8, 32, src[0][0], 50, 40) > 0);
    assert(dst[4][12] == 0 && dst[4][13] == 0 && dst[4][14] == 255);
    assert(src[36][44][0] == 188 && src[36][45][0] == 255);
}
#endif

static void tap(focus_controls_t *c, bsp_key_t key)
{
    focus_key(c, key, true, 10);
    focus_key(c, key, false, 50);
}

static void controls_test(void)
{
    focus_controls_t c;
    focus_reset(&c);
    assert(!c.view.zoom && !c.view.peaking && c.view.sensitivity == 1);
    tap(&c, BSP_KEY_LEFT);
    tap(&c, BSP_KEY_LEFT);
    assert(c.view.sensitivity == 0);
    tap(&c, BSP_KEY_UP);
    for(int i = 0; i < 3; ++i) tap(&c, BSP_KEY_RIGHT);
    assert(c.view.sensitivity == 2 && c.view.peaking);
    tap(&c, BSP_KEY_DOWN);
    assert(c.view.zoom && c.view.col == 8 && c.view.row == 8);
    for(int i = 0; i < 20; ++i) { tap(&c, BSP_KEY_UP); tap(&c, BSP_KEY_LEFT); }
    assert(c.view.col == 0 && c.view.row == 0 && c.view.peaking);
    for(int i = 0; i < 20; ++i) { tap(&c, BSP_KEY_DOWN); tap(&c, BSP_KEY_RIGHT); }
    assert(c.view.col == 16 && c.view.row == 16 && c.view.sensitivity == 2);
    uint32_t request = focus_request(c.view);
    tap(&c, BSP_KEY_ENTER);
    assert(c.view.zoom && c.view.col == 8 && c.view.row == 8);
    assert(focus_request(focus_view(request)) == request && request != focus_request(c.view));
    assert(!focus_key(&c, BSP_KEY_DOWN, true, UINT32_MAX - 499));
    assert(!focus_tick(&c, 499) && c.view.row == 8);
    assert(focus_tick(&c, 500));
    assert(!focus_key(&c, BSP_KEY_DOWN, false, 501));
    assert(!c.view.zoom && c.view.row == 8 && c.view.peaking);
    tap(&c, BSP_KEY_DOWN);
    focus_key(&c, BSP_KEY_DOWN, true, 100);
    assert(focus_key(&c, BSP_KEY_DOWN, false, 1100)); /* delayed timer */
    assert(!c.view.zoom && c.view.row == 8);
    tap(&c, BSP_KEY_UP);
    assert(!c.view.peaking);
}

int main(void)
{
    controls_test();
    image_test();
#ifndef ATOMCAM_EMBEDDED
    simulator_test();
#endif
    puts("Focus crop, Sobel and controls passed");
}
