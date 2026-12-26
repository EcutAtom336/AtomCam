#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Read-only internal disk, used only while the full app owns the filesystem. */
#define BSP_FONT_PATH "/system/fonts/ui.acf"
uint32_t bsp_font_open(void); /* byte count or zero */
bool bsp_font_read(uint32_t offset, void *buffer, uint32_t bytes);
void bsp_font_close(void);
/* Serialize the shared glyph cache across LVGL draw workers. */
bool bsp_font_lock(void);
void bsp_font_unlock(void);
