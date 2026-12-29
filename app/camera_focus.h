#pragma once

#include <stdint.h>
#include "bsp_input.h"

/* 16 equal pan steps across the travel of a 320x240 window in UXGA. */
enum { FOCUS_WIDTH = 320, FOCUS_HEIGHT = 240, FOCUS_STEPS = 16 };
typedef struct {
    uint8_t col, row, sensitivity; /* sensitivity: 0 low, 1 medium, 2 high */
    bool zoom, peaking;
} focus_view_t;

/* The UI publishes one atomic word. Each DVP slot keeps its own snapshot. */
static inline uint32_t focus_request(focus_view_t v)
{
    return v.col | (v.row << 8) | (v.sensitivity << 16) | (v.zoom << 24) | (v.peaking << 25);
}

static inline focus_view_t focus_view(uint32_t request)
{
    return (focus_view_t){request & 255, (request >> 8) & 255, (request >> 16) & 255,
                          (request >> 24) & 1, (request >> 25) & 1};
}

typedef struct {
    focus_view_t view;
    bool down, enter;
    uint32_t down_at, enter_at;
} focus_controls_t;

void focus_reset(focus_controls_t *controls);
/* Return true only when the preview request changes. */
bool focus_key(focus_controls_t *controls, bsp_key_t key, bool pressed, uint32_t now);
bool focus_tick(focus_controls_t *controls, uint32_t now);

#ifdef ATOMCAM_EMBEDDED
#define FOCUS_MAX_WIDTH FOCUS_WIDTH
#else
#define FOCUS_MAX_WIDTH 2048 /* simulator window limit */
#endif

/* One worker-owned workspace, never on the camera thread's stack. */
typedef struct {
    uint8_t luma[3][FOCUS_MAX_WIDTH], mask[FOCUS_MAX_WIDTH];
    uint16_t gradient[3][FOCUS_MAX_WIDTH];
    uint64_t sum;
} focus_filter_t;

/* Fill luma[y % 3], then process rows in order starting at y=0. A non-NULL
 * mask marks peaks for output row y-2. The outer two pixels stay unmarked. */
const uint8_t *focus_row(focus_filter_t *filter, unsigned y, unsigned width, unsigned sensitivity);
/* RMS of normalized Sobel L1 magnitude, in tenths of a luma code per pixel. */
unsigned focus_score(const focus_filter_t *filter, unsigned width, unsigned height);

#ifndef ATOMCAM_EMBEDDED
unsigned focus_sim_preview(focus_view_t view, uint8_t *dst, unsigned width, unsigned height,
                           unsigned stride, const uint8_t *src, unsigned sw, unsigned sh);
#endif
