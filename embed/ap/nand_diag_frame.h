#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sd_crc.h"

/* An HS reply starting one bit early puts the next byte's MSB in the
 * previous byte's LSB. Seed with 0xff once per command, not per burst. */
static inline uint8_t nand_diag_realign(uint8_t *previous, uint8_t raw)
{
    uint8_t aligned = (uint8_t)((*previous << 7) | (raw >> 1));
    *previous = raw;
    return aligned;
}

/* A raw 0x03 alone can mean IDLE + ERASE_RESET. Only the exact early
 * signature is a candidate, never sufficient to accept initialization. */
static inline bool nand_diag_early_idle(const uint8_t *raw, size_t len)
{
    return len == 2 && raw[0] == 0xfe && raw[1] == 0x03;
}

/* Offline analysis only. Bit zero is the first MISO bit after CMD17 CRC7.
 * Do not scan past a rejected R1 looking for a coincidental payload. */
typedef struct {
    unsigned r1_bit;
    uint8_t r1, token;
    uint16_t crc, wire_crc;
    bool match;
} nand_diag_frame_t;

static inline uint8_t nand_diag_byte(const uint8_t *p, unsigned shift)
{
    return (uint8_t)((p[0] << shift) | (p[1] >> (8 - shift)));
}

static inline bool nand_diag_decode(const uint8_t *raw, size_t len, const uint8_t *ref,
                                    nand_diag_frame_t *f)
{
    *f = (nand_diag_frame_t){.r1 = 0xff, .token = 0xff};
    if (len < 9) return false;
    while (f->r1_bit < 64 && (raw[f->r1_bit / 8] & (0x80u >> (f->r1_bit % 8)))) ++f->r1_bit;
    if (f->r1_bit == 64) return false;
    unsigned shift = f->r1_bit % 8;
    size_t pos = f->r1_bit / 8;
    f->r1 = nand_diag_byte(raw + pos++, shift);
    if (f->r1 != 0) return false;
    while (pos + 1 < len) {
        f->token = nand_diag_byte(raw + pos++, shift);
        if (f->token != 0xff) break;
    }
    /* One byte of lookahead for the final unaligned CRC byte. */
    if (f->token != 0xfe || len - pos < 512 + 2 + 1) return false;
    f->match = true;
    for (unsigned i = 0; i < 512; ++i) {
        uint8_t b = nand_diag_byte(raw + pos++, shift);
        f->crc = sd_data_crc(f->crc, b);
        if (b != ref[i]) f->match = false;
    }
    f->wire_crc = (nand_diag_byte(raw + pos, shift) << 8) | nand_diag_byte(raw + pos + 1, shift);
    return true;
}
