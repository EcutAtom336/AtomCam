/* cc -std=c11 -Iembed/ap embed/tests/nand_diag_frame_test.c -o /tmp/nand-frame && /tmp/nand-frame */
#include <assert.h>
#include <string.h>
#include "nand_diag_frame.h"

static void test_fast_dma(void)
{
    uint16_t table[256];
    nand_diag_crc_table(table);
    uint32_t seed = 7258;
    for (unsigned n = 0; n < 256; ++n) {
        uint8_t expected[514], data[512];
        uint16_t crc = 0;
        for (unsigned i = 0; i < 512; ++i) {
            seed = seed * 1664525u + 1013904223u;
            expected[i] = n < 2 ? (uint8_t)(255 * n) : (uint8_t)(seed >> 24);
            crc = sd_data_crc(crc, expected[i]);
        }
        expected[512] = crc >> 8;
        expected[513] = (uint8_t)crc;
        memcpy(data, expected, sizeof(data));
        assert(nand_diag_finish_sector(data, NULL, table) == crc);
        assert(!memcmp(data, expected, sizeof(data)));
        uint8_t carry = 0xfc | (expected[0] >> 7);
        for (unsigned i = 0; i < 512; ++i)
            data[i] = (expected[i] << 1) | (expected[i + 1] >> 7);
        assert(nand_diag_finish_sector(data, &carry, table) == crc);
        assert(!memcmp(data, expected, sizeof(data)));
        assert(nand_diag_realign(&carry, (uint8_t)(crc >> 7)) == expected[512]);
        assert(nand_diag_realign(&carry, (uint8_t)((crc << 1) | 1)) == expected[513]);
    }
}

static void test_token_batches(void)
{
    uint16_t table[256];
    nand_diag_crc_table(table);
    for (unsigned shifted = 0; shifted < 2; ++shifted) {
        for (unsigned pos = 0; pos < 64; ++pos) {
            uint8_t frame[64 + 512 + 3], raw[sizeof(frame)], data[512];
            memset(frame, 0xff, sizeof(frame));
            frame[pos] = 0xfe;
            uint16_t crc = 0;
            for (unsigned i = 0; i < 512; ++i) {
                frame[pos + 1 + i] = (uint8_t)(pos * 137 + i);
                crc = sd_data_crc(crc, frame[pos + 1 + i]);
            }
            frame[pos + 513] = crc >> 8;
            frame[pos + 514] = (uint8_t)crc;
            for (unsigned i = 0; i + 1 < sizeof(frame); ++i)
                raw[i] = shifted ? (frame[i] << 1) | (frame[i + 1] >> 7) : frame[i];
            uint8_t prev = 0xff, token;
            uint8_t *carry = shifted ? &prev : NULL;
            unsigned offset = 0, used;
            do {
                assert(offset <= pos);
                used = nand_diag_scan_token(raw + offset, 16, carry, &token);
                offset += 16;
            } while (token == 0xff);
            assert(token == 0xfe && offset - 16 + used == pos + 1);
            unsigned prefix = 16 - used;
            memcpy(data, raw + offset - prefix, prefix);
            if (prefix) {
                memcpy(data + prefix, raw + offset, 32 - prefix);
                offset += 32 - prefix;
                prefix = 32;
            }
            memcpy(data + prefix, raw + offset, 512 - prefix);
            assert(nand_diag_finish_sector(data, carry, table) == crc);
            assert(!memcmp(data, frame + pos + 1, 512));
            if (shifted) assert(nand_diag_realign(carry, raw[pos + 513]) == (crc >> 8));
        }
    }
    const uint8_t error[] = {0xff, 0x0b, 0xfe};
    uint8_t token;
    assert(nand_diag_scan_token(error, 3, NULL, &token) == 2 && token == 0x0b);
}

static void test_pipe(void)
{
    uint16_t table[256];
    nand_diag_crc_table(table);
    for (unsigned shifted = 0; shifted < 2; ++shifted) {
        for (unsigned bad = 0; bad <= 2; ++bad) {
            uint8_t data[2][512], live = 0xff;
            nand_diag_pending_t pending = {0};
            for (unsigned b = 0; b < 2; ++b) {
                uint8_t frame[516] = {0xfe};
                uint16_t crc = 0;
                for (unsigned i = 0; i < 512; ++i) {
                    frame[i + 1] = (uint8_t)(i + b * 193);
                    crc = sd_data_crc(crc, frame[i + 1]);
                }
                frame[513] = crc >> 8;
                frame[514] = (uint8_t)crc;
                frame[515] = 0xff;
                if (shifted) {
                    for (unsigned i = 0; i < 515; ++i)
                        frame[i] = (frame[i] << 1) | (frame[i + 1] >> 7);
                    assert(nand_diag_realign(&live, frame[0]) == 0xfe);
                }
                memcpy(data[b], frame + 1, 512);
                if (b == bad) data[b][123] ^= 4;
                if (b) {
                    uint8_t saved = live;
                    assert(nand_diag_verify_pending(&pending, table) == (bad != 0));
                    assert(!pending.data && live == saved);
                }
                nand_diag_defer(&pending, data[b], shifted ? &live : NULL);
                pending.wire = shifted ? nand_diag_realign(&live, frame[513]) : frame[513];
                pending.wire = (pending.wire << 8) | (shifted ? nand_diag_realign(&live, frame[514]) : frame[514]);
                assert(pending.wire == crc);
            }
            assert(nand_diag_verify_pending(&pending, table) == (bad != 1));
            assert(!pending.data);
        }
    }
}

