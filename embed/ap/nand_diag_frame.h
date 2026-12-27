#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "sd_crc.h"

/* An HS reply starting one bit early puts the next byte's MSB in the
 * previous byte's LSB. Seed with 0xff once per command, not per burst. */
static inline uint8_t nand_diag_realign(uint8_t *previous, uint8_t raw)
{
    uint8_t aligned = (uint8_t)((*previous << 7) | (raw >> 1));
    *previous = raw;
    return aligned;
}

/* Decode only up to the first non-idle byte. Any bytes after it must
 * remain raw for the fused payload/CRC pass. Return bytes consumed. */
static inline unsigned nand_diag_scan_token(const uint8_t *raw, unsigned len,
                                            uint8_t *carry, uint8_t *token)
{
    *token = 0xff;
    for (unsigned i = 0; i < len; ++i) {
        *token = carry ? nand_diag_realign(carry, raw[i]) : raw[i];
        if (*token != 0xff) return i + 1;
    }
    return len;
}

/* Build once, outside the timed reads. Keep the nibble implementation as
 * the independent reference for frame validation and the original DMA run. */
static inline void nand_diag_crc_table(uint16_t table[256])
{
    for (unsigned i = 0; i < 256; ++i) table[i] = sd_data_crc(0, (uint8_t)i);
}

/* NULL carry means aligned data. Otherwise the token supplies the first bit
 * and the last raw payload byte supplies the first bit of the wire CRC. */
#if defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("O3")))
#endif
static uint16_t nand_diag_finish_sector(uint8_t data[512], uint8_t *carry,
                                        const uint16_t table[256])
{
    uint16_t crc = 0;
    unsigned prev = carry ? *carry : 0;
    for (unsigned i = 0; i < 512; ++i) {
        unsigned raw = data[i], byte = raw;
        if (carry) {
            byte = (uint8_t)((prev << 7) | (raw >> 1));
            data[i] = byte;
            prev = raw;
        }
        crc = (uint16_t)((crc << 8) ^ table[(crc >> 8) ^ byte]);
    }
    if (carry) *carry = (uint8_t)prev;
    return crc;
}

/* One delayed CRC check. Save the raw token byte for the CPU, but advance
 * the live SPI carry immediately so the trailer/next token decode normally. */
typedef struct {
    uint8_t *data;
    uint8_t *dst; /* Optional caller buffer; publish only after CRC passes. */
    uint8_t token;
    bool shifted;
    uint16_t wire;
} nand_diag_pending_t;

static inline void nand_diag_defer(nand_diag_pending_t *p, uint8_t data[512], uint8_t *carry)
{
    p->data = data;
    p->dst = NULL;
    p->shifted = carry != NULL;
    if (carry) {
        p->token = *carry;
        *carry = data[511];
    }
}

static inline bool nand_diag_verify_pending(nand_diag_pending_t *p, const uint16_t table[256])
{
    uint8_t *raw = p->data;
    if (!raw) return false;
    uint16_t crc = nand_diag_finish_sector(raw, p->shifted ? &p->token : NULL, table);
    p->data = NULL;
    if (crc != p->wire) return false;
    if (p->dst) memcpy(p->dst, raw, 512);
    return true;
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
