#include "font_internal.h"
#include "bsp_font.h"
#include <string.h>

/* ACFONT01: BMP presence bits, then one record per set bit in codepoint order.
 * Each record contains five square A4 cells, high nibble first. No offsets,
 * dimensions or allocation sizes come from the external file. Init/deinit on the UI thread. */
enum { HEADER = 8, MAP_BYTES = 8192, RECORD = 660, CACHE_COUNT = 32 };
static const lv_font_t *const builtin[] = {
    &atomcam_font_12, &atomcam_font_14, &atomcam_font_16, &atomcam_font_18, &atomcam_font_20
};
static const uint16_t cell_offset[] = {0, 72, 170, 298, 460};
static lv_font_t primary[5], external[5];
static uint8_t present[MAP_BYTES];
static uint16_t page_start[256];
static font_backend_t loaded;
font_stats_t font_stats;

font_backend_t font_backend(void) { return loaded; }

bool font_read(uint32_t offset, void *dst, uint32_t bytes)
{
    ++font_stats.reads;
    if(!bsp_font_read(offset, dst, bytes)) return false;
    font_stats.bytes += bytes;
    return true;
}
static struct {
    uint32_t offset;
    uint8_t pixels[200];
} cache[CACHE_COUNT];
static unsigned next_slot;

static unsigned bit_count(uint8_t bits)
{
    unsigned n = 0;
    while(bits) { bits &= bits - 1; ++n; }
    return n;
}

static const uint8_t *cell(uint32_t offset, unsigned size)
{
    for(unsigned i = 0; i < CACHE_COUNT; ++i)
        if(cache[i].offset == offset) return cache[i].pixels;
    unsigned i = next_slot;
    cache[i].offset = 0;
    ++font_stats.misses;
    if(!font_read(offset, cache[i].pixels, size * size / 2)) return NULL;
    cache[i].offset = offset;
    next_slot = (i + 1) % CACHE_COUNT;
    return cache[i].pixels;
}

static bool describe(const lv_font_t *font, lv_font_glyph_dsc_t *g, uint32_t cp, uint32_t next)
{
    (void)next;
    if(cp < 0xA0 || cp >= 0xFFFF || (cp >= 0xD800 && cp <= 0xF8FF)) return false;
    unsigned byte = cp / 8, mask = 1u << (cp % 8);
    if(!(present[byte] & mask)) return false;
    unsigned index = page_start[cp >> 8];
    for(unsigned i = byte & ~31u; i < byte; ++i) index += bit_count(present[i]);
    index += bit_count(present[byte] & (mask - 1));
    unsigned role = font - external;
    unsigned size = 12 + role * 2;
    uint32_t offset = HEADER + MAP_BYTES + index * RECORD + cell_offset[role];
    if(!bsp_font_lock()) return false;
    bool found = cell(offset, size) != NULL;
    bsp_font_unlock();
    if(!found) return false;
    g->gid.index = offset;
    g->format = LV_FONT_GLYPH_FORMAT_A4;
    g->adv_w = g->box_w = g->box_h = size;
    g->ofs_x = 0;
    g->ofs_y = -font->base_line + (font->line_height - (int)size) / 2;
    g->stride = size / 2;
    g->is_placeholder = false;
    return true;
}

static const void *bitmap(lv_font_glyph_dsc_t *g, lv_draw_buf_t *buf)
{
    unsigned size = g->box_w;
    if(!buf || !bsp_font_lock()) return NULL;
    const uint8_t *src = cell(g->gid.index, size);
    if(!src) {
        bsp_font_unlock();
        return NULL;
    }
    uint32_t stride = lv_draw_buf_width_to_stride(size, LV_COLOR_FORMAT_A8);
    for(unsigned y = 0; y < size; ++y) {
        uint8_t *dst = buf->data + y * stride;
        for(unsigned x = 0; x < size; x += 2) {
            dst[x] = (*src >> 4) * 17;
            dst[x + 1] = (*src++ & 15) * 17;
        }
    }
    bsp_font_unlock();
    return buf;
}

const lv_font_t *app_font_get(app_font_role_t role)
{
    if(loaded == FONT_TF_TTF) return &external[role];
    return loaded ? &primary[role] : builtin[role];
}

bool app_font_init(void)
{
    return loaded || font_open_backend(FONT_TF_TTF, true) ||
           font_open_backend(FONT_FREETYPE, true) || font_open_backend(FONT_ACF, true);
}

static bool acf_init(uint32_t bytes)
{
    char magic[HEADER];
    if(!font_read(0, magic, HEADER) || memcmp(magic, "ACFONT01", HEADER) ||
       !font_read(HEADER, present, MAP_BYTES)) return false;
    unsigned count = 0;
    for(unsigned i = 0; i < MAP_BYTES; ++i) {
        if(i % 32 == 0) page_start[i / 32] = count;
        count += bit_count(present[i]);
    }
    return count && bytes == HEADER + MAP_BYTES + count * RECORD;
}

bool font_open_backend(font_backend_t backend, bool fast_seek)
{
    if(loaded || backend == FONT_NONE) return false;
    font_stats = (font_stats_t){0};
    bsp_font_source_t source = backend == FONT_TF_TTF ? BSP_FONT_TF_TTF :
                               backend == FONT_FREETYPE ? BSP_FONT_TTF : BSP_FONT_ACF;
    uint32_t bytes = bsp_font_open(source, fast_seek);
    if(!bytes) return false;
    for(unsigned i = 0; i < 5; ++i) {
        primary[i] = *builtin[i];
        external[i] = (lv_font_t){
            .get_glyph_dsc = describe, .get_glyph_bitmap = bitmap,
            .line_height = builtin[i]->line_height, .base_line = builtin[i]->base_line,
            .fallback = backend == FONT_TF_TTF ? builtin[i] : builtin[i]->fallback,
        };
        primary[i].fallback = &external[i];
    }
    if(backend == FONT_ACF ? acf_init(bytes) : font_ft_init(bytes, external)) {
        loaded = backend;
        return true;
    }
    bsp_font_close();
    return false;
}

void app_font_deinit(void)
{
    if(!loaded) return;
    if(loaded != FONT_ACF) font_ft_deinit();
    loaded = FONT_NONE;
    bsp_font_close();
    memset(cache, 0, sizeof(cache));
    next_slot = 0;
}
