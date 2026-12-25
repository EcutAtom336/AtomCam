#pragma once

#include <stdint.h>

/* Provided by the board. Serialized SCCB transfers return 0 or a port error. */
int gc2145_port_read(uint8_t reg, uint8_t *value);
int gc2145_port_write(uint8_t reg, uint8_t value);
void gc2145_port_delay_ms(unsigned ms);
/* Report the last readback, including nonfatal delayed subsampling updates. */
void gc2145_port_mismatch(uint8_t reg, uint8_t actual, uint8_t expected);
