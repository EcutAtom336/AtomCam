#include "gallery_media.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "storage.h"
#include "photo_jpeg.h"
#include "photo_pixels.h"
#include "thumbnail_geometry.h"
#include <os/mem.h>
#include <os/os.h>

/* Legacy BMP files are sampled a scanline at a time. */
#define BMP_MAX_DIM 2048u
#define BMP_MAX_PIXEL_OFFSET 4096u
#define PHOTO_MAX_SIDE 320
#define PHOTO_MAX_PIXELS (320u * 240u)
#define THUMB_MAX_WIDTH 80
#define THUMB_MAX_HEIGHT 60
#define PIXEL_ALIGN ((LV_DRAW_BUF_ALIGN > 2) ? LV_DRAW_BUF_ALIGN : 2)

enum { IDLE, BUSY, DONE, ABANDONED };
static unsigned state;
static beken_semaphore_t work_ready;
static struct {
    gallery_media_op_t op;
    int width, height;
    char path[BSP_STORAGE_PHOTO_PATH_SIZE];
    gallery_media_result_t result;
} job;

static uint16_t read_le16(const uint8_t * p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_le32(const uint8_t * p)
{
    return read_le16(p) | ((uint32_t)read_le16(p + 2) << 16);
}

static bool read_exact(FIL * file, void * data, UINT size)
{
    UINT read = 0;
    return f_read(file, data, size, &read) == FR_OK && read == size;
}

static lv_image_dsc_t * load_photo(const char * path, int out_w, int out_h, bool thumbnail)
{
    if(!atomcam_storage_acquire()) return NULL;
    lv_image_dsc_t * image = NULL;
    uint8_t * row = NULL;
    frame_buffer_t * yuv = NULL;
    FIL file;
    if(__atomic_load_n(&state, __ATOMIC_RELAXED) == ABANDONED ||
       f_open(&file, path, FA_READ) != FR_OK) goto unlock;

    bool ok = false;
    uint8_t h[54];
    if(!read_exact(&file, h, sizeof(h))) goto close;
    uint32_t width, height, pixel_offset = 0, row_stride = 0;
    bool top_down = true;
    if(h[0] == 0xff && h[1] == 0xd8) {
        if(f_size(&file) > PHOTO_JPEG_MAX_BYTES) goto close;
        UINT size = (UINT)f_size(&file);
        frame_buffer_t * jpeg = frame_buffer_encode_malloc(size + PHOTO_JPEG_PADDING);
        if(!jpeg) goto close;
        jpeg->length = size;
        memcpy(jpeg->frame, h, sizeof(h));
        if(read_exact(&file, jpeg->frame + sizeof(h), size - sizeof(h)) &&
           __atomic_load_n(&state, __ATOMIC_RELAXED) != ABANDONED)
            yuv = photo_jpeg_decode(jpeg);
        frame_buffer_encode_free(jpeg);
        if(!yuv) goto close;
        width = yuv->width;
        height = yuv->height;
    } else {
        if(h[0] != 'B' || h[1] != 'M' ||
           read_le16(h + 26) != 1 || read_le16(h + 28) != 24 || read_le32(h + 30) != 0) goto close;

        pixel_offset = read_le32(h + 10);
        uint32_t dib_size = read_le32(h + 14);
        width = read_le32(h + 18);
        height = read_le32(h + 22);
        top_down = (height & 0x80000000u) != 0;
        if(top_down) height = 0u - height;
        if(pixel_offset < sizeof(h) || pixel_offset > BMP_MAX_PIXEL_OFFSET ||
           dib_size < 40 || dib_size > pixel_offset - 14 || width == 0 || width > BMP_MAX_DIM ||
           height == 0 || height > BMP_MAX_DIM) goto close;
        row_stride = (width * 3u + 3u) & ~3u;
        if(pixel_offset + row_stride * height > f_size(&file)) goto close;
    }

    thumbnail_crop_t crop = {0, 0, (int)width, (int)height};
    if(thumbnail) {
        if(!thumbnail_center_crop(width, height, out_w, out_h, &crop)) goto close;
    } else {
        if((uint32_t)out_w * height <= (uint32_t)out_h * width)
            out_h = (int)(height * (uint32_t)out_w / width);
        else
            out_w = (int)(width * (uint32_t)out_h / height);
        if(out_w < 1) out_w = 1;
        if(out_h < 1) out_h = 1;
    }
    uint32_t stride = LV_DRAW_BUF_STRIDE(out_w, LV_COLOR_FORMAT_RGB565);
    uint32_t size = stride * (uint32_t)out_h;
    image = psram_malloc(sizeof(*image) + PIXEL_ALIGN - 1u + size);
    /* FatFs can forward aligned sectors directly to the storage driver. */
    if(!yuv) row = os_malloc((size_t)crop.width * 3u);
    if(!image || (!yuv && !row)) goto close;

    uint8_t * pixels = (uint8_t *)(((uintptr_t)(image + 1) + PIXEL_ALIGN - 1u) & ~(uintptr_t)(PIXEL_ALIGN - 1u));
    *image = (lv_image_dsc_t){
        .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
                   .w = out_w, .h = out_h, .stride = stride},
        .data = pixels, .data_size = size,
    };

    /* Visit scanlines in on-disk order. Backward FatFs seeks would often
     * walk the FAT chain from the beginning for each row of a bottom-up BMP. */
    int prev_file_y = -1;
    for(int i = 0; i < out_h; i++) {
        if(__atomic_load_n(&state, __ATOMIC_RELAXED) == ABANDONED) goto close;
        int y = top_down ? i : out_h - 1 - i;
        int src_y = crop.y + y * crop.height / out_h;
        uint16_t * dst = (uint16_t *)(pixels + y * stride);
        if(yuv) {
            const uint8_t * src = yuv->frame + (size_t)src_y * width * 2;
            for(int x = 0; x < out_w; x++) dst[x] = jpeg_pixel(src, crop.x + x * crop.width / out_w);
            continue;
        }
        int file_y = top_down ? src_y : (int)height - 1 - src_y;
        if(file_y != prev_file_y) {
            FSIZE_t offset = pixel_offset + (uint32_t)file_y * row_stride + (uint32_t)crop.x * 3u;
            if(f_lseek(&file, offset) != FR_OK || !read_exact(&file, row, (UINT)crop.width * 3u)) goto close;
            prev_file_y = file_y;
        }
        for(int x = 0; x < out_w; x++) {
            const uint8_t * bgr = row + (x * crop.width / out_w) * 3;
            dst[x] = (uint16_t)(((bgr[2] >> 3) << 11) | ((bgr[1] >> 2) << 5) | (bgr[0] >> 3));
        }
    }
    ok = true;

close:
    if(f_close(&file) != FR_OK) ok = false;
    if(row) os_free(row);
    if(yuv) frame_buffer_display_free(yuv);
    if(!ok && image) { os_free(image); image = NULL; }
unlock:
    atomcam_storage_release();
    return image;
}

