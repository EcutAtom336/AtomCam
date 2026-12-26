#pragma once

#include <common/bk_err.h>
#include <stdbool.h>

#define ATOMCAM_GC2145_WIDTH  1600u
#define ATOMCAM_GC2145_HEIGHT 1200u

/* Probe and configure the GC2145 for 1600x1200 YUYV, with active-high syncs.
 * Leaves the sensor clocked and keeps exclusive ownership of I2C1 until
 * shutdown. Repeated calls are harmless.
 * Only the AP camera owner (or the earlier boot probe) may call these APIs. */
bk_err_t atomcam_gc2145_boot(void);
void atomcam_gc2145_shutdown(void);
