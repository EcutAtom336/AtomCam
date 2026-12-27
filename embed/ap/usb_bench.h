#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Only enter after closing HID. A failed open retains registration: retry
 * before switching USB personalities, just like the SDK's other devices. */
bool usb_bench_open(void);
bool usb_bench_close(void);

typedef struct {
    const char *link;
    unsigned in_tenths, out_tenths; /* MiB/s, from the host perspective */
} usb_bench_sample_t;

bool usb_bench_sample(uint32_t now, usb_bench_sample_t *sample);
