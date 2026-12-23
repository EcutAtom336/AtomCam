#ifndef BSP_SETTINGS_H
#define BSP_SETTINGS_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Read a complete text file into buf, including a terminating NUL.
 * Returns 0 on success, -1 on error or if the file does not fit. */
int bsp_settings_read(char *buf, size_t cap);
/* Write exactly len bytes. Returns 0 on success, -1 on error. */
int bsp_settings_write(const char *data, size_t len);
/* Returns 0 on success, -1 on error; outputs are unchanged on failure. */
int bsp_clock_get_time(int *hour, int *minute);

#ifdef __cplusplus
}
#endif

#endif
