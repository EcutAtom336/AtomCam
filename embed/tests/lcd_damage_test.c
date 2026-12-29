/* cc -std=c11 -Wall -Wextra -Werror -Iembed/ap embed/tests/lcd_damage_test.c -o /tmp/lcd-test && /tmp/lcd-test */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "lcd_damage.h"

enum { W = LCD_VIEW_WIDTH, H = LCD_VIEW_HEIGHT, TILE = LCD_TILE_SIZE };
static uint16_t draw[W * H], native[2][W * H];
static lcd_damage_t stale[2];

static void update(int x1, int y1, int x2, int y2, uint16_t seed)
{
    for (int y = y1; y <= y2; ++y)
        for (int x = x1; x <= x2; ++x)
            draw[y * W + x] = (uint16_t)(seed + y * W + x);
    for (int i = 0; i < 2; ++i)
        lcd_damage_add(&stale[i], x1, y1, x2, y2);
}

/* Compare every submitted pixel with an independent full-frame rotation. */
static void present(int slot)
{
    copy_native(native[slot], draw, &stale[slot]);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
            assert(native[slot][(W - 1 - x) * H + y] == draw[y * W + x]);
    for (int row = 0; row < H / LCD_TILE_SIZE; ++row)
        assert(stale[slot].rows[row] == 0);
}

int main(void)
{
    /* Sentinel pixels outside two corner tiles must not be copied. */
    memset(draw, 0xff, sizeof(draw));
    lcd_damage_add(&stale[0], -1, -1, 0, 0);
    lcd_damage_add(&stale[0], W - 1, H - 1, W, H);
    copy_native(native[0], draw, &stale[0]);
    for (int x = 0; x < W; ++x)
        for (int y = 0; y < H; ++y) {
            int copied = (x < TILE && y < TILE) || (x >= W - TILE && y >= H - TILE);
            assert(native[0][(W - 1 - x) * H + y] == (copied ? UINT16_MAX : 0));
        }

    /* First use of each slot must populate even untouched background pixels. */
    for (int i = 0; i < 2; ++i)
        lcd_damage_add(&stale[i], 0, 0, W - 1, H - 1);
    update(15, 15, 16, 16, 1);
    present(0);
    update(20, 18, 31, 47, 2);
    present(1);

    /* Multiple DIRECT areas and further renders while both slots are busy. */
    update(0, 0, 0, 0, 3);
    update(319, 239, 319, 239, 4);
    update(24, 32, 32, 48, 5);
    present(0);
    present(0); /* Rejected submission: retry without another render. */
    update(0, 0, 12, 1, 6);
    present(0); /* Or retry after rendering a new area. */
    update(101, 100, 200, 190, 7);
    present(1); /* Slot 1 still needs every intervening update. */

    for (int n = 1; n <= 500; ++n) {
        int x = (n * 73) % (W - 16), y = (n * 43) % (H - 12);
        update(x, y, x + n % 17, y + n % 13, (uint16_t)(n + 7));
        if (n % 29 == 0) update(0, 0, W - 1, H - 1, (uint16_t)(n + 1234));
        present(n % 2);
    }
    puts("LCD dirty tile and alternating frame tests passed");
}