static void test_ds_copy(void)
{
    uint16_t table[256];
    nand_diag_crc_table(table);
    uint8_t slots[2][512], out[1026];
    nand_diag_pending_t p = {0};
    memset(out, 0xa5, sizeof(out));
    for (unsigned b = 0; b < 3; ++b) {
        uint8_t *slot = slots[p.data == slots[0]];
        memset(slot, b, 512);
        if (b) assert(nand_diag_verify_pending(&p, table));
        nand_diag_defer(&p, slot, NULL);
        p.dst = out + 1 + (b % 2) * 512;
        p.wire = 0;
        for (unsigned i = 0; i < 512; ++i) p.wire = sd_data_crc(p.wire, slot[i]);
    }
    p.wire ^= 1;
    assert(!nand_diag_verify_pending(&p, table));
    assert(!p.data && out[0] == 0xa5 && out[1025] == 0xa5);
    for (unsigned i = 0; i < 1024; ++i) assert(out[i + 1] == i / 512);
}

int main(void)
{
    test_ds_copy();
    test_pipe();
    test_token_batches();
    test_fast_dma();
    const uint8_t warm[] = {0xfe, 0x03}, idle[] = {0xff, 0x01}, erase[] = {0xff, 0x03};
    assert(nand_diag_early_idle(warm, sizeof(warm)));
    assert(!nand_diag_early_idle(warm, 1));
    assert(!nand_diag_early_idle(idle, sizeof(idle)));
    assert(!nand_diag_early_idle(erase, sizeof(erase)));
    uint8_t prev = 0xff;
    assert(nand_diag_realign(&prev, warm[0]) == 0xff);
    assert(nand_diag_realign(&prev, warm[1]) == 0x01);
    const uint8_t cmd8[] = {0xfe, 0x02, 0x00, 0x00, 0x03, 0x55};
    const uint8_t r7[] = {0xff, 0x01, 0x00, 0x00, 0x01, 0xaa};
    prev = 0xff;
    for (unsigned i = 0; i < sizeof(cmd8); ++i)
        assert(nand_diag_realign(&prev, cmd8[i]) == r7[i]);

    uint8_t raw[544], frame[516] = {0, 0xfe};
    uint16_t crc = 0;
    for (unsigned i = 0; i < 512; ++i) {
        frame[i + 2] = (uint8_t)(i * 37 + 11);
        crc = sd_data_crc(crc, frame[i + 2]);
    }
    frame[514] = crc >> 8;
    frame[515] = (uint8_t)crc;
    nand_diag_frame_t f;
    for (unsigned start = 0; start < 64; ++start) {
        memset(raw, 0xff, sizeof(raw));
        for (unsigned bit = 0; bit < sizeof(frame) * 8; ++bit)
            if (!(frame[bit / 8] & (0x80u >> (bit % 8))))
                raw[(start + bit) / 8] &= ~(0x80u >> ((start + bit) % 8));
        if (start == 7) {
            assert(raw[0] == 0xfe && raw[1] == 0x01);
            uint8_t carry = 0xff;
            assert(nand_diag_realign(&carry, raw[0]) == 0xff);
            for (unsigned i = 0; i < sizeof(frame); ++i)
                assert(nand_diag_realign(&carry, raw[i + 1]) == frame[i]);
        }
        assert(nand_diag_decode(raw, sizeof(raw), frame + 2, &f));
        assert(f.r1_bit == start && f.match && f.crc == crc && f.wire_crc == crc);
        raw[20] ^= 1;
        assert(nand_diag_decode(raw, sizeof(raw), frame + 2, &f));
        assert(!f.match && f.crc != f.wire_crc);
        assert(!nand_diag_decode(raw, 510, frame + 2, &f));
    }
    /* Two blocks with idle bytes before both tokens. Carry must survive
     * burst, token, payload, CRC and block boundaries. */
    uint8_t stream[1040], carry = 0xff;
    memset(stream, 0xff, sizeof(stream));
    stream[1] = 0;
    memcpy(stream + 5, frame + 1, sizeof(frame) - 1);
    memcpy(stream + 523, frame + 1, sizeof(frame) - 1);
    for (unsigned i = 0; i + 1 < sizeof(stream); ++i) {
        uint8_t byte = (stream[i] << 1) | (stream[i + 1] >> 7);
        assert(nand_diag_realign(&carry, byte) == stream[i]);
    }
    memset(raw, 0xff, sizeof(raw));
    assert(!nand_diag_decode(raw, sizeof(raw), frame + 2, &f));
    raw[1] = 1;
    assert(!nand_diag_decode(raw, sizeof(raw), frame + 2, &f) && f.r1 == 1);
    raw[1] = 0;
    memcpy(raw + 7, frame + 1, sizeof(frame) - 1);
    assert(nand_diag_decode(raw, sizeof(raw), frame + 2, &f) && f.match && f.crc == f.wire_crc);
}
