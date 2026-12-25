#pragma once

#include "storage.h"

/* Both calls require the storage lock. Preparing an existing range is a no-op;
 * only photo_reserve_id consumes a number. */
FRESULT photo_prepare_ids(unsigned drive, WORD mount_id, const char *dir);
FRESULT photo_reserve_id(unsigned drive, WORD mount_id, const char *dir, unsigned *id);
