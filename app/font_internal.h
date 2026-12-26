#pragma once
#include "app_font.h"

typedef enum { FONT_NONE, FONT_ACF, FONT_FREETYPE, FONT_TF_TTF } font_backend_t;
typedef struct {
    uint32_t reads, bytes, misses, peak_alloc;
} font_stats_t;

extern font_stats_t font_stats;
bool font_read(uint32_t offset, void *dst, uint32_t bytes);
bool font_open_backend(font_backend_t backend, bool fast_seek);
font_backend_t font_backend(void);

bool font_ft_init(uint32_t bytes, lv_font_t *fonts);
void font_ft_deinit(void);
