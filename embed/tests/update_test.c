/* Run against a real `make update` artifact, no device access. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "update.h"

static uint8_t file[UPDATE_CAPACITY + UPDATE_META_SIZE + 1], nor[UPDATE_CAPACITY];
static unsigned size, erases, commits;
static bool fail_erase, fail_write, bad_read, bad_header, change_source;

static bool source(void *ctx, uint32_t off, uint8_t *buf, unsigned len)
{
    assert(ctx == file && off + len <= size);
    memcpy(buf, file + off, len);
    if (change_source && erases && off > 4096) buf[0] ^= 1;
    return true;
}

static bool erase(uint32_t off)
{
    assert(off % 4096 == 0 && off < sizeof(nor));
    if (fail_erase) return false;
    ++erases;
    memset(nor + off, 0xff, 4096);
    return true;
}

static bool program(uint32_t off, const uint8_t *buf, unsigned len)
{
    assert(off + len <= sizeof(nor) && nor[0] == 0xff);
    if (fail_write) return false;
    if (!off) ++commits;
    for (unsigned i = 0; i < len; ++i) assert(nor[off + i] == 0xff);
    memcpy(nor + off, buf, len);
    return true;
}

static bool readback(uint32_t off, uint8_t *buf, unsigned len)
{
    assert(off + len <= sizeof(nor));
    memcpy(buf, nor + off, len);
    if (off ? bad_read : bad_header) buf[0] ^= 1;
    return true;
}

static int last_percent = -1;

static void progress(void *ctx, unsigned percent)
{
    assert(ctx == nor && percent <= 100);
    assert(last_percent < 0 ? percent == 0 : (int)percent > last_percent);
    if (percent == 100) {
        assert(last_percent > 0);
        assert(!memcmp(file + UPDATE_META_SIZE, nor, size - UPDATE_META_SIZE));
    }
    last_percent = (int)percent;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    FILE *f = fopen(argv[1], "rb");
    assert(f);
    size = fread(file, 1, sizeof(file), f);
    assert(feof(f) && size > 4096 && !ferror(f));
    fclose(f);
    const update_io_t io = {file, source, erase, program, readback, progress, nor};
    const unsigned tag = UPDATE_META_SIZE;
    char target[UPDATE_ID_SIZE];
    assert(!update_filename("UPDATE.ACM", target));
    assert(!update_filename("UPDATE_1234567_20260101-000000.ACM.staged", target));
    assert(!update_filename("UPDATE_abcdefg_20260101-000000.ACM", target));
    assert(update_filename("UPDATE_1234567_20260101-000000.ACM", target));
    assert(!strcmp(target, "1234567_20260101-000000"));
    assert(update_filename("UPDATE_1234567-dirty_20260101-000000.ACM", target));
    const char *name = strrchr(argv[1], '/');
    assert(update_filename(name ? name + 1 : argv[1], target));
    assert(update_stage(&io, size, "wrong"));
    assert(update_stage(&io, 0, target) && update_stage(&io, size - 1, target));
    assert(update_stage(&io, UPDATE_CAPACITY + tag + 1, target));
    unsigned faults[] = {0, 21, 60, tag, tag + 32, tag + 92, size - 1};
    for (unsigned i = 0; i < sizeof(faults) / sizeof(*faults); ++i) {
        file[faults[i]] ^= 1;
        assert(update_stage(&io, size, target));
        file[faults[i]] ^= 1;
    }
    assert(!erases && !commits && last_percent == -1);
    bool *failures[] = {&fail_erase, &fail_write, &bad_read, &change_source, &bad_header};
    for (unsigned i = 0; i < sizeof(failures) / sizeof(*failures); ++i) {
        erases = 0;
        *failures[i] = true;
        assert(update_stage(&io, size, target));
        assert(nor[0] != 'R');
        assert(last_percent >= 0 && last_percent < 100);
        last_percent = -1;
        *failures[i] = false;
    }
    assert(commits == 1); /* Only the failed header verification reached commit. */
    assert(!update_stage(&io, size, target));
    assert(last_percent == 100);
    assert(commits == 2 && !memcmp(file + tag, nor, size - tag));
    puts("OTA staging tests passed");
}
