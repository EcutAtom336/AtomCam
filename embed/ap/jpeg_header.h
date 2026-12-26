#pragma once
#include <stdbool.h>
#include <stdint.h>

/* BK repeat DMA includes five trailer bytes not counted by the encoder.
 * Reject a wrapped ring before inspecting the header or EOI. */
static inline bool jpeg_dma_complete(uint32_t size, uint32_t remaining, uint32_t block, uint32_t capacity)
{
    return size && block && capacity >= 8 && size <= capacity - 8 && remaining <= block &&
           (size + 5u + remaining) % block == 0;
}

static inline unsigned jpeg_be16(const uint8_t *p)
{
    return ((unsigned)p[0] << 8) | p[1];
}

/* BK may count a few padding bytes after EOI (same window as bk_dvp). */
static inline uint32_t jpeg_trim_padding(const uint8_t *data, uint32_t size)
{
    for (unsigned i = 0; i < 10 && size >= 2; ++i, --size)
        if (jpeg_be16(data + size - 2) == 0xffd9) return size;
    return 0;
}

/* The hardware API has no output-capacity argument. Accept only a single
 * baseline 4:2:2 frame with complete MCUs, before assigning a DMA target. */
static inline bool jpeg_dimensions(const uint8_t *data, uint32_t size, uint32_t *w, uint32_t *h)
{
    if (size < 4 || jpeg_be16(data) != 0xffd8 || jpeg_be16(data + size - 2) != 0xffd9)
        return false;
    uint32_t width = 0, height = 0;
    for (uint32_t i = 2; i + 4 <= size - 2;) {
        if (data[i++] != 0xff) return false;
        while (i < size - 2 && data[i] == 0xff) ++i;
        if (i + 3 > size - 2) return false;
        unsigned marker = data[i++];
        const uint8_t *p = data + i;
        unsigned n = jpeg_be16(p);
        if (n < 2 || n > size - 2 - i) return false;
        if (marker == 0xc0) {
            if (width || n != 17 || p[2] != 8 || p[7] != 3 ||
                p[9] != 0x21 || p[12] != 0x11 || p[15] != 0x11) return false;
            height = jpeg_be16(p + 3);
            width = jpeg_be16(p + 5);
            if (!width || !height || width % 16 || height % 8 ||
                width > 2048 || height > 2048 || width * height > 1600u * 1200u) return false;
        } else if (marker == 0xda) {
            if (!width || n != 12 || p[2] != 3 || i + n >= size - 2) return false;
            *w = width;
            *h = height;
            return true;
        } else if (marker != 0xdb && marker != 0xc4 && marker != 0xdd &&
                   marker != 0xfe && (marker < 0xe0 || marker > 0xef)) return false;
        i += n;
    }
    return false;
}
