#pragma once

#include <stdbool.h>
#include <stdint.h>

#define UPDATE_ID_SIZE 39
#define UPDATE_PREFIX "UPDATE_"
#define UPDATE_SUFFIX ".ACM"
#define UPDATE_META_SIZE 64u

typedef enum { UPDATE_NONE, UPDATE_READY, UPDATE_SAME, UPDATE_ERROR } update_status_t;
/* Only after USB has stopped and the internal volume is mounted again. */
update_status_t update_find(char target[UPDATE_ID_SIZE]);
typedef void (*update_progress_t)(void *ctx, unsigned percent);
bool update_install(const char *target, update_progress_t progress, void *progress_ctx);
bool update_filename(const char *name, char target[UPDATE_ID_SIZE]);

/* Testable staging protocol. The file includes an AtomCam layout tag;
 * the bootloader sees the unmodified SDK RBL starting at OTA offset 0. */
typedef struct {
    void *ctx;
    bool (*file_read)(void *, uint32_t, uint8_t *, unsigned);
    bool (*erase_sector)(uint32_t);
    bool (*write)(uint32_t, const uint8_t *, unsigned);
    bool (*read)(uint32_t, uint8_t *, unsigned);
    update_progress_t progress;
    void *progress_ctx;
} update_io_t;

#define UPDATE_TAG "AtomCam-BK7258-8M-v2\n"
#define UPDATE_CAPACITY 0x2fd000u
const char *update_stage(const update_io_t *io, uint32_t file_size, const char *target);
