/* cc -std=c11 -Iembed/ap embed/tests/nand_diag_frame_test.c -o /tmp/nand-frame && /tmp/nand-frame */
#include <assert.h>
#include <string.h>
#include "nand_diag_frame.h"

int main(void)
{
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
