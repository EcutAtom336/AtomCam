#pragma once

#include <stdint.h>

#define GC2145_SCCB_ADDR 0x3c /* 7-bit */
#define GC2145_CHIP_ID 0x2145

typedef enum { GC2145_YUYV, GC2145_RGB565 } gc2145_format_t;

/* The board owns power, reset, MCLK and bus lifetime. Calls must be serialized.
 * Stop DVP before configuring; only arm buffers after success (0). */
int gc2145_read_id(uint16_t *id);
int gc2145_init(uint16_t width, uint16_t height, gc2145_format_t format);
/* Reconfigure a previously initialized sensor without reloading its ISP table. */
int gc2145_set_mode(uint16_t width, uint16_t height, gc2145_format_t format);
