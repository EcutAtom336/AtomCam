#pragma once

#include "storage.h"

/* Valid only inside one synchronous FatFs call under the storage lock. */
typedef struct {
    const void *base;
    UINT bytes;
} nand_write_window_t;

static inline FRESULT nand_window_write(nand_write_window_t *window, const FATFS *nand,
                                        FIL *file, const void *src, UINT bytes, UINT *written)
{
    if (file->obj.fs == nand) *window = (nand_write_window_t){src, bytes};
    FRESULT ret = f_write(file, src, bytes, written);
    *window = (nand_write_window_t){0};
    return ret;
}

/* FatFs may issue unrelated metadata writes during f_write. Only accept
 * complete direct sectors of the caller's buffer, never its tail cache. */
static inline bool nand_window_sector(const nand_write_window_t *window, const void *src, bool multi)
{
    return multi && window->base && window->bytes >= 512u &&
           (uintptr_t)src >= (uintptr_t)window->base &&
           (uintptr_t)src - (uintptr_t)window->base <= window->bytes - 512u;
}
