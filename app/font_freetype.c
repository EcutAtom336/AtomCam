/* Direct FreeType adapter for LVGL 9.3 and 9.6. One face, serialized across
 * draw workers. No stdio/VFS dependency on the device. */
#include "font_internal.h"
#include "bsp_font.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MODULE_H
#include <string.h>
#ifdef ATOMCAM_EMBEDDED
#include <os/mem.h>
#define ALLOC psram_malloc
#define FREE psram_free
#else
#include <stdlib.h>
#define ALLOC malloc
#define FREE free
#endif

enum { PAGE_SIZE = 1024, PAGES = 32, MAX_SIDE = 32, LIMIT = 512 * 1024,
       GLYPHS = 256, BUCKETS = 256, PIXEL_LIMIT = 128 * 1024 };
typedef struct glyph {
    struct glyph *newer, *older, *chain;
    uint32_t key;
    uint8_t w, h, advance;
    int8_t left, bottom;
    uint8_t pixels[];
} glyph_t;
typedef struct {
    struct { uint32_t tag, age; uint8_t data[PAGE_SIZE]; } page[PAGES];
    glyph_t *bucket[BUCKETS], *newest, *oldest;
    unsigned count, pixel_bytes, age;
} cache_t;
static cache_t *cache;
static FT_Library library;
static FT_Face face;
static FT_StreamRec stream;
static lv_font_t *roles;
static size_t used;

/* FT supplies the old size only on realloc. Keep an aligned prefix to bound
 * live allocations and report the high-water mark including both caches. */
typedef union { size_t size; long double align; } allocation_t;
static void *allocate(FT_Memory mem, long bytes)
{
    (void)mem;
    if(bytes <= 0 || bytes > LIMIT || used + bytes + sizeof(allocation_t) > LIMIT) return NULL;
    allocation_t *p = ALLOC(sizeof(*p) + bytes);
    if(!p) return NULL;
    p->size = bytes;
    used += sizeof(*p) + bytes;
    if(used > font_stats.peak_alloc) font_stats.peak_alloc = used;
    return p + 1;
}

static void release(FT_Memory mem, void *ptr)
{
    (void)mem;
    if(!ptr) return;
    allocation_t *p = (allocation_t *)ptr - 1;
    used -= sizeof(*p) + p->size;
    FREE(p);
}

static void *resize(FT_Memory mem, long old_size, long bytes, void *ptr)
{
    (void)old_size;
    if(bytes <= 0) { release(mem, ptr); return NULL; }
    void *out = allocate(mem, bytes);
    if(out && ptr) {
        size_t old = ((allocation_t *)ptr - 1)->size;
        memcpy(out, ptr, old < (size_t)bytes ? old : (size_t)bytes);
        release(mem, ptr);
    }
    return out;
}
static struct FT_MemoryRec_ memory = {NULL, allocate, release, resize};

static unsigned long read_stream(FT_Stream file, unsigned long pos, unsigned char *dst, unsigned long count)
{
    if(!count) return pos > file->size; /* seek */
    if(pos >= file->size) return 0;
    if(count > file->size - pos) count = file->size - pos;
    unsigned long done = 0;
    while(done < count) {
        uint32_t start = pos - pos % PAGE_SIZE;
        unsigned i, oldest = 0;
        for(i = 0; i < PAGES; ++i) {
            if(cache->page[i].tag == start + 1) break;
            if(cache->page[i].age < cache->page[oldest].age) oldest = i;
        }
        if(i == PAGES) {
            i = oldest;
            cache->page[i].tag = 0;
            uint32_t n = file->size - start;
            if(!font_read(start, cache->page[i].data, n < PAGE_SIZE ? n : PAGE_SIZE)) break;
            cache->page[i].tag = start + 1;
        }
        cache->page[i].age = ++cache->age;
        unsigned n = PAGE_SIZE - pos % PAGE_SIZE;
        if(n > count - done) n = count - done;
        memcpy(dst + done, cache->page[i].data + pos % PAGE_SIZE, n);
        done += n;
        pos += n;
    }
    return done;
}

/* The font mutex covers both the hash chains and the shared LRU list. */
static glyph_t **bucket(uint32_t key)
{
    return &cache->bucket[(key ^ (key >> 8) ^ (key >> 16) ^ ((key >> 24) * 31u)) % BUCKETS];
}

static void unlink_lru(glyph_t *g)
{
    if(g->older) g->older->newer = g->newer;
    else cache->oldest = g->newer;
    if(g->newer) g->newer->older = g->older;
    else cache->newest = g->older;
}

static void push_newest(glyph_t *g)
{
    g->newer = NULL;
    g->older = cache->newest;
    if(cache->newest) cache->newest->newer = g;
    else cache->oldest = g;
    cache->newest = g;
}

static void evict_oldest(void)
{
    glyph_t *g = cache->oldest;
    glyph_t **link = bucket(g->key);
    while(*link != g) link = &(*link)->chain;
    *link = g->chain;
    unlink_lru(g);
    cache->pixel_bytes -= g->w * g->h;
    --cache->count;
    release(&memory, g);
}

