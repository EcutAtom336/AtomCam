#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Read-only internal or removable disk, used only while the full app owns the filesystem. */
#define BSP_FONT_PATH "/system/fonts/ui.acf"
#define BSP_TTF_PATH "/system/fonts/ui.ttf"
typedef enum { BSP_FONT_ACF, BSP_FONT_TTF, BSP_FONT_TF_TTF } bsp_font_source_t;
uint32_t bsp_font_open(bsp_font_source_t source, bool fast_seek); /* byte count or zero */
bool bsp_font_read(uint32_t offset, void *buffer, uint32_t bytes);
void bsp_font_close(void);
#ifdef ATOMCAM_EMBEDDED
typedef struct { uint32_t clmt_words, map_us, seek_us, read_us; } bsp_font_io_t;
bsp_font_io_t bsp_font_io(void);
#endif
/* Serialize the shared glyph cache across LVGL draw workers. */
bool bsp_font_lock(void);
void bsp_font_unlock(void);
