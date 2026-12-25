#pragma once
#include <stdint.h>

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
