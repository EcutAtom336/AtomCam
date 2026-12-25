#pragma once

/* GC2145 system and page 0 registers. Paired dimensions are high byte first. */
enum {
    GC2145_ID_H = 0xf0, GC2145_ID_L = 0xf1, GC2145_PADS = 0xf2,
    GC2145_PAGE = 0xfe,
    GC2145_ROW = 0x09, GC2145_COL = 0x0b,
    GC2145_WIN_H = 0x0d, GC2145_WIN_W = 0x0f,
    GC2145_FORMAT = 0x84, GC2145_SYNC = 0x86, GC2145_CROP = 0x90,
    GC2145_OUT_H = 0x95, GC2145_OUT_W = 0x97,
    GC2145_SUBSAMPLE = 0x99, GC2145_SUB_ROWS = 0x9b, GC2145_SUB_COLS = 0x9f,
};
