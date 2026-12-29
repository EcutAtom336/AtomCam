#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

static inline unsigned photo_clip(int value)
{
    value >>= 8;
    return value < 0 ? 0 : value > 255 ? 255 : (unsigned)value;
}

/* Studio-range BT.601, matching the GC2145 preview. */
static inline uint16_t photo_rgb565(int y, int u, int v)
{
    y = 298 * (y > 16 ? y - 16 : 0) + 128;
    u -= 128;
    v -= 128;
    return (uint16_t)(((photo_clip(y + 409 * v) >> 3) << 11) |
                      ((photo_clip(y - 100 * u - 208 * v) >> 2) << 5) |
                      (photo_clip(y + 516 * u) >> 3));
}

/* JPEG-mode SRAM alternates banks of eight lines. Pick the centre of
 * each 5x5 cell. Keep the whole 4:2:2 word for its chroma, do no colour
 * arithmetic in the ISR. The caller checks the strip index and bank. */
static inline void camera_pick_strip(uint32_t *dst, const uint32_t *bank,
                                     unsigned strip, unsigned view_width)
{
    unsigned start = strip * 8;
    for (unsigned row = (start + 2) / 5; row * 5 + 2 < start + 8; ++row) {
        const uint32_t *src = bank + (row * 5 + 2 - start) * (view_width * 5 / 2);
        uint32_t *out = dst + row * view_width;
        for (unsigned x = 0; x < view_width; x += 2, src += 5) {
            out[x] = src[1];
            out[x + 1] = src[3];
        }
    }
}

/* BK JPEG input SRAM uses Cr,Y1,Cb,Y0 in ascending addresses. The
 * step is 5 or 1, so the chosen pixels always alternate even/odd. */
static inline void camera_convert_row(uint32_t *dst, const uint32_t *src, unsigned width,
                                      bool packed, uint8_t *luma)
{
    for (unsigned x = 0; x < width; x += 2) {
        uint32_t a = *src++, b = packed ? a : *src++;
        if (luma) {
            luma[x] = a >> 24;
            luma[x + 1] = b >> 8;
        }
        uint32_t left = photo_rgb565(a >> 24, (a >> 16) & 255, a & 255);
        uint32_t right = photo_rgb565((b >> 8) & 255, (b >> 16) & 255, b & 255);
        dst[x / 2] = left | (right << 16);
    }
}

/* The normal view needs neither packed-pair selection nor a luminance ring. */
static inline void camera_convert_samples(uint32_t *dst, const uint32_t *src, unsigned width)
{
    camera_convert_row(dst, src, width, false, NULL);
}

static inline uint16_t camera_pixel(const uint8_t *row, unsigned x)
{
    const uint8_t *p = row + (x / 2) * 4;
    return photo_rgb565(p[1 + 2 * (x & 1)], p[0], p[2]);
}

/* BK JPEG PIXEL_FMT_YUYV stores each word most-significant byte first
 * in pixel order, i.e. V,Y1,U,Y0 at increasing byte addresses. */
static inline uint16_t jpeg_pixel(const uint8_t *row, unsigned x)
{
    const uint8_t *p = row + (x / 2) * 4;
    return photo_rgb565(p[3 - 2 * (x & 1)], p[2], p[0]);
}