/* Never retain a pointer to the mutable FT glyph slot outside the lock. */
static glyph_t *lookup(uint32_t key)
{
    glyph_t **head = bucket(key);
    for(glyph_t *g = *head; g; g = g->chain) {
        if(g->key != key) continue;
        if(g != cache->newest) {
            unlink_lru(g);
            push_newest(g);
        }
        return g;
    }
    ++font_stats.misses;
    unsigned px = key >> 24;
    FT_UInt id = FT_Get_Char_Index(face, key & 0xFFFFFF);
    if(!id || (face->size->metrics.y_ppem != px && FT_Set_Pixel_Sizes(face, 0, px)) ||
       FT_Load_Glyph(face, id, FT_LOAD_RENDER | FT_LOAD_NO_BITMAP | FT_LOAD_TARGET_NORMAL)) return NULL;
    FT_GlyphSlot slot = face->glyph;
    FT_Bitmap *b = &slot->bitmap;
    int bottom = slot->bitmap_top - (int)b->rows;
    if(b->pixel_mode != FT_PIXEL_MODE_GRAY || b->width > MAX_SIDE || b->rows > MAX_SIDE ||
       slot->bitmap_left < -MAX_SIDE || slot->bitmap_left > MAX_SIDE || bottom < -MAX_SIDE || bottom > MAX_SIDE ||
       slot->advance.x < 0 || slot->advance.x > MAX_SIDE * 64) return NULL;
    unsigned bytes = b->width * b->rows;
    while(cache->count >= GLYPHS || cache->pixel_bytes + bytes > PIXEL_LIMIT) evict_oldest();
    glyph_t *g = allocate(&memory, sizeof(*g) + bytes);
    if(!g) return NULL;
    g->chain = *head;
    *head = g;
    push_newest(g);
    ++cache->count;
    cache->pixel_bytes += bytes;
    g->key = key;
    g->w = b->width;
    g->h = b->rows;
    g->advance = (slot->advance.x + 32) >> 6;
    g->left = slot->bitmap_left;
    g->bottom = bottom;
    for(int y = 0; y < g->h && g->w; ++y)
        memcpy(g->pixels + y * g->w, b->buffer + y * b->pitch, g->w);
    return g;
}

static bool describe(const lv_font_t *font, lv_font_glyph_dsc_t *out, uint32_t cp, uint32_t next)
{
    (void)next;
    /* Keep LVGL symbols in Montserrat even when the TTF has private glyphs. */
    if(cp < 0xA0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xF8FF) || !bsp_font_lock()) return false;
    uint32_t key = ((12u + 2u * (font - roles)) << 24) | cp;
    glyph_t *g = lookup(key);
    if(g) {
        out->gid.index = key;
        out->format = LV_FONT_GLYPH_FORMAT_A8;
        out->adv_w = g->advance;
        out->box_w = g->w;
        out->box_h = g->h;
        out->ofs_x = g->left;
        out->ofs_y = g->bottom;
        out->stride = g->w;
        out->is_placeholder = false;
    }
    bsp_font_unlock();
    return g != NULL;
}

static const void *bitmap(lv_font_glyph_dsc_t *dsc, lv_draw_buf_t *buf)
{
    if(!buf || !bsp_font_lock()) return NULL;
    glyph_t *g = lookup(dsc->gid.index);
    if(g && (g->w != dsc->box_w || g->h != dsc->box_h)) g = NULL;
    if(g) {
        for(unsigned y = 0; y < g->h; ++y)
            memcpy(buf->data + y * buf->header.stride, g->pixels + y * g->w, g->w);
    }
    bsp_font_unlock();
    return g ? buf : NULL;
}

void font_ft_deinit(void)
{
    if(face) FT_Done_Face(face);
    if(library) FT_Done_Library(library);
    if(cache) while(cache->oldest) evict_oldest();
    release(&memory, cache);
    cache = NULL;
    face = NULL;
    library = NULL;
}

bool font_ft_init(uint32_t bytes, lv_font_t *fonts)
{
    cache = allocate(&memory, sizeof(*cache));
    if(!cache) return false;
    memset(cache, 0, sizeof(*cache));
    stream = (FT_StreamRec){.size = bytes, .read = read_stream};
    FT_Open_Args args = {.flags = FT_OPEN_STREAM, .stream = &stream};
    if(FT_New_Library(&memory, &library)) goto fail;
    FT_Add_Default_Modules(library);
    if(FT_Open_Face(library, &args, 0, &face) || !FT_IS_SCALABLE(face) ||
       FT_Select_Charmap(face, FT_ENCODING_UNICODE) || FT_Set_Pixel_Sizes(face, 0, 16)) goto fail;
    roles = fonts;
    for(int i = 0; i < 5; ++i) {
        fonts[i].get_glyph_dsc = describe;
        fonts[i].get_glyph_bitmap = bitmap;
    }
    return true;
fail:
    font_ft_deinit();
    return false;
}
