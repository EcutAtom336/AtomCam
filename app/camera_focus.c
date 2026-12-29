#include "camera_focus.h"
#include <stdlib.h>
#include <string.h>

#define LONG_MS 1000u

void focus_reset(focus_controls_t *c)
{
    *c = (focus_controls_t){.view = {.col = FOCUS_STEPS / 2, .row = FOCUS_STEPS / 2, .sensitivity = 1}};
}

bool focus_tick(focus_controls_t *c, uint32_t now)
{
    if(!c->down || now - c->down_at < LONG_MS) return false;
    c->down = c->enter = false; /* consume release even if the timer fired first */
    c->view.zoom = false;
    return true;
}

bool focus_key(focus_controls_t *c, bsp_key_t key, bool pressed, uint32_t now)
{
    focus_view_t *v = &c->view;
    uint32_t before = focus_request(*v);
    if(!v->zoom) {
        if(!pressed) return false;
        if(key == BSP_KEY_UP) v->peaking = !v->peaking;
        if(key == BSP_KEY_LEFT && v->sensitivity) --v->sensitivity;
        if(key == BSP_KEY_RIGHT && v->sensitivity < 2) ++v->sensitivity;
        if(key == BSP_KEY_DOWN) {
            v->zoom = true;
            v->col = v->row = FOCUS_STEPS / 2;
        }
    } else if(key == BSP_KEY_DOWN) {
        /* Only a press that started in the crop can move down or exit it. */
        if(pressed && !c->down) {
            c->down = true;
            c->down_at = now;
        } else if(!pressed && c->down) {
            if(focus_tick(c, now)) return true;
            c->down = false;
            if(v->row < FOCUS_STEPS) ++v->row;
        }
    } else if(key == BSP_KEY_ENTER) {
        if(pressed && !c->enter) {
            c->enter = true;
            c->enter_at = now;
        } else if(!pressed && c->enter) {
            c->enter = false;
            if(now - c->enter_at < LONG_MS) v->col = v->row = FOCUS_STEPS / 2;
        }
    } else if(pressed) {
        if(key == BSP_KEY_UP && v->row) --v->row;
        if(key == BSP_KEY_LEFT && v->col) --v->col;
        if(key == BSP_KEY_RIGHT && v->col < FOCUS_STEPS) ++v->col;
    }
    return before != focus_request(*v);
}

const uint8_t *focus_row(focus_filter_t *f, unsigned y, unsigned w, unsigned sensitivity)
{
    if(!y) {
        f->sum = 0;
        memset(f->mask, 0, w);
    }
    if(y < 2 || w < 5) return NULL;
    const uint8_t *a = f->luma[(y - 2) % 3], *b = f->luma[(y - 1) % 3], *c = f->luma[y % 3];
    static const unsigned thresholds[] = {192, 112, 64};
    unsigned threshold = thresholds[sensitivity];
    uint16_t *next = f->gradient[y % 3];
    uint32_t sum = 0;
    for(unsigned x = 1; x + 1 < w; ++x) {
        int d = c[x+1] - a[x-1], e = a[x+1] - c[x-1];
        int dx = b[x+1] - b[x-1], dy = c[x] - a[x];
        unsigned gx = abs(d + e + 2 * dx), gy = abs(d - e + 2 * dy);
        /* Each Sobel kernel has gain 8 on a linear ramp. Store the dominant
         * axis in the low bit; measure ALL gradients, independent of level. */
        unsigned mag = gx + gy;
        /* An impulse contributes to just one opposing pair. Insist on
         * evidence from both the corners and the centre cross. */
        bool spike = mag >= threshold && ((unsigned)(abs(d) + abs(e)) < threshold / 8 ||
                                          (unsigned)(abs(dx) + abs(dy)) < threshold / 8);
        next[x] = spike ? 0 : mag | (gy > gx);
        /* L1 is even; halving first bounds a 2048-pixel row in 32 bits. */
        sum += (mag >> 1) * (mag >> 1);
    }
    f->sum += sum;
    if(y < 4) return NULL;

    const uint16_t *prev = f->gradient[(y - 2) % 3], *mid = f->gradient[(y - 1) % 3];
    for(unsigned x = 2; x + 2 < w; ++x) {
        unsigned g = mid[x] & ~1u;
        f->mask[x] = 0;
        if(g < threshold) continue;
        unsigned l = mid[x-1] & ~1u, r = mid[x+1] & ~1u;
        unsigned t = prev[x] & ~1u, btm = next[x] & ~1u;
        /* Break ties consistently to thin a step to one pixel. Require
         * support on both sides along the edge to reject isolated noise. */
        if(mid[x] & 1) f->mask[x] = g > t && g >= btm && l >= threshold / 2 && r >= threshold / 2;
        else           f->mask[x] = g > l && g >= r && t >= threshold / 2 && btm >= threshold / 2;
    }
    return f->mask;
}

unsigned focus_score(const focus_filter_t *f, unsigned w, unsigned h)
{
    if(w < 5 || h < 3) return 0;
    uint32_t square = f->sum * 100 / (16u * (w - 2) * (h - 2));
    unsigned root = 0;
    for(unsigned bit = 2048; bit; bit >>= 1) {
        unsigned candidate = root | bit;
        if(candidate * candidate <= square) root = candidate;
    }
    return root;
}

#ifndef ATOMCAM_EMBEDDED
unsigned focus_sim_preview(focus_view_t v, uint8_t *dst, unsigned w, unsigned h,
                           unsigned stride, const uint8_t *src, unsigned sw, unsigned sh)
{
    static focus_filter_t filter;
    unsigned cw = v.zoom && sw >= 5 ? sw / 5 : sw, ch = v.zoom && sh >= 5 ? sh / 5 : sh;
    unsigned left = (uint64_t)(sw - cw) * v.col / FOCUS_STEPS;
    unsigned top = (uint64_t)(sh - ch) * v.row / FOCUS_STEPS;
    for(unsigned y = 0; y < h; ++y) {
        unsigned sy = top + (uint64_t)(2*y + 1) * ch / (2*h);
        uint8_t *row = dst + (size_t)y * stride;
        uint8_t *luma = filter.luma[y % 3];
        for(unsigned x = 0; x < w; ++x) {
            unsigned sx = left + (uint64_t)(2*x + 1) * cw / (2*w);
            const uint8_t *p = src + ((size_t)sy * sw + sx) * 3;
            memcpy(row + x * 3, p, 3);
            if(v.peaking) luma[x] = (29*p[0] + 150*p[1] + 77*p[2] + 128) >> 8;
        }
        if(!v.peaking) continue;
        const uint8_t *mask = focus_row(&filter, y, w, v.sensitivity);
        if(mask) {
            uint8_t *out = dst + (size_t)(y - 2) * stride;
            for(unsigned x = 0; x < w; ++x) if(mask[x]) {
                out[x*3] = out[x*3+1] = 0;
                out[x*3+2] = 255;
            }
        }
    }
    return v.peaking ? focus_score(&filter, w, h) : 0;
}
#endif
