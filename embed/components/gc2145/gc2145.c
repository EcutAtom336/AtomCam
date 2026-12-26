// Copyright 2015-2021 Espressif Systems (Shanghai) PTE LTD
// SPDX-License-Identifier: Apache-2.0
// Adapted from esp32-camera sensors/gc2145.c: standalone SCCB port,
// dimension-based subsampling and DVP readback checks. See upstream LICENSE.
#include "gc2145.h"
#include "gc2145_port.h"
#include "gc2145_regs.h"
#include "sensors/private_include/gc2145_settings.h"

#include <stdbool.h>
#include <stddef.h>

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))
#define TRY(call) do { int rc_ = (call); if (rc_ != 0) return rc_; } while (0)

enum { SENSOR_W = 1600, SENSOR_H = 1200 };

typedef struct {
    uint8_t num, den, ratio;
    uint8_t offsets[4]; /* identical row and column patterns */
} sampling_t;

static const sampling_t modes[] = {
    {1, 3, 0x33, {0}},
    {1, 2, 0x22, {0}},
    {4, 7, 0x77, {2, 0x46, 2, 0x46}},
    {3, 5, 0x55, {2, 4, 2, 4}},
    {2, 3, 0x33, {0, 2, 0, 0}},
    {1, 1, 0x11, {0}},
};

int gc2145_read_id(uint16_t *id)
{
    uint8_t hi, lo;
    if (!id) return -1;
    TRY(gc2145_port_read(GC2145_ID_H, &hi));
    TRY(gc2145_port_read(GC2145_ID_L, &lo));
    *id = ((uint16_t)hi << 8) | lo;
    return 0;
}

static int load_defaults(void)
{
    TRY(gc2145_port_write(GC2145_PAGE, 0xe0));
    gc2145_port_delay_ms(100);
    for (size_t i = 0; i < ARRAY_LEN(gc2145_default_init_regs); ++i) {
        const uint16_t *entry = gc2145_default_init_regs[i];
        if (entry[0] == REGLIST_TAIL) {
            gc2145_port_delay_ms(100);
            return 0;
        }
        if (entry[0] == REG_DLY) {
            gc2145_port_delay_ms(entry[1]);
            continue;
        }
        if (entry[0] > UINT8_MAX || entry[1] > UINT8_MAX) return -1;
        TRY(gc2145_port_write(entry[0], entry[1]));
    }
    return -1; /* missing terminator */
}

static int write_pair(uint8_t reg, unsigned value)
{
    TRY(gc2145_port_write(reg, value >> 8));
    return gc2145_port_write(reg + 1, value & 0xff);
}

static int verify_mode(unsigned w, unsigned h, uint8_t fmt, uint8_t ratio)
{
    /* 0x99 can read the previous ratio until the next frame. The crop
     * registers, not this ratio, determine the DVP buffer dimensions. */
    uint8_t value;
    for (unsigned i = 0; i < 3; ++i) {
        if (i) gc2145_port_delay_ms(100);
        TRY(gc2145_port_read(GC2145_SUBSAMPLE, &value));
        if (value == ratio) break;
    }
    if (value != ratio) gc2145_port_mismatch(GC2145_SUBSAMPLE, value, ratio);

    const uint8_t expected[][2] = {
        {GC2145_FORMAT, fmt}, {GC2145_SYNC, 0x03}, {GC2145_CROP, 1},
        {GC2145_OUT_H, h >> 8}, {GC2145_OUT_H + 1, h & 0xff},
        {GC2145_OUT_W, w >> 8}, {GC2145_OUT_W + 1, w & 0xff},
        {GC2145_PADS, 0x0f},
    };
    for (size_t i = 0; i < ARRAY_LEN(expected); ++i) {
        uint8_t reg = expected[i][0];
        TRY(gc2145_port_read(reg, &value));
        if (reg == GC2145_PADS) value &= 0x1f;
        if (value != expected[i][1]) {
            gc2145_port_mismatch(reg, value, expected[i][1]);
            return -1;
        }
    }
    return 0;
}

