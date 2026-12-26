#include "update.h"
#include <string.h>

enum { TAG_LEN = sizeof(UPDATE_TAG) - 1, HEADER = 96, SECTOR = 4096, BLOCK = 1024 };

static uint32_t le32(const uint8_t *p)
{
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Same reflected CRC32 as the SDK's ota_packager_python.py. */
static uint32_t crc32_update(uint32_t crc, const uint8_t *p, unsigned n)
{
    while (n--) {
        crc ^= *p++;
        for (unsigned i = 0; i < 8; i++) crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
    }
    return crc;
}

const char *update_stage(const update_io_t *io, uint32_t file_size)
{
    uint8_t h[HEADER], buf[BLOCK], check[BLOCK];
    if (file_size <= TAG_LEN + HEADER || file_size > TAG_LEN + UPDATE_CAPACITY) return "size";
    if (!io->file_read(io->ctx, 0, buf, TAG_LEN) || memcmp(buf, UPDATE_TAG, TAG_LEN)) return "target";
    if (!io->file_read(io->ctx, TAG_LEN, h, HEADER)) return "header read";
    uint32_t size = file_size - TAG_LEN;
    /* Non-AB, compressed and encrypted, CP padded to 1280 KiB followed by AP. */
    if (memcmp(h, "RBL\0\x02\x01\0\0", 8) || memcmp(h + 12, "app\0", 4) ||
        le32(h + 84) <= 1280u * 1024 || le32(h + 84) > (1280u + 3072) * 1024 ||
        le32(h + 88) != size - HEADER || (size - HEADER) % 16 ||
        ~crc32_update(UINT32_MAX, h, 92) != le32(h + 92)) return "RBL header";

    /* Pass 1 rejects incomplete/corrupt files before any erase. Pass 2 also
     * checks the source again and reads back every NOR write before commit. */
    for (unsigned pass = 0; pass < 2; pass++) {
        uint32_t crc = UINT32_MAX;
        for (uint32_t pos = HEADER; pos < size;) {
            unsigned n = BLOCK - pos % BLOCK;
            if (n > size - pos) n = size - pos;
            if (!io->file_read(io->ctx, TAG_LEN + pos, buf, n)) return "file read";
            crc = crc32_update(crc, buf, n);
            if (pass) {
                if ((pos == HEADER || pos % SECTOR == 0) && !io->erase_sector(pos / SECTOR * SECTOR))
                    return "erase";
                if (!io->write(pos, buf, n) || !io->read(pos, check, n) || memcmp(buf, check, n))
                    return "payload verify";
            }
            pos += n;
        }
        if (~crc != le32(h + 76)) return "payload CRC";
    }
    /* Keep the magic erased until the entire payload has been verified. */
    if (!io->write(0, h, HEADER) || !io->read(0, check, HEADER) || memcmp(h, check, HEADER)) {
        io->erase_sector(0);
        return "header verify";
    }
    return NULL;
}
