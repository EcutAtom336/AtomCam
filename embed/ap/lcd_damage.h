#pragma once

#include <stdint.h>

enum { LCD_VIEW_WIDTH = 320, LCD_VIEW_HEIGHT = 240, LCD_TILE_SIZE = 16 };
_Static_assert(LCD_VIEW_WIDTH % LCD_TILE_SIZE == 0 && LCD_VIEW_HEIGHT % LCD_TILE_SIZE == 0,
               "Native transpose requires complete tiles");
_Static_assert(LCD_VIEW_WIDTH / LCD_TILE_SIZE < 32, "Tile mask needs a spare high bit");

/* One bit per transpose tile, in LVGL coordinates. Keep a separate map for
 * each native frame: the next free frame may be several updates behind. */
typedef struct {
    uint32_t rows[LCD_VIEW_HEIGHT / LCD_TILE_SIZE];
} lcd_damage_t;

/* Inclusive DIRECT areas. Overlaps coalesce without joining distant areas. */
static inline void lcd_damage_add(lcd_damage_t *damage, int32_t x1, int32_t y1,
                                  int32_t x2, int32_t y2)
{
    if (x1 < 0) x1 = 0;
    if (y1 < 0) y1 = 0;
    if (x2 >= LCD_VIEW_WIDTH) x2 = LCD_VIEW_WIDTH - 1;
    if (y2 >= LCD_VIEW_HEIGHT) y2 = LCD_VIEW_HEIGHT - 1;
    if (x1 > x2 || y1 > y2) return;

    uint32_t mask = (1u << (x2 / LCD_TILE_SIZE + 1)) - (1u << (x1 / LCD_TILE_SIZE));
    for (int32_t row = y1 / LCD_TILE_SIZE; row <= y2 / LCD_TILE_SIZE; ++row)
        damage->rows[row] |= mask;
}

/* Reproduce MADCTL=0xA0 (MY|MV) in RAM: (x,y) becomes native (y,319-x).
 * Consume damage on copy, not on LCD release. Even a rejected submission
 * leaves this slot up to date until the next LVGL flush. */
static inline void copy_native(uint16_t *dst, const uint16_t *src, lcd_damage_t *damage)
{
    enum { W = LCD_VIEW_WIDTH, H = LCD_VIEW_HEIGHT, TILE = LCD_TILE_SIZE };
    for (unsigned y = 0; y < H; y += TILE) {
        uint32_t tiles = damage->rows[y / TILE];
        damage->rows[y / TILE] = 0;
        for (unsigned x = 0; tiles; x += TILE, tiles >>= 1) {
            if (!(tiles & 1u)) continue;
            for (unsigned i = 0; i < TILE; ++i) {
                uint16_t *row = dst + (W - 1 - x - i) * H + y;
                for (unsigned j = 0; j < TILE; ++j)
                    row[j] = src[(y + j) * W + x + i];
            }
        }
    }
}