static int configure(unsigned w, unsigned h, gc2145_format_t format, bool reset)
{
    if (!w || !h || ((w | h) & 1u) || w > SENSOR_W || h > SENSOR_H ||
        (format != GC2145_YUYV && format != GC2145_RGB565)) return -1;

    /* Espressif skips 1/3 at QVGA and above, including square sizes. */
    size_t i = w >= 320 ? 1 : 0;
    for (; i < ARRAY_LEN(modes); ++i) {
        if (SENSOR_W * modes[i].num >= w * modes[i].den &&
            SENSOR_H * modes[i].num >= h * modes[i].den) break;
    }
    if (i == ARRAY_LEN(modes)) return -1;
    const sampling_t *s = &modes[i];
    unsigned win_w = w * s->den / s->num;
    unsigned win_h = h * s->den / s->num;
    uint8_t fmt = format == GC2145_YUYV ? 0x02 : 0x06;

    if (reset) TRY(load_defaults());
    TRY(gc2145_port_write(GC2145_PAGE, 0));
    /* UXGA at 24 MHz MCLK, direct JPEG with sampled preview:
     * F8=0x82: 11 fps, 0x83: 14.7 fps, 0x84: 18.4 fps (stable baseline).
     * F8=0x85/0x86 triggered ENC_SLOW on every frame (no JPEG EOF).
     * F8=0x84, HB=342: VB=64 gave 19.2-19.3 fps, VB=32 gave 19.7-19.9 fps
     * without IRQ errors. At VB=32, HB=320 gave 20.2 fps and HB=256 gave
     * 21.4 fps. HB=224 gave 22.0 fps with no IRQ errors over 444 JPEG frames.
     * HB=192 and 128 triggered YUV resolution errors with no JPEG EOF. */
    if (w == SENSOR_W && h == SENSOR_H) {
        TRY(gc2145_port_write(0xf8, 0x84));
        TRY(gc2145_port_write(0xfa, 0x00));
        TRY(gc2145_port_write(0x1c, 0x05));
        TRY(write_pair(0x05, 0x00e0)); /* horizontal blanking */
        TRY(write_pair(0x07, 0x0020)); /* vertical blanking */
        TRY(gc2145_port_write(GC2145_PAGE, 1));
        TRY(write_pair(0x25, 0x00b1));
        for (unsigned reg = 0x27; reg <= 0x2d; reg += 2) TRY(write_pair(reg, 0x02c4));
        TRY(gc2145_port_write(GC2145_PAGE, 0));
    }
    TRY(gc2145_port_write(GC2145_CROP, 1));
    TRY(write_pair(GC2145_ROW, (SENSOR_H - win_h) / 2));
    TRY(write_pair(GC2145_COL, (SENSOR_W - win_w) / 2));
    TRY(write_pair(GC2145_WIN_H, win_h + 8));
    TRY(write_pair(GC2145_WIN_W, win_w + 16));
    TRY(gc2145_port_write(GC2145_SUBSAMPLE, s->ratio));
    for (unsigned j = 0; j < ARRAY_LEN(s->offsets); ++j) {
        TRY(gc2145_port_write(GC2145_SUB_ROWS + j, s->offsets[j]));
    }
    for (unsigned j = 0; j < ARRAY_LEN(s->offsets); ++j) {
        TRY(gc2145_port_write(GC2145_SUB_COLS + j, s->offsets[j]));
    }
    TRY(write_pair(GC2145_OUT_H, h));
    TRY(write_pair(GC2145_OUT_W, w));
    TRY(gc2145_port_write(GC2145_PAGE, 0));
    TRY(gc2145_port_write(GC2145_FORMAT, fmt));
    return verify_mode(w, h, fmt, s->ratio);
}

int gc2145_init(uint16_t w, uint16_t h, gc2145_format_t format)
{
    return configure(w, h, format, true);
}

int gc2145_set_mode(uint16_t w, uint16_t h, gc2145_format_t format)
{
    return configure(w, h, format, false);
}
