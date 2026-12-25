#pragma once

#include <stdint.h>

/* SD data CRC16, polynomial 0x1021, MSB first. Two nibbles per byte. */
static inline uint16_t sd_data_crc(uint16_t crc, uint8_t byte)
{
    static const uint16_t table[16] = {
        0x0000, 0x1021, 0x2042, 0x3063, 0x4084, 0x50A5, 0x60C6, 0x70E7,
        0x8108, 0x9129, 0xA14A, 0xB16B, 0xC18C, 0xD1AD, 0xE1CE, 0xF1EF,
    };
    crc ^= (uint16_t)byte << 8;
    crc = (uint16_t)((crc << 4) ^ table[crc >> 12]);
    return (uint16_t)((crc << 4) ^ table[crc >> 12]);
}
