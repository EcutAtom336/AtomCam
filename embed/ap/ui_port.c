#include <string.h>
#include <components/system.h>
#include <components/avdk_utils/avdk_error.h>
#include <os/mem.h>
#include <os/os.h>
#include <frame_buffer.h>
#if CONFIG_CACHE_ENABLE
#include "cache.h"
#endif
#include <lvgl.h>

#include "app.h"
#include "keypad.h"
#include "lcd_display.h"
#include "main_ui.h"
#include "ui_port.h"

#define TAG "AtomCam UI"
#define LCD_BUFFER_COUNT 2
#define UI_POLL_MS 20

static bk_display_ctlr_handle_t lcd;
static uint8_t *draw_pixels;
static uint32_t frame_bytes;
static bool frame_dirty;
static struct {
    frame_buffer_t *frame;
    beken_semaphore_t available;
} slots[LCD_BUFFER_COUNT];

/* The MCU controller retains the current frame until its replacement is
 * displayed. Its release callback can run in the LCD interrupt. */
static bk_err_t release_frame(void *frame)
{
    for (unsigned i = 0; i < LCD_BUFFER_COUNT; ++i) {
        if (slots[i].frame == frame) {
            return rtos_set_semaphore(&slots[i].available);
        }
    }
    return BK_FAIL;
}

static void lvgl_flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    LV_UNUSED(area);
    LV_UNUSED(pixels);
    if (lv_display_flush_is_last(display)) {
        frame_dirty = true;
    }
    /* LVGL owns its own draw buffer; LCD DMA never reads it. */
    lv_display_flush_ready(display);
}

static void present_frame(void)
{
    if (!frame_dirty) return;

    for (unsigned i = 0; i < LCD_BUFFER_COUNT; ++i) {
        if (rtos_get_semaphore(&slots[i].available, BEKEN_NO_WAIT) != BK_OK) continue;
        frame_buffer_t *frame = slots[i].frame;
        memcpy(frame->frame, draw_pixels, frame_bytes);
#if CONFIG_CACHE_ENABLE
        flush_dcache(frame->frame, frame_bytes);
#endif
        bk_err_t ret = bk_display_flush(lcd, frame, release_frame);
        if (ret == AVDK_ERR_OK) {
            frame_dirty = false;
        } else {
            release_frame(frame);
            BK_LOGE(TAG, "LCD frame submit failed: %d\r\n", ret);
        }
        return;
    }
    /* Both frames are in use: keep only the latest update and retry. */
}

static void ui_task(beken_thread_arg_t arg)
{
    LV_UNUSED(arg);
    uint16_t width, height;
    if (atomcam_lcd_open(&lcd, &width, &height) != BK_OK) goto exit;

    frame_bytes = (uint32_t)width * height * sizeof(uint16_t);
    draw_pixels = psram_zalloc(frame_bytes);
    if (draw_pixels == NULL) goto fail_lcd;

    for (unsigned i = 0; i < LCD_BUFFER_COUNT; ++i) {
        slots[i].frame = frame_buffer_display_malloc(frame_bytes);
        if (slots[i].frame == NULL) goto fail_lcd;
        slots[i].frame->width = width;
        slots[i].frame->height = height;
        slots[i].frame->fmt = ATOMCAM_LCD_FRAME_FORMAT;
        if (rtos_init_semaphore_ex(&slots[i].available, 1, 1) != BK_OK) goto fail_lcd;
    }

    lv_init();
    lv_tick_set_cb(rtos_get_time);
    lv_display_t *display = lv_display_create(width, height);
    if (display == NULL) goto fail_lcd;
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, draw_pixels, NULL, frame_bytes, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(display, lvgl_flush);

    lv_indev_t *keypad = atomcam_keypad_create();
    if (keypad) {
        app_init(width, height);
        if (!main_ui_bind_keypad(keypad)) {
            lv_indev_delete(keypad);
            keypad = NULL;
            BK_LOGW(TAG, "LVGL keypad binding failed\r\n");
        }
    } else {
        app_init_lcd_only(width, height);
    }
    BK_LOGI(TAG, "LVGL Home started (%s)\r\n", keypad ? "GPIO keypad" : "keypad unavailable");
    for (;;) {
        uint32_t delay = lv_timer_handler();
        present_frame();
        if (delay > UI_POLL_MS) delay = UI_POLL_MS;
        rtos_delay_milliseconds(delay ? delay : 1);
    }

fail_lcd:
    BK_LOGE(TAG, "LVGL display setup failed\r\n");
    for (unsigned i = 0; i < LCD_BUFFER_COUNT; ++i) {
        if (slots[i].available) rtos_deinit_semaphore(&slots[i].available);
        if (slots[i].frame) frame_buffer_display_free(slots[i].frame);
    }
    if (draw_pixels) os_free(draw_pixels);
    bk_display_close(lcd);
    bk_display_delete(lcd);
exit:
    rtos_delete_thread(NULL);
}

bk_err_t atomcam_ui_start(void)
{
    return rtos_create_thread(NULL, BEKEN_APPLICATION_PRIORITY, "atomcam_ui",
                              ui_task, 8192, 0);
}
