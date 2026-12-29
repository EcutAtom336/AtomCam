#include <lvgl.h>
#include "app_font.h"
#include "camera_ui.h"
#include "app_config.h"

#include <stdio.h>
#include <string.h>
#include "src/misc/cache/instance/lv_image_cache.h"

static const int exposure_values[] = { -2, -1, 0, 1, 2 };
#define EXPOSURE_COUNT 5

static camera_func_desc_t camera_funcs[] = {
    {
        .icon_on  = LV_SYMBOL_CHARGE,
        .icon_off = LV_SYMBOL_CHARGE,
        .label    = "闪光灯",
        .is_switch = 1,
        .value    = 0,
        .values   = NULL,
        .value_count = 0,
    },
    {
        .icon_on  = LV_SYMBOL_SETTINGS,
        .icon_off = LV_SYMBOL_SETTINGS,
        .label    = "EV",
        .is_switch = 0,
        .value    = 2,
        .values   = exposure_values,
        .value_count = EXPOSURE_COUNT,
    },
};

#define FUNC_COUNT (sizeof(camera_funcs) / sizeof(camera_funcs[0]))

static lv_obj_t * viewfinder_img = NULL;
static lv_obj_t * status_label = NULL;
static lv_obj_t * mode_camera = NULL;
static lv_obj_t * mode_video = NULL;
static lv_obj_t * recording_time = NULL;
static lv_obj_t * recording_dot = NULL;
static uint32_t recording_seconds;
static bool video_mode = false;
static lv_obj_t * camera_scr = NULL;

static int32_t ui_width = 320;
static int32_t ui_height = 240;

static int active_func = 0;

enum { TRACE_W = 112, TRACE_H = 18 };
static lv_obj_t *focus_hint, *focus_trace, *focus_value;
static uint16_t history[TRACE_W];
static unsigned history_count;
static uint8_t trace_pixels[TRACE_H][TRACE_W];
static const lv_image_dsc_t trace_image = {
    .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8,
               .w = TRACE_W, .h = TRACE_H, .stride = TRACE_W},
    .data = &trace_pixels[0][0], .data_size = sizeof(trace_pixels),
};

