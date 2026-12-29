#include "photo_jpeg.h"
#include "jpeg_header.h"
#include <components/system.h>
#include <driver/jpeg_dec.h>
#include <os/os.h>
#include <os/mem.h>
#if CONFIG_CACHE_ENABLE
#include "cache.h"
#endif

#define TAG "AtomCam JPEG"
#define JPEG_TIMEOUT_MS 1500u

/* Gallery decoder is serialized by the storage lock. */
static beken_semaphore_t wake;
static unsigned events;
enum { DONE = 1, ERROR = 2 };
static uint32_t decoded_width, decoded_height;

static bool begin_job(void)
{
    if (!wake && rtos_init_semaphore_ex(&wake, 1, 0) != BK_OK) return false;
    (void)rtos_get_semaphore(&wake, BEKEN_NO_WAIT);
    __atomic_store_n(&events, 0, __ATOMIC_RELEASE);
    return true;
}

static void signal_event(unsigned event)
{
    __atomic_fetch_or(&events, event, __ATOMIC_RELEASE);
    (void)rtos_set_semaphore(&wake);
}

static unsigned wait_event(uint32_t start)
{
    for (;;) {
        unsigned flags = __atomic_exchange_n(&events, 0, __ATOMIC_ACQUIRE);
        if (flags) return flags;
        uint32_t elapsed = rtos_get_time() - start;
        if (elapsed >= JPEG_TIMEOUT_MS || rtos_get_semaphore(&wake, JPEG_TIMEOUT_MS - elapsed) != BK_OK)
            return ERROR;
    }
}

static void decode_error(jpeg_dec_res_t *result)
{
    (void)result;
    signal_event(ERROR);
}

static void decode_done(jpeg_dec_res_t *result)
{
    decoded_width = result->pixel_x;
    decoded_height = result->pixel_y;
    signal_event(result->ok ? DONE : ERROR);
}

frame_buffer_t *photo_jpeg_decode(frame_buffer_t *jpeg)
{
    uint32_t width, height, length = jpeg->length;
    uint8_t *data = jpeg->frame;
    if (length > PHOTO_JPEG_MAX_BYTES || length + PHOTO_JPEG_PADDING > jpeg->size ||
        !jpeg_dimensions(data, length, &width, &height) || !begin_job()) return NULL;
    uint32_t bytes = width * height * 2;
    frame_buffer_t *out = frame_buffer_display_malloc(bytes);
    if (!out) {
        BK_LOGW(TAG, "No contiguous display buffer for %ux%u JPEG (%u bytes)\r\n",
                (unsigned)width, (unsigned)height, (unsigned)bytes);
        return NULL;
    }
    os_memset(data + length, 0, PHOTO_JPEG_PADDING);
#if CONFIG_CACHE_ENABLE
    flush_dcache(data, length + PHOTO_JPEG_PADDING);
    flush_dcache(out->frame, bytes);
#endif
    if (bk_jpeg_dec_driver_init() == BK_OK) {
        bool ok = bk_jpeg_dec_isr_register(DEC_ERR, decode_error) == BK_OK &&
                  bk_jpeg_dec_isr_register(DEC_END_OF_FRAME, decode_done) == BK_OK &&
                  bk_jpeg_dec_out_format(PIXEL_FMT_YUYV) == BK_OK &&
                  bk_jpeg_dec_hw_start(length, data, out->frame) == BK_OK &&
                  wait_event(rtos_get_time()) == DONE && decoded_width == width && decoded_height == height;
        bk_jpeg_dec_driver_deinit();
        if (ok) {
#if CONFIG_CACHE_ENABLE
            flush_dcache(out->frame, bytes);
#endif
            out->width = width;
            out->height = height;
            return out;
        }
    }
    BK_LOGW(TAG, "Hardware decode failed (%u bytes)\r\n", (unsigned)length);
    frame_buffer_display_free(out);
    return NULL;
}
