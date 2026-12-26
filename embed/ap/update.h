#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Only offered after the host releases the internal MSC volume. */
bool update_present(void);
bool update_install(void);

/* Testable staging protocol. The file includes an AtomCam layout tag;
 * the bootloader sees the unmodified SDK RBL starting at OTA offset 0. */
typedef struct {
    void *ctx;
    bool (*file_read)(void *, uint32_t, uint8_t *, unsigned);
    bool (*erase_sector)(uint32_t);
    bool (*write)(uint32_t, const uint8_t *, unsigned);
    bool (*read)(uint32_t, uint8_t *, unsigned);
} update_io_t;

#define UPDATE_TAG "AtomCam-BK7258-8M-v1\n"
#define UPDATE_CAPACITY 0x2fd000u
const char *update_stage(const update_io_t *io, uint32_t file_size);
