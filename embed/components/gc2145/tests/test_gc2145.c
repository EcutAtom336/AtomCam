/* Host SCCB fake. Build command in embed/README.md. */
#include "gc2145.h"
#include "gc2145_port.h"
#include "gc2145_regs.h"
#include <assert.h>
#include <stdio.h>

static uint8_t page, regs[256];
static unsigned writes, elapsed, warnings;
static uint32_t trace = 2166136261u;
static int fail_write, fail_read = -1, stale_ratio, wrong_width;

int gc2145_port_write(uint8_t reg, uint8_t value)
{
    ++writes;
    if (fail_write) return -7;
    trace = (trace ^ reg) * 16777619u;
    trace = (trace ^ value) * 16777619u;
    if (reg == GC2145_PAGE) page = value & 3;
    if (page == 0 || reg >= 0xf0) regs[reg] = value;
    return 0;
}

int gc2145_port_read(uint8_t reg, uint8_t *value)
{
    if (reg == fail_read) return -8;
    *value = regs[reg];
    if (reg == GC2145_SUBSAMPLE && stale_ratio) {
        --stale_ratio;
        *value = 0x11;
    }
    if (reg == GC2145_OUT_W && wrong_width) *value ^= 1;
    return 0;
}

void gc2145_port_delay_ms(unsigned ms) { elapsed += ms; }
void gc2145_port_mismatch(uint8_t reg, uint8_t actual, uint8_t expected)
{
    assert(reg == GC2145_SUBSAMPLE || reg == GC2145_OUT_W);
    assert(actual != expected);
    ++warnings;
}

static unsigned pair(unsigned reg) { return (regs[reg] << 8) | regs[reg + 1]; }

int main(void)
{
    uint16_t id;
    regs[0xf0] = 0x21;
    regs[0xf1] = 0x45;
    assert(gc2145_read_id(&id) == 0 && id == GC2145_CHIP_ID);
    assert(gc2145_init(0, 320, GC2145_YUYV) != 0);
    assert(gc2145_set_mode(1602, 1200, GC2145_YUYV) != 0);
    assert(gc2145_set_mode(480, 319, GC2145_YUYV) != 0);
    assert(gc2145_set_mode(480, 320, (gc2145_format_t)2) != 0);
    assert(writes == 0);

    stale_ratio = 1;
    assert(gc2145_init(480, 320, GC2145_YUYV) == 0);
    /* FNV-1a of the register/value byte stream in ffda497, including reset. */
    assert(writes == 608 && trace == 0x146408edu);
    assert(elapsed == 300 && warnings == 0);
    assert(pair(GC2145_ROW) == 280 && pair(GC2145_COL) == 320);
    assert(pair(GC2145_WIN_W) == 976 && pair(GC2145_WIN_H) == 648);

    const unsigned sizes[][3] = {
        {96,96,0x33}, {160,120,0x33}, {128,128,0x33}, {176,144,0x33},
        {240,176,0x33}, {240,240,0x33}, {320,240,0x22}, {320,320,0x22},
        {400,296,0x22}, {480,320,0x22}, {640,480,0x22}, {800,600,0x22},
        {1024,768,0x33}, {1280,720,0x11}, {1280,1024,0x11}, {1600,1200,0x11},
        {896,640,0x77}, {960,720,0x55},
    };
    for (unsigned i = 0; i < sizeof sizes / sizeof sizes[0]; ++i) {
        const unsigned *s = sizes[i];
        unsigned before = writes;
        assert(gc2145_set_mode(s[0], s[1], GC2145_RGB565) == 0);
        assert(writes == before + 25 + (s[0] == 1600 ? 19 : 0) && regs[GC2145_FORMAT] == 6);
        assert(pair(GC2145_OUT_W) == s[0] && pair(GC2145_OUT_H) == s[1]);
        assert(regs[GC2145_SUBSAMPLE] == s[2]);
    }
    assert(gc2145_init(1600, 1200, GC2145_YUYV) == 0);
    assert(regs[0xf8] == 0x84 && regs[0xfa] == 0);
    /* UXGA direct JPEG: the measured 22 fps mode uses HB=224, VB=32. */
    assert(pair(0x05) == 224 && pair(0x07) == 32);
    assert(pair(GC2145_ROW) == 0 && pair(GC2145_COL) == 0);
    assert(regs[GC2145_SUBSAMPLE] == 0x11 && regs[GC2145_FORMAT] == 2);
    stale_ratio = 3;
    assert(gc2145_set_mode(480, 320, GC2145_YUYV) == 0 && warnings == 1);
    wrong_width = 1;
    assert(gc2145_set_mode(480, 320, GC2145_YUYV) != 0 && warnings == 2);
    fail_read = GC2145_SUBSAMPLE;
    assert(gc2145_set_mode(480, 320, GC2145_YUYV) == -8);
    fail_write = 1;
    assert(gc2145_init(480, 320, GC2145_YUYV) == -7);
    puts("GC2145 host tests passed");
}
