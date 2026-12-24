#pragma once

#include <common/bk_err.h>

/* AP boot only: probe the board's GC2145 and load its DVP sensor registers.
 * Leaves the sensor clocked on success; does not start DVP capture. */
bk_err_t atomcam_gc2145_boot(void);
