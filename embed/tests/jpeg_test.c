#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "jpeg_header.h"
#include "photo_pixels.h"

int main(void)
{
    /* Header fixture only: entropy decoding belongs to the hardware. */
    uint8_t jpeg[] = {
        0xff, 0xd8, 0xff, 0xe0, 0, 4, 0xff, 0xc0,
        0xff, 0xc0, 0, 17, 8, 1, 64, 1, 224, 3,
        1, 0x21, 0, 2, 0x11, 1, 3, 0x11, 1,
        0xff, 0xda, 0, 12, 3, 1, 0, 2, 0x11, 3, 0x11, 0, 63, 0,
        0x17, 0xff, 0xd9, 0, 0, 0
    };
    uint32_t w, h;
    unsigned size = jpeg_trim_padding(jpeg, sizeof(jpeg));
    assert(size == sizeof(jpeg) - 3);
    assert(jpeg_dimensions(jpeg, size, &w, &h) && w == 480 && h == 320);
    for (unsigned i = 0; i < size; ++i) assert(!jpeg_dimensions(jpeg, i, &w, &h));
    const uint8_t invalid[][2] = {{4, 255}, {5, 1}, {9, 0xc2}, {11, 16}, {12, 12},
                                  {13, 32}, {16, 225}, {19, 0x22}, {30, 1}, {43, 0}};
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        uint8_t copy[sizeof(jpeg)];
        memcpy(copy, jpeg, sizeof(copy));
        copy[invalid[i][0]] = invalid[i][1];
        assert(!jpeg_dimensions(copy, size, &w, &h));
    }
    jpeg[13] = 4; jpeg[14] = 0xb0;
    jpeg[15] = 6; jpeg[16] = 0x40;
    assert(jpeg_dimensions(jpeg, size, &w, &h) && w == 1600 && h == 1200);
    jpeg[14] += 8;
    assert(!jpeg_dimensions(jpeg, size, &w, &h));
    uint8_t row[40], view[8];
    for (unsigned i = 0; i < sizeof(row); ++i) row[i] = i;
    camera_sample_row_5x(view, row, 4);
    const uint8_t expected[] = {8, 5, 10, 15, 28, 25, 30, 35};
    assert(memcmp(view, expected, sizeof(view)) == 0);
    const uint8_t raw[] = {128, 16, 128, 235, 90, 81, 240, 81};
    const uint8_t decoded[] = {128, 235, 128, 16, 240, 81, 90, 81};
    assert(camera_pixel(raw, 0) == 0 && camera_pixel(raw, 1) == 0xffff);
    assert(camera_pixel(raw, 2) == 0xf800);
    for (unsigned x = 0; x < 4; ++x) assert(camera_pixel(raw, x) == jpeg_pixel(decoded, x));
    puts("JPEG header and pixel tests passed");
}