static lv_obj_t *focus_label(int x, int y)
{
    lv_obj_t *label = lv_label_create(camera_scr);
    lv_obj_set_style_text_font(label, APP_FONT_CAPTION, 0);
    lv_obj_set_style_text_color(label, lv_color_white(), 0);
    lv_obj_set_style_bg_color(label, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(label, LV_OPA_70, 0);
    lv_obj_set_style_pad_hor(label, 4, 0);
    lv_obj_set_style_pad_ver(label, 2, 0);
    lv_obj_align(label, LV_ALIGN_BOTTOM_LEFT, x, y);
    return label;
}

void camera_ui_set_focus(focus_view_t v)
{
    static const char *levels[] = {"LOW", "MID", "HIGH"};
    const char *level = levels[v.sensitivity];
    const char *state = v.peaking ? "开" : "关";
    if(v.zoom) {
        lv_label_set_text_fmt(focus_hint, "5x  %s   " LV_SYMBOL_LEFT LV_SYMBOL_RIGHT
                              LV_SYMBOL_UP LV_SYMBOL_DOWN " PAN   OK 回中   长按" LV_SYMBOL_DOWN "退出",
                              v.peaking ? level : "OFF");
    } else {
        lv_label_set_text_fmt(focus_hint, "1x  " LV_SYMBOL_UP " PEAK %s  " LV_SYMBOL_LEFT LV_SYMBOL_RIGHT
                              " %s  " LV_SYMBOL_DOWN " 5x  OK 照片/视频", state, level);
    }
    /* Sensitivity changes only the red overlay, not the score. */
    static focus_view_t previous;
    bool same = previous.peaking && v.peaking && previous.zoom == v.zoom &&
                previous.col == v.col && previous.row == v.row;
    previous = v;
    if(same) return;
    /* Never compare different fields of view, even while a request is pending. */
    history_count = 0;
    lv_obj_add_flag(focus_trace, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(focus_value, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_y(status_label, ui_height - (v.peaking ? 73 : 48));
}

void camera_ui_focus_sample(unsigned value)
{
    /* One tiny alpha bitmap avoids a draw task for each line segment. */
    if(history_count < TRACE_W) ++history_count;
    else memmove(history, history + 1, (TRACE_W - 1) * sizeof(history[0]));
    history[history_count - 1] = value;
    unsigned low = value, high = value;
    for(unsigned i = 0; i < history_count; ++i) {
        if(history[i] < low) low = history[i];
        if(history[i] > high) high = history[i];
    }
    /* Auto-range the latest samples, with a 4 Y/px floor for quiet scenes. */
    unsigned span = high - low < 40 ? 40 : high - low;
    memset(trace_pixels, 0, sizeof(trace_pixels));
    int prev = 0;
    for(unsigned i = 0; i < history_count; ++i) {
        int y = TRACE_H - 1 - (history[i] - low) * (TRACE_H - 1) / span;
        if(!i) prev = y;
        int x = TRACE_W - history_count + i;
        for(int j = LV_MIN(prev, y); j <= LV_MAX(prev, y); ++j) trace_pixels[j][x] = 255;
        prev = y;
    }
    lv_image_cache_drop(&trace_image);
    lv_obj_invalidate(focus_trace);
    if(history_count == 1 || history[history_count - 2] != value)
        lv_label_set_text_fmt(focus_value, "Sobel %u.%u Y/px", value / 10, value % 10);
    if(history_count == 1) {
        lv_obj_remove_flag(focus_trace, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(focus_value, LV_OBJ_FLAG_HIDDEN);
    }
}

static camera_func_toggle_cb_t toggle_cb = NULL;
static void * toggle_cb_user_data = NULL;
static camera_func_value_cb_t value_cb = NULL;
static void * value_cb_user_data = NULL;

void camera_ui_create(int32_t width, int32_t height)
{
    ui_width = width;
    ui_height = height;

    active_func = app_config.cam_func_active;
    if(active_func < 0 || active_func >= (int)FUNC_COUNT) active_func = 0;

    camera_funcs[0].value = app_config.cam_func_flash_on ? 1 : 0;
    {
        int ev = app_config.cam_func_exposure_value;
        int idx = 2;
        for(int i = 0; i < EXPOSURE_COUNT; i++) {
            if(exposure_values[i] == ev) { idx = i; break; }
        }
        camera_funcs[1].value = idx;
    }

    camera_scr = app_screen_create();
    lv_obj_set_style_bg_color(camera_scr, lv_color_hex(0x1a1a1a), 0);
    lv_obj_set_style_pad_all(camera_scr, 0, 0);

    lv_obj_t * viewfinder = lv_obj_create(camera_scr);
    lv_obj_remove_style_all(viewfinder);
    lv_obj_set_size(viewfinder, width, height);
    lv_obj_set_pos(viewfinder, 0, 0);
    lv_obj_set_style_bg_color(viewfinder, lv_color_hex(0x2a2a2a), 0);
    lv_obj_set_style_bg_grad_color(viewfinder, lv_color_hex(0x0f0f0f), 0);
    lv_obj_set_style_bg_grad_dir(viewfinder, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_radius(viewfinder, 0, 0);
    lv_obj_set_style_border_width(viewfinder, 0, 0);
    lv_obj_set_style_pad_all(viewfinder, 0, 0);

    viewfinder_img = lv_image_create(viewfinder);
    lv_obj_set_size(viewfinder_img, width, height);
    lv_obj_set_pos(viewfinder_img, 0, 0);

#ifndef ATOMCAM_EMBEDDED
    lv_obj_t * overlay_label = lv_label_create(camera_scr);
    lv_obj_set_pos(overlay_label, 8, 8);
    lv_obj_set_style_text_color(overlay_label, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_text_font(overlay_label, APP_FONT_SMALL, 0);
    lv_obj_set_style_bg_color(overlay_label, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(overlay_label, LV_OPA_50, 0);
    lv_obj_set_style_pad_all(overlay_label, 4, 0);
    lv_obj_set_style_radius(overlay_label, 4, 0);
    {
        const char * bat;
        if(app_config.battery_level >= 80) bat = LV_SYMBOL_BATTERY_FULL;
        else if(app_config.battery_level >= 60) bat = LV_SYMBOL_BATTERY_3;
        else if(app_config.battery_level >= 40) bat = LV_SYMBOL_BATTERY_2;
        else if(app_config.battery_level >= 20) bat = LV_SYMBOL_BATTERY_1;
        else bat = LV_SYMBOL_BATTERY_EMPTY;
        char buf[48];
        lv_snprintf(buf, sizeof(buf), "%02d:%02d  %s %d%%",
                    app_config.time_hour, app_config.time_minute,
                    bat, app_config.battery_level);
        lv_label_set_text(overlay_label, buf);
    }

#endif

    /* Draw the two pictograms using LVGL primitives, independent of fonts. */
    mode_camera = lv_obj_create(camera_scr);
    lv_obj_remove_style_all(mode_camera);
    lv_obj_set_size(mode_camera, 22, 15);
    lv_obj_align(mode_camera, LV_ALIGN_BOTTOM_RIGHT, -10, -10);
    lv_obj_set_style_bg_color(mode_camera, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_bg_opa(mode_camera, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(mode_camera, 2, 0);
    lv_obj_t * lens = lv_obj_create(mode_camera);
    lv_obj_remove_style_all(lens);
    lv_obj_set_size(lens, 9, 9);
    lv_obj_center(lens);
    lv_obj_set_style_radius(lens, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(lens, lv_color_hex(0x222222), 0);
    lv_obj_set_style_bg_opa(lens, LV_OPA_COVER, 0);

    mode_video = lv_obj_create(camera_scr);
    lv_obj_remove_style_all(mode_video);
    lv_obj_set_size(mode_video, 25, 16);
    lv_obj_align(mode_video, LV_ALIGN_BOTTOM_RIGHT, -10, -10);
    lv_obj_t * body = lv_obj_create(mode_video);
    lv_obj_remove_style_all(body);
    lv_obj_set_size(body, 17, 14);
    lv_obj_set_pos(body, 0, 1);
    lv_obj_set_style_radius(body, 2, 0);
    lv_obj_set_style_bg_color(body, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_bg_opa(body, LV_OPA_COVER, 0);
    lv_obj_t * hood = lv_obj_create(mode_video);
    lv_obj_remove_style_all(hood);
    lv_obj_set_size(hood, 6, 10);
    lv_obj_set_pos(hood, 19, 3);
    lv_obj_set_style_bg_color(hood, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_bg_opa(hood, LV_OPA_COVER, 0);

    recording_time = lv_label_create(camera_scr);
    recording_seconds = UINT32_MAX;
    lv_obj_set_style_text_color(recording_time, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_text_font(recording_time, APP_FONT_SMALL, 0);
    lv_obj_set_style_bg_color(recording_time, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(recording_time, LV_OPA_50, 0);
    lv_obj_set_style_pad_all(recording_time, 4, 0);
    lv_obj_align(recording_time, LV_ALIGN_TOP_RIGHT, -22, 8);
    recording_dot = lv_obj_create(camera_scr);
    lv_obj_remove_style_all(recording_dot);
    lv_obj_set_size(recording_dot, 8, 8);
    lv_obj_align(recording_dot, LV_ALIGN_TOP_RIGHT, -10, 15);
    lv_obj_set_style_radius(recording_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(recording_dot, lv_color_hex(0xff0000), 0);
    lv_obj_set_style_bg_opa(recording_dot, LV_OPA_COVER, 0);
    camera_ui_set_video_mode(false);
    camera_ui_set_recording(false, 0);

    status_label = lv_label_create(camera_scr);
    lv_label_set_text(status_label, "");
    lv_obj_set_style_text_color(status_label, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_text_font(status_label, APP_FONT_SMALL, 0);
    lv_obj_set_pos(status_label, 8, height - 48);
    lv_obj_set_style_text_align(status_label, LV_TEXT_ALIGN_LEFT, 0);

    focus_hint = focus_label(6, -5);
    focus_value = focus_label(12 + TRACE_W, -28);
    focus_trace = lv_image_create(camera_scr);
    lv_image_set_src(focus_trace, &trace_image);
    lv_obj_align(focus_trace, LV_ALIGN_BOTTOM_LEFT, 6, -28);
    lv_obj_set_style_bg_color(focus_trace, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(focus_trace, LV_OPA_70, 0);
    lv_obj_set_style_image_recolor(focus_trace, lv_color_hex(0x68ffd5), 0);
}

void camera_ui_destroy(void)
{
    app_config.cam_func_active = active_func;
    app_config.cam_func_flash_on = camera_funcs[0].value ? 1 : 0;
    {
        int idx = camera_funcs[1].value;
        if(idx >= 0 && idx < EXPOSURE_COUNT) {
            app_config.cam_func_exposure_value = exposure_values[idx];
        }
    }
    app_config_save();

    if(camera_scr) {
        lv_obj_del(camera_scr);
    }
    lv_image_cache_drop(&trace_image);
    focus_hint = focus_trace = focus_value = NULL;
    camera_scr = NULL;
    viewfinder_img = NULL;
    status_label = NULL;
    mode_camera = NULL;
    mode_video = NULL;
    recording_time = NULL;
    recording_dot = NULL;
}

lv_obj_t * camera_ui_get_viewfinder(void)
{
    return viewfinder_img;
}

void camera_ui_show(void)
{
    if(!camera_scr) return;
    lv_scr_load(camera_scr);
}

void camera_ui_show_status(const char * sym, lv_color_t color)
{
    if(!status_label) return;
    lv_label_set_text(status_label, sym);
    lv_obj_set_style_text_color(status_label, color, 0);
}

void camera_ui_set_video_mode(bool video)
{
    video_mode = video;
    if(!mode_camera || !mode_video || !recording_time || !recording_dot) return;
    if(video) {
        lv_obj_add_flag(mode_camera, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(mode_video, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(recording_time, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(mode_camera, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(mode_video, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(recording_time, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(recording_dot, LV_OBJ_FLAG_HIDDEN);
    }
}

void camera_ui_set_recording(bool recording, uint32_t elapsed_ms)
{
    if(!recording_time || !recording_dot) return;
    uint32_t seconds = elapsed_ms / 1000;
    if(seconds != recording_seconds) {
        lv_label_set_text_fmt(recording_time, "%02u:%02u:%02u",
                              (unsigned)(seconds / 3600), (unsigned)((seconds / 60) % 60),
                              (unsigned)(seconds % 60));
        recording_seconds = seconds;
    }
    bool hidden = !video_mode || (recording && (elapsed_ms / 500) % 2 != 0);
    if(hidden != lv_obj_has_flag(recording_dot, LV_OBJ_FLAG_HIDDEN))
        lv_obj_set_flag(recording_dot, LV_OBJ_FLAG_HIDDEN, hidden);
}

void camera_ui_navigate_left(void)
{
    active_func--;
    if(active_func < 0) active_func = (int)FUNC_COUNT - 1;
}

void camera_ui_navigate_right(void)
{
    active_func++;
    if(active_func >= (int)FUNC_COUNT) active_func = 0;
}

void camera_ui_navigate_up(void)
{
    camera_func_desc_t * f = &camera_funcs[active_func];
    if(f->is_switch) {
        f->value = f->value ? 0 : 1;
        if(toggle_cb) toggle_cb(active_func, f->value, toggle_cb_user_data);
    } else {
        int idx = f->value + 1;
        if(idx >= f->value_count) idx = 0;
        f->value = idx;
        if(value_cb) value_cb(active_func, f->values[idx], value_cb_user_data);
    }
}

void camera_ui_navigate_down(void)
{
    camera_func_desc_t * f = &camera_funcs[active_func];
    if(f->is_switch) {
        f->value = f->value ? 0 : 1;
        if(toggle_cb) toggle_cb(active_func, f->value, toggle_cb_user_data);
    } else {
        int idx = f->value - 1;
        if(idx < 0) idx = f->value_count - 1;
        f->value = idx;
        if(value_cb) value_cb(active_func, f->values[idx], value_cb_user_data);
    }
}

void camera_ui_activate_focused(void)
{
}

void camera_ui_clear_focus(void)
{
}

void camera_ui_set_button_callback(camera_ui_btn_cb_t cb, void * user_data)
{
    LV_UNUSED(cb);
    LV_UNUSED(user_data);
}

void camera_ui_set_func_toggle_callback(camera_func_toggle_cb_t cb, void * user_data)
{
    toggle_cb = cb;
    toggle_cb_user_data = user_data;
}

void camera_ui_set_func_value_callback(camera_func_value_cb_t cb, void * user_data)
{
    value_cb = cb;
    value_cb_user_data = user_data;
}

const camera_func_desc_t * camera_ui_get_funcs(int * count)
{
    if(count) *count = (int)FUNC_COUNT;
    return camera_funcs;
}
