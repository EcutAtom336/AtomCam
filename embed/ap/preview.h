#pragma once

#include "camera_focus.h"
#include "photo_pixels.h"

/* YUYV SRAM: 800 words per row. Keep the two pixels of each 5x pair
 * packed together; in particular don't double the ISR's PSRAM writes. */
enum {
    PREVIEW_PAN_X = FOCUS_WIDTH * 4 / FOCUS_STEPS,
    PREVIEW_PAN_Y = FOCUS_HEIGHT * 4 / FOCUS_STEPS,
    PREVIEW_PITCH = FOCUS_WIDTH * 5 / 2
};
_Static_assert(PREVIEW_PAN_X % 2 == 0, "Crop must start on a 4:2:2 pair");

static inline bool preview_strip_visible(focus_view_t view, unsigned strip)
{
    unsigned top = view.row * PREVIEW_PAN_Y;
    return strip * 8 < top + FOCUS_HEIGHT && strip * 8 + 8 > top;
}

static inline void preview_pick_strip(uint32_t *dst, const uint32_t *bank,
                                      unsigned strip, focus_view_t view)
{
    if (!view.zoom) {
        camera_pick_strip(dst, bank, strip, FOCUS_WIDTH);
        return;
    }
    unsigned top = view.row * PREVIEW_PAN_Y;
    unsigned start = strip * 8;
    for (unsigned i = 0; i < 8; ++i) {
        unsigned row = start + i - top;
        if (row >= FOCUS_HEIGHT) continue;
        const uint32_t *src = bank + i * PREVIEW_PITCH + view.col * PREVIEW_PAN_X / 2;
        uint32_t *out = dst + row * (FOCUS_WIDTH / 2);
        for (unsigned x = 0; x < FOCUS_WIDTH / 2; ++x) out[x] = src[x];
    }
}

/* Worker only. Convert straight into the owned RGB565 target. In peaking
 * mode extract Y from the same words and touch only sparse red pixels again. */
static inline unsigned preview_render(uint32_t *dst, const uint32_t *samples,
                                      focus_view_t view, focus_filter_t *filter)
{
    if (!view.zoom && !view.peaking) {
        camera_convert_samples(dst, samples, FOCUS_WIDTH * FOCUS_HEIGHT);
        return 0;
    }
    unsigned stride = view.zoom ? FOCUS_WIDTH / 2 : FOCUS_WIDTH;
    for (unsigned y = 0; y < FOCUS_HEIGHT; ++y) {
        const uint32_t *src = samples + y * stride;
        uint32_t *row = dst + y * (FOCUS_WIDTH / 2);
        uint8_t *luma = view.peaking ? filter->luma[y % 3] : NULL;
        camera_convert_row(row, src, FOCUS_WIDTH, view.zoom, luma);
        if (!luma) continue;
        const uint8_t *mask = focus_row(filter, y, FOCUS_WIDTH, view.sensitivity);
        if (!mask) continue;
        uint32_t *peaks = row - FOCUS_WIDTH;
        for (unsigned x = 2; x + 2 < FOCUS_WIDTH; x += 2) {
            if (!mask[x] && !mask[x+1]) continue;
            uint32_t pair = peaks[x / 2];
            if (mask[x]) pair = (pair & 0xffff0000u) | 0xf800u;
            if (mask[x+1]) pair = (pair & 0xffffu) | 0xf8000000u;
            peaks[x / 2] = pair;
        }
    }
    return view.peaking ? focus_score(filter, FOCUS_WIDTH, FOCUS_HEIGHT) : 0;
}