static gallery_media_result_t execute_job(void)
{
    switch(job.op) {
        case GALLERY_MEDIA_LIST: {
            gallery_media_path_t * paths = psram_malloc(sizeof(*paths) * BSP_STORAGE_MAX_PHOTOS);
            if(!paths) break;
            int count = bsp_storage_list_photos(paths, BSP_STORAGE_MAX_PHOTOS);
            if(count > 0 && count <= BSP_STORAGE_MAX_PHOTOS) return (gallery_media_result_t){count, paths};
            os_free(paths);
            if(count == 0) return (gallery_media_result_t){0, NULL};
            break;
        }
        case GALLERY_MEDIA_THUMBNAIL:
        case GALLERY_MEDIA_PHOTO: {
            lv_image_dsc_t * image = load_photo(job.path, job.width, job.height, job.op == GALLERY_MEDIA_THUMBNAIL);
            if(image) return (gallery_media_result_t){0, image};
            break;
        }
        case GALLERY_MEDIA_DELETE:
            if(bsp_storage_delete_photo(job.path) == 0) return (gallery_media_result_t){0, NULL};
            break;
    }
    return (gallery_media_result_t){-1, NULL};
}

static void worker(beken_thread_arg_t arg)
{
    (void)arg;
    for(;;) {
        if(rtos_get_semaphore(&work_ready, BEKEN_WAIT_FOREVER) != BK_OK) continue;
        if(__atomic_load_n(&state, __ATOMIC_ACQUIRE) == BUSY) job.result = execute_job();
        unsigned expected = BUSY;
        if(!__atomic_compare_exchange_n(&state, &expected, DONE, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
            if(job.result.data) os_free(job.result.data);
            __atomic_store_n(&state, IDLE, __ATOMIC_RELEASE);
        }
    }
}

int gallery_media_start(gallery_media_op_t op, const char * path, int width, int height)
{
    if(__atomic_load_n(&state, __ATOMIC_ACQUIRE) != IDLE) return 0;
    if(op != GALLERY_MEDIA_LIST && (!path || strlen(path) >= sizeof(job.path))) return -1;
    if(op == GALLERY_MEDIA_THUMBNAIL &&
       (width <= 0 || width > THUMB_MAX_WIDTH || height <= 0 || height > THUMB_MAX_HEIGHT)) return -1;
    if(op == GALLERY_MEDIA_PHOTO && (width <= 0 || width > PHOTO_MAX_SIDE ||
       height <= 0 || height > PHOTO_MAX_SIDE || (uint32_t)width * (uint32_t)height > PHOTO_MAX_PIXELS)) return -1;
    /* The AP worker lives for the boot session and otherwise sleeps. No LVGL
     * operations or pointers to LVGL-owned widgets cross the task boundary. */
    if(!work_ready) {
        if(rtos_init_semaphore_ex(&work_ready, 1, 0) != BK_OK) return -1;
        if(rtos_create_thread(NULL, BEKEN_DEFAULT_WORKER_PRIORITY, "gallery_io", worker, 4096, NULL) != BK_OK) {
            rtos_deinit_semaphore(&work_ready);
            work_ready = NULL;
            return -1;
        }
    }
    job.op = op;
    job.width = width;
    job.height = height;
    if(op != GALLERY_MEDIA_LIST) strcpy(job.path, path);
    job.result = (gallery_media_result_t){0};
    __atomic_store_n(&state, BUSY, __ATOMIC_RELEASE);
    if(rtos_set_semaphore(&work_ready) != BK_OK) {
        __atomic_store_n(&state, IDLE, __ATOMIC_RELEASE);
        return -1;
    }
    return 1;
}

bool gallery_media_poll(gallery_media_op_t op, gallery_media_result_t * result)
{
    if(__atomic_load_n(&state, __ATOMIC_ACQUIRE) != DONE || job.op != op) return false;
    *result = job.result;
    __atomic_store_n(&state, IDLE, __ATOMIC_RELEASE);
    return true;
}

void gallery_media_cancel(gallery_media_op_t op)
{
    if(job.op != op) return;
    unsigned expected = BUSY;
    if(__atomic_compare_exchange_n(&state, &expected, ABANDONED, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return;
    gallery_media_result_t result;
    if(gallery_media_poll(op, &result) && result.data) os_free(result.data);
}

void gallery_media_free_paths(gallery_media_path_t * paths)
{
    if(paths) os_free(paths);
}

void gallery_media_free_image(lv_image_dsc_t * image)
{
    if(image) {
        lv_image_cache_drop(image);
        os_free(image);
    }
}
