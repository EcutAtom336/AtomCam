#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <lvgl.h>
#include "app.h"
#include "bsp_storage.h"
#include "bsp_video.h"
#include "camera.h"
#include "camera_ui.h"
#include "hw_keys.h"
#include "main_ui.h"

#define CHECK(expr) do { if(!(expr)) { fprintf(stderr, "Failed: %s\n", #expr); return 1; } } while(0)

enum { WIDTH = 320, HEIGHT = 240, CAM_W = WIDTH * 5, CAM_H = HEIGHT * 5 };
static uint8_t scene[CAM_H][CAM_W][3];
static uint16_t pixels[HEIGHT][WIDTH];
static uint32_t now;

/* Replace only V4L2 and the recorder; keep the simulator's BGR24 preview path. */
int camera_init(const char *device, int width, int height)
{
    for(int y = 0; y < CAM_H; y++) {
        for(int x = 0; x < CAM_W; x++) {
            int gray = (x / 40 + y / 40) % 2 ? 210 : 60;
            memset(scene[y][x], gray, 3);
        }
    }
    return 0;
}

int camera_capture_frame(camera_frame_t *frame)
{
    *frame = (camera_frame_t){CAM_W, CAM_H, (uint8_t *)scene, sizeof(scene)};
    return 0;
}

void camera_free_frame(camera_frame_t *frame) { *frame = (camera_frame_t){0}; }
int camera_get_width(void) { return CAM_W; }
int camera_get_height(void) { return CAM_H; }
bool camera_is_ready(void) { return true; }
void camera_stop(void) {}
void camera_deinit(void) {}
int bsp_video_start(int width, int height) { abort(); }
int bsp_video_write(const bsp_camera_frame_t *frame) { abort(); }
bool bsp_video_is_recording(void) { return false; }
int bsp_video_stop(void) { return 0; }

static uint32_t tick(void) { return now; }

static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *data)
{
    lv_display_flush_ready(display);
}

static void advance(int ms)
{
    for(int i = 0; i < ms; i += 10) {
        now += 10;
        lv_timer_handler();
    }
}

static void press(hw_key_id_t key, int ms)
{
    hw_keys_send_event(key, true);
    advance(ms);
    hw_keys_send_event(key, false);
    advance(100);
}

int main(void)
{
    CHECK(bsp_storage_init() == 0);
    lv_init();
    lv_tick_set_cb(tick);
    lv_display_t *display = lv_display_create(WIDTH, HEIGHT);
    CHECK(display);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, pixels, NULL, sizeof(pixels), LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(display, flush);
    lv_obj_t *original = lv_screen_active();
    CHECK(hw_keys_init() == 0);
    app_init(WIDTH, HEIGHT);
    advance(200);
    CHECK(main_ui_is_visible());
    press(HW_KEY_ID_RIGHT, 60);
    press(HW_KEY_ID_RIGHT, 60);
    press(HW_KEY_ID_ENTER, 60);
    lv_obj_t *preview = camera_ui_get_viewfinder();
    CHECK(preview && lv_obj_get_screen(preview) == lv_screen_active());
    CHECK(lv_image_get_src(preview));

    press(HW_KEY_ID_UP, 60);    /* Check peaking pixels here once integrated. */
    press(HW_KEY_ID_DOWN, 60);  /* Check 5x preview here and after pan/reset. */
    press(HW_KEY_ID_LEFT, 60);
    press(HW_KEY_ID_DOWN, 60);
    press(HW_KEY_ID_ENTER, 60);
    press(HW_KEY_ID_DOWN, 1250);
    CHECK(lv_obj_get_screen(preview) == lv_screen_active());
    press(HW_KEY_ID_SHUTTER, 1250);
    CHECK(main_ui_is_visible());
    app_deinit();
    CHECK(lv_screen_active() == original);
    hw_keys_deinit();
    lv_deinit();
    return 0;
}
