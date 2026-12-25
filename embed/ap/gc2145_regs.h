#pragma once

#include <stdint.h>

typedef struct {
    uint8_t reg;
    uint8_t val;
} sensor_reg_t;

/* The final entry is {0xff, 0xff}. */
extern const sensor_reg_t gc2145_init_regs[];
extern const sensor_reg_t gc2145_480x320_regs[];
