#pragma once

#include <stdbool.h>

#include "atomcam_ffconf.h"
#include "ff.h"

#define ATOMCAM_STORAGE_INTERNAL "0:"
#define ATOMCAM_STORAGE_EXTERNAL "1:"

/* Mount internal storage and start the external card monitor. No media writes. */
void atomcam_storage_boot(void);

/* Hold this non-recursive lock around FatFs calls on either volume (AP tasks
 * only, not ISRs or UI callbacks). Release it only after successful acquire.
 * A TF removal invalidates open handles; reopen files after reinsertion. */
bool atomcam_storage_acquire(void);
void atomcam_storage_release(void);
