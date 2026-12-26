#include "update.h"
#include <string.h>

enum { TAG_LEN = sizeof(UPDATE_TAG) - 1, HEADER = 96, SECTOR = 4096, BLOCK = 1024 };
_Static_assert(TAG_LEN + UPDATE_ID_SIZE + 4 == UPDATE_META_SIZE, "ACM header layout");

bool update_filename(const char *name, char target[UPDATE_ID_SIZE])
{
    const unsigned prefix = sizeof(UPDATE_PREFIX) - 1, suffix = sizeof(UPDATE_SUFFIX) - 1;
    size_t len = strlen(name);
    if (len < prefix + 7 + 16 + suffix || len >= prefix + UPDATE_ID_SIZE + suffix ||
        strncmp(name, UPDATE_PREFIX, prefix) || strcmp(name + len - suffix, UPDATE_SUFFIX)) return false;
    const char *id = name + prefix;
    len -= prefix + suffix;
    size_t hash = len - 16;
    if (hash >= 13 && !memcmp(id + hash - 6, "-dirty", 6)) hash -= 6;
    if (hash < 7 || hash > 16 || (strspn(id, "0123456789abcdef") != hash &&
        !(hash == 7 && !memcmp(id, "unknown", 7)))) return false;
    const char *time = id + len - 16;
    if (time[0] != '_' || strspn(time + 1, "0123456789") != 8 || time[9] != '-' ||
        strspn(time + 10, "0123456789") != 6) return false;
    memcpy(target, id, len);
    target[len] = 0;
    return true;
}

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

const char *update_stage(const update_io_t *io, uint32_t file_size, const char *target)
{
    uint8_t h[HEADER], buf[BLOCK], check[BLOCK];
    if (file_size <= UPDATE_META_SIZE + HEADER || file_size > UPDATE_META_SIZE + UPDATE_CAPACITY) return "size";
    if (!io->file_read(io->ctx, 0, buf, UPDATE_META_SIZE) || memcmp(buf, UPDATE_TAG, TAG_LEN) ||
        strncmp((const char *)buf + TAG_LEN, target, UPDATE_ID_SIZE)) return "target";
    if (!io->file_read(io->ctx, UPDATE_META_SIZE, h, HEADER)) return "header read";
    uint32_t crc_meta = crc32_update(UINT32_MAX, buf, UPDATE_META_SIZE - 4);
    if (~crc32_update(crc_meta, h, HEADER) != le32(buf + UPDATE_META_SIZE - 4)) return "metadata CRC";
    uint32_t size = file_size - UPDATE_META_SIZE;
    /* Non-AB, compressed and encrypted, CP padded to 1280 KiB followed by AP. */
    if (memcmp(h, "RBL\0\x02\x01\0\0", 8) || memcmp(h + 12, "app\0", 4) ||
        le32(h + 84) <= 1280u * 1024 || le32(h + 84) > (1280u + 3072) * 1024 ||
        le32(h + 88) != size - HEADER || (size - HEADER) % 16 ||
        ~crc32_update(UINT32_MAX, h, 92) != le32(h + 92)) return "RBL header";

    /* Pass 1 rejects incomplete/corrupt files before any erase. Pass 2 also
     * checks the source again and reads back every NOR write before commit. */
    for (unsigned pass = 0; pass < 2; pass++) {
        uint32_t crc = UINT32_MAX;
        unsigned percent = 0;
        if (pass && io->progress) io->progress(io->progress_ctx, 0);
        for (uint32_t pos = HEADER; pos < size;) {
            unsigned n = BLOCK - pos % BLOCK;
            if (n > size - pos) n = size - pos;
            if (!io->file_read(io->ctx, UPDATE_META_SIZE + pos, buf, n)) return "file read";
            crc = crc32_update(crc, buf, n);
            if (pass) {
                if ((pos == HEADER || pos % SECTOR == 0) && !io->erase_sector(pos / SECTOR * SECTOR))
                    return "erase";
                if (!io->write(pos, buf, n) || !io->read(pos, check, n) || memcmp(buf, check, n))
                    return "payload verify";
            }
            pos += n;
            if (pass && io->progress) {
                /* Count verified bytes only; the header is written last. */
                unsigned next = (pos - HEADER) * 100u / size;
                if (next != percent) {
                    percent = next;
                    io->progress(io->progress_ctx, percent);
                }
            }
        }
        if (~crc != le32(h + 76)) return "payload CRC";
    }
    /* Keep the magic erased until the entire payload has been verified. */
    if (!io->write(0, h, HEADER) || !io->read(0, check, HEADER) || memcmp(h, check, HEADER)) {
        io->erase_sector(0);
        return "header verify";
    }
    if (io->progress) io->progress(io->progress_ctx, 100);
    return NULL;
}
