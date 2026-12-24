#pragma once

#include <stdbool.h>

#include "atomcam_ffconf.h"
#include "ff.h"

#define ATOMCAM_STORAGE_INTERNAL "0:"
#define ATOMCAM_STORAGE_EXTERNAL "1:"

typedef enum {
    ATOMCAM_TF_UNAVAILABLE,
    ATOMCAM_TF_NOT_INSERTED,
    ATOMCAM_TF_MOUNTED,
    ATOMCAM_TF_MOUNT_FAILED,
    ATOMCAM_TF_DETECT_UNSTABLE,
} atomcam_tf_boot_status_t;

typedef struct {
    bool internal_mounted;
    atomcam_tf_boot_status_t tf;
} atomcam_storage_boot_result_t;

/* Probe/mount both volumes, then start the TF hotplug monitor. No media writes. */
atomcam_storage_boot_result_t atomcam_storage_boot(void);

/* Hold this non-recursive lock around FatFs calls on either volume (AP tasks
 * only, not ISRs or UI callbacks). Release it only after successful acquire.
 * A TF removal invalidates open handles; reopen files after reinsertion. */
bool atomcam_storage_acquire(void);
void atomcam_storage_release(void);
