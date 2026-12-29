#include <lvgl.h>
#include "app_font.h"
#include "settings_ui.h"
#include "nav_util.h"
#include "app_config.h"
#include "main_ui.h"
#include "status_bar.h"
#include "setting_item.h"
#include "bsp_storage.h"
#ifdef ATOMCAM_EMBEDDED
#include "storage.h"
#else
#include "wifi_simulator.h"
#include "text_input_ui.h"
#endif

#include <stdio.h>
#include <string.h>

static lv_obj_t * settings_scr = NULL;
typedef struct {
    const char * icon;
    setting_item_t item;
    lv_obj_t * row;
    lv_obj_t * value_label;
} settings_row_t;

static const char * const media_storage_labels[] = { "自动", "外置", "内置" };
static const char * const jpeg_quality_labels[JPEG_QUALITY_COUNT] = {
    [JPEG_QUALITY_LOW] = "Low", [JPEG_QUALITY_NORMAL] = "Normal", [JPEG_QUALITY_HIGH] = "High"
};
static char internal_capacity_text[64] = "总计 --  可用 --";
static char external_capacity_text[64] = "总计 --  可用 --";

enum {
#ifdef ATOMCAM_EMBEDDED
    INTERNAL_CAPACITY_ROW = 2, EXTERNAL_CAPACITY_ROW,
#else
    INTERNAL_CAPACITY_ROW = 6, EXTERNAL_CAPACITY_ROW,
    WIFI_SWITCH_ROW, WIFI_SSID_ROW, WIFI_PASSWORD_ROW,
#endif
};

static settings_row_t settings_rows[] = {
#ifndef ATOMCAM_EMBEDDED
    { .icon = LV_SYMBOL_IMAGE, .item = { .type = SETTING_INTEGER,
      .data.integer = { &app_config.brightness, 0, 100, 1, true, 0, "%" } } },
    { .icon = LV_SYMBOL_VOLUME_MAX, .item = { .type = SETTING_INTEGER,
      .data.integer = { &app_config.volume, 0, 100, 1, true, 0, "%" } } },
#endif
    { .icon = "存储位置", .item = { .type = SETTING_ENUM,
      .data.enumeration = { &app_config.media_storage, media_storage_labels,
                            sizeof(media_storage_labels) / sizeof(media_storage_labels[0]) } } },
    { .icon = "JPEG Quality", .item = { .type = SETTING_ENUM,
      .data.enumeration = { &app_config.jpeg_quality, jpeg_quality_labels, JPEG_QUALITY_COUNT } } },
#ifndef ATOMCAM_EMBEDDED
    { .icon = "小时", .item = { .type = SETTING_INTEGER,
      .data.integer = { &app_config.time_hour, 0, 23, 1, true, 2, "" } } },
    { .icon = "分钟", .item = { .type = SETTING_INTEGER,
      .data.integer = { &app_config.time_minute, 0, 59, 1, true, 2, "" } } },
#endif
    { .icon = "内置", .item = { .type = SETTING_READ_ONLY,
      .data.read_only = { internal_capacity_text } } },
    { .icon = "外置", .item = { .type = SETTING_READ_ONLY,
      .data.read_only = { external_capacity_text } } },
#ifndef ATOMCAM_EMBEDDED
    { .icon = "WiFi", .item = { .type = SETTING_INTEGER,
      .data.integer = { &app_config.wifi_enabled, 0, 1, 1, true, 0, "" } } },
    { .icon = "SSID", .item = { .type = SETTING_READ_ONLY,
      .data.read_only = { app_config.wifi_ssid } } },
    { .icon = "密码", .item = { .type = SETTING_READ_ONLY,
      .data.read_only = { app_config.wifi_password } } },
#endif
};
#define SETTINGS_COUNT (sizeof(settings_rows) / sizeof(settings_rows[0]))

static lv_obj_t * focused_obj = NULL;

static int32_t scr_width = 320;
#ifndef ATOMCAM_EMBEDDED
static int32_t scr_height = 240;
#endif

static lv_obj_t * prev_scr = NULL;
#ifdef ATOMCAM_EMBEDDED
static int media_storage_at_entry, jpeg_quality_at_entry;
static uint32_t format_confirm_token, format_confirm_at, format_observed;
#define FORMAT_CONFIRM_MS 10000u
#endif

static lv_obj_t * focusable_objs[SETTINGS_COUNT];
static lv_timer_t * capacity_timer;
static bsp_storage_capacity_result_t capacity;
static unsigned capacity_queued, capacity_inflight;
static bool capacity_discard_inflight;
static unsigned spinner_frame;

static void refresh_value_labels(void);

static void format_capacity(char *out, size_t size, const bsp_storage_capacity_value_t *value,
                            bool loading)
{
    static const char frames[] = "|/-\\";
    if(loading) snprintf(out, size, "%c", frames[spinner_frame % 4]);
    else if(value->status == BSP_STORAGE_CAPACITY_NOT_REQUESTED) snprintf(out, size, "?");
    else if(value->status != BSP_STORAGE_CAPACITY_OK) snprintf(out, size, "N/A");
    else {
        uint64_t amount = value->bytes;
        unsigned remainder = 0;
        const char *units[] = { "B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB" };
        size_t unit = 0;
        while(amount >= 1024 && unit + 1 < sizeof(units) / sizeof(units[0])) {
            remainder = amount % 1024;
            amount /= 1024;
            ++unit;
        }
        if(unit == 0) snprintf(out, size, "%u%s", (unsigned)amount, units[unit]);
        else {
            /* Avoid the floating-point printf dependency on MCU builds. */
            unsigned tenths = (unsigned)amount * 10 + (remainder * 10 + 512) / 1024;
            snprintf(out, size, "%u.%u%s", tenths / 10, tenths % 10, units[unit]);
        }
    }
}

static void update_capacity_text(void)
{
    char total[24], free_space[24];
    unsigned active = capacity_queued | (capacity_discard_inflight ? 0 : capacity_inflight);
    format_capacity(total, sizeof(total), &capacity.internal_total, active & BSP_STORAGE_INTERNAL_TOTAL);
    format_capacity(free_space, sizeof(free_space), &capacity.internal_free,
                    active & BSP_STORAGE_INTERNAL_FREE);
    snprintf(internal_capacity_text, sizeof(internal_capacity_text), "总计 %s 可用 %s", total, free_space);
    format_capacity(total, sizeof(total), &capacity.external_total, active & BSP_STORAGE_EXTERNAL_TOTAL);
    format_capacity(free_space, sizeof(free_space), &capacity.external_free,
                    active & BSP_STORAGE_EXTERNAL_FREE);
    snprintf(external_capacity_text, sizeof(external_capacity_text), "总计 %s 可用 %s", total, free_space);
#ifdef ATOMCAM_EMBEDDED
    uint32_t token = atomcam_tf_format_snapshot();
    const char *message = NULL;
    if(format_confirm_token != token || lv_tick_elaps(format_confirm_at) >= FORMAT_CONFIRM_MS)
        format_confirm_token = 0;
    switch(atomcam_tf_format_state(token)) {
        case ATOMCAM_TF_FORMAT_OFFERED:
            message = format_confirm_token ? "清空 TF 卡？按右键确认" : "格式不支持，F1 格式化";
            break;
        case ATOMCAM_TF_FORMAT_QUEUED:
        case ATOMCAM_TF_FORMAT_RUNNING: message = "正在格式化，请勿拔卡"; break;
        case ATOMCAM_TF_FORMAT_FAILED: message = "格式化失败，请查看串口"; break;
        default: break;
    }
    if(message) snprintf(external_capacity_text, sizeof(external_capacity_text), "%s", message);
#endif
    refresh_value_labels();
}

static void capacity_tick(lv_timer_t *timer)
{
    bsp_storage_capacity_result_t result;
    (void)timer;
    if(capacity_inflight) {
        int state = bsp_storage_capacity_poll(&result);
        if(state != 0) {
            if(!capacity_discard_inflight) {
                if(state < 0) {
                    memset(&result, 0, sizeof(result));
                    result.internal_total.status = result.internal_free.status = BSP_STORAGE_CAPACITY_ERROR;
                    result.external_total.status = result.external_free.status = BSP_STORAGE_CAPACITY_ERROR;
                }
                if(capacity_inflight & BSP_STORAGE_INTERNAL_TOTAL) capacity.internal_total = result.internal_total;
                if(capacity_inflight & BSP_STORAGE_INTERNAL_FREE) capacity.internal_free = result.internal_free;
                if(capacity_inflight & BSP_STORAGE_EXTERNAL_TOTAL) capacity.external_total = result.external_total;
                if(capacity_inflight & BSP_STORAGE_EXTERNAL_FREE) capacity.external_free = result.external_free;
            }
            capacity_inflight = 0;
            capacity_discard_inflight = false;
        }
    }
#ifdef ATOMCAM_EMBEDDED
    uint32_t token = atomcam_tf_format_snapshot();
    if(token != format_observed && atomcam_tf_format_state(token) == ATOMCAM_TF_FORMAT_DONE) {
        capacity.external_free = (bsp_storage_capacity_value_t){0};
        capacity_queued |= BSP_STORAGE_EXTERNAL_TOTAL;
        if(capacity_inflight) capacity_discard_inflight = true;
    }
    format_observed = token;
#endif
    if(!capacity_inflight && capacity_queued) {
        unsigned flags = capacity_queued;
        capacity_queued = 0;
        if(bsp_storage_capacity_request(flags) == 0) capacity_inflight = flags;
        else {
            if(flags & BSP_STORAGE_INTERNAL_TOTAL) capacity.internal_total.status = BSP_STORAGE_CAPACITY_ERROR;
            if(flags & BSP_STORAGE_INTERNAL_FREE) capacity.internal_free.status = BSP_STORAGE_CAPACITY_ERROR;
            if(flags & BSP_STORAGE_EXTERNAL_TOTAL) capacity.external_total.status = BSP_STORAGE_CAPACITY_ERROR;
            if(flags & BSP_STORAGE_EXTERNAL_FREE) capacity.external_free.status = BSP_STORAGE_CAPACITY_ERROR;
        }
    }
    ++spinner_frame;
    update_capacity_text();
}

static void update_focus_style(lv_obj_t * obj, bool focused)
{
    if(focused) {
        lv_obj_set_style_outline_color(obj, lv_color_hex(0xffdd00), 0);
        lv_obj_set_style_outline_width(obj, 2, 0);
        lv_obj_set_style_outline_pad(obj, 2, 0);
        lv_obj_set_style_bg_color(obj, lv_color_hex(0x3a3a3a), 0);
    } else {
        lv_obj_set_style_outline_width(obj, 0, 0);
        lv_obj_set_style_bg_color(obj, lv_color_hex(0x2a2a2a), 0);
    }
}

static lv_obj_t * settings_content = NULL;

static void set_focused(lv_obj_t * obj)
{
    if(focused_obj == obj) return;
#ifdef ATOMCAM_EMBEDDED
    format_confirm_token = 0;
#endif
    if(focused_obj) update_focus_style(focused_obj, false);
    focused_obj = obj;
    if(focused_obj) {
        update_focus_style(focused_obj, true);
        if(settings_content) {
            lv_coord_t row_h = lv_obj_get_height(focused_obj);
            lv_coord_t content_h = lv_obj_get_height(settings_content);
            lv_coord_t target_y = lv_obj_get_y(focused_obj) - (content_h - row_h) / 2;
            lv_obj_scroll_to_y(settings_content, target_y, LV_ANIM_ON);
        }
    }
}

static lv_obj_t * create_setting_row(lv_obj_t * parent, const char * icon,
                                      const char * val_text,
                                      lv_obj_t ** value_label_out)
{
    lv_obj_t * row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, scr_width - 24, 48);
    lv_obj_set_style_bg_color(row, lv_color_hex(0x2a2a2a), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_90, 0);
    lv_obj_set_style_radius(row, 10, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 6, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 8, 0);
    lv_obj_set_style_clip_corner(row, true, 0);

    lv_obj_t * icon_label = lv_label_create(row);
    lv_label_set_text(icon_label, icon);
    lv_obj_set_style_text_color(icon_label, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_min_width(icon_label, 24, 0);

    lv_obj_t * val_label = lv_label_create(row);
    lv_label_set_text(val_label, val_text);
    lv_obj_set_style_text_color(val_label, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_text_font(val_label, APP_FONT_TITLE, 0);
    lv_obj_set_flex_grow(val_label, 1);
    lv_obj_set_style_text_align(val_label, LV_TEXT_ALIGN_CENTER, 0);

    if(value_label_out) *value_label_out = val_label;
    return row;
}

static void refresh_value_labels(void)
{
    char buf[WIFI_PASSWORD_MAX_LEN + 1];
    for(size_t i = 0; i < SETTINGS_COUNT; i++) {
#ifndef ATOMCAM_EMBEDDED
        if(i == WIFI_SWITCH_ROW) snprintf(buf, sizeof(buf), "%s", app_config.wifi_enabled ? "开" : "关");
        else
#endif
            setting_item_format(&settings_rows[i].item, buf, sizeof(buf));
        if(settings_rows[i].value_label) lv_label_set_text(settings_rows[i].value_label, buf);
    }
}

void settings_ui_create(int32_t width, int32_t height)
{
    scr_width = width;
#ifndef ATOMCAM_EMBEDDED
    scr_height = height;
#endif

    settings_scr = app_screen_create();
    lv_obj_set_style_bg_color(settings_scr, lv_color_hex(0x1a1a1a), 0);
    lv_obj_set_style_bg_opa(settings_scr, LV_OPA_100, 0);
    lv_obj_set_style_pad_all(settings_scr, 0, 0);

    status_bar_create(settings_scr, width);
    status_bar_set_title("设置");

    settings_content = lv_obj_create(settings_scr);
    lv_obj_remove_style_all(settings_content);
    lv_obj_set_size(settings_content, width, height - STATUS_BAR_H);
    lv_obj_set_pos(settings_content, 0, STATUS_BAR_H);
    lv_obj_set_style_pad_all(settings_content, 12, 0);
    lv_obj_set_flex_flow(settings_content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(settings_content, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(settings_content, 12, 0);
    lv_obj_set_scrollbar_mode(settings_content, LV_SCROLLBAR_MODE_OFF);

    for(size_t i = 0; i < SETTINGS_COUNT; i++) {
        settings_rows[i].row = create_setting_row(settings_content, settings_rows[i].icon, "",
                                                  &settings_rows[i].value_label);
        focusable_objs[i] = settings_rows[i].row;
        if(i == INTERNAL_CAPACITY_ROW || i == EXTERNAL_CAPACITY_ROW)
            lv_obj_set_style_text_font(settings_rows[i].value_label, APP_FONT_CAPTION, 0);
    }
    refresh_value_labels();
}

void settings_ui_destroy(void)
{
    if(capacity_timer) { lv_timer_delete(capacity_timer); capacity_timer = NULL; }
    capacity_queued = 0;
    if(capacity_inflight) capacity_discard_inflight = true;
    if(settings_scr) {
        lv_obj_del(settings_scr);
    }
    settings_scr = NULL;
    for(size_t i = 0; i < SETTINGS_COUNT; i++) {
        settings_rows[i].row = NULL;
        settings_rows[i].value_label = NULL;
        focusable_objs[i] = NULL;
    }
    settings_content = NULL;
    focused_obj = NULL;
}

void settings_ui_show(void)
{
    if(!settings_scr) return;
    prev_scr = lv_scr_act();
#ifdef ATOMCAM_EMBEDDED
    media_storage_at_entry = app_config.media_storage;
    jpeg_quality_at_entry = app_config.jpeg_quality;
    format_confirm_token = 0;
    format_observed = atomcam_tf_format_snapshot();
#endif
    memset(&capacity, 0, sizeof(capacity));
    capacity_queued = BSP_STORAGE_INTERNAL_TOTAL | BSP_STORAGE_EXTERNAL_TOTAL;
    if(capacity_inflight) capacity_discard_inflight = true;
    spinner_frame = 0;
    if(!capacity_timer) capacity_timer = lv_timer_create(capacity_tick, 150, NULL);
    if(capacity_timer) capacity_tick(NULL);
    else {
        capacity_queued = 0;
        capacity.internal_total.status = BSP_STORAGE_CAPACITY_ERROR;
        capacity.external_total.status = BSP_STORAGE_CAPACITY_ERROR;
        update_capacity_text();
    }
    status_bar_create(settings_scr, scr_width);
    status_bar_set_visible(true);
    status_bar_set_title("设置");
    status_bar_update();
    lv_scr_load(settings_scr);
    set_focused(settings_rows[0].row);
}

void settings_ui_hide(void)
{
    if(capacity_timer) { lv_timer_delete(capacity_timer); capacity_timer = NULL; }
    capacity_queued = 0;
    if(capacity_inflight) capacity_discard_inflight = true;
    if(focused_obj) {
        update_focus_style(focused_obj, false);
        focused_obj = NULL;
    }
#ifdef ATOMCAM_EMBEDDED
    format_confirm_token = 0;
    if(media_storage_at_entry != app_config.media_storage ||
       jpeg_quality_at_entry != app_config.jpeg_quality)
#endif
        app_config_save();
    if(prev_scr) {
        lv_scr_load(prev_scr);
        prev_scr = NULL;
    }
}

bool settings_ui_is_visible(void)
{
    return settings_scr && lv_scr_act() == settings_scr;
}

void settings_ui_navigate_up(void)
{
    lv_obj_t * next = nav_find_nearest(focused_obj, NAV_DIR_UP, focusable_objs, SETTINGS_COUNT);
    if(next) set_focused(next);
}

void settings_ui_navigate_down(void)
{
    lv_obj_t * next = nav_find_nearest(focused_obj, NAV_DIR_DOWN, focusable_objs, SETTINGS_COUNT);
    if(next) set_focused(next);
}

#ifndef ATOMCAM_EMBEDDED
static void apply_wifi_state(void)
{
    if(app_config.wifi_enabled)
        wifi_simulator_connect(app_config.wifi_ssid, app_config.wifi_password);
    else
        wifi_simulator_disconnect();
    app_config_save();
    main_ui_update_status_bar();
}

static void wifi_text_changed(const char *text, void *user_data)
{
    char *dest;
    size_t size;
    if(user_data == &settings_rows[WIFI_SSID_ROW]) {
        dest = app_config.wifi_ssid;
        size = sizeof(app_config.wifi_ssid);
    } else {
        dest = app_config.wifi_password;
        size = sizeof(app_config.wifi_password);
    }
    snprintf(dest, size, "%s", text ? text : "");
    if(app_config.wifi_enabled)
        wifi_simulator_connect(app_config.wifi_ssid, app_config.wifi_password);
    app_config_save();
    refresh_value_labels();
    main_ui_update_status_bar();
}
#endif

static void adjust_value(int delta)
{
    if(!focused_obj) return;
    for(size_t i = 0; i < SETTINGS_COUNT; i++) {
        if(settings_rows[i].row == focused_obj) {
            if(setting_item_adjust(&settings_rows[i].item, delta)) {
                refresh_value_labels();
#ifndef ATOMCAM_EMBEDDED
                if(i == WIFI_SWITCH_ROW) apply_wifi_state();
                else
#endif
                    main_ui_update_status_bar();
            }
            return;
        }
    }
}

void settings_ui_navigate_left(void)
{
#ifdef ATOMCAM_EMBEDDED
    if(format_confirm_token) {
        format_confirm_token = 0;
        update_capacity_text();
        return;
    }
#endif
    adjust_value(-1);
}

void settings_ui_navigate_right(void)
{
#ifdef ATOMCAM_EMBEDDED
    if(format_confirm_token && focused_obj == settings_rows[EXTERNAL_CAPACITY_ROW].row) {
        if(lv_tick_elaps(format_confirm_at) < FORMAT_CONFIRM_MS)
            (void)atomcam_tf_format_request(format_confirm_token);
        format_confirm_token = 0;
        update_capacity_text();
        return;
    }
#endif
    adjust_value(1);
}

void settings_ui_activate(void)
{
    unsigned flags, free_flag;
    bsp_storage_capacity_value_t *free_space;
    if(!focused_obj) return;
#ifndef ATOMCAM_EMBEDDED
    if(focused_obj == settings_rows[WIFI_SWITCH_ROW].row) {
        adjust_value(1);
        return;
    }
    if(focused_obj == settings_rows[WIFI_SSID_ROW].row) {
        text_input_ui_show(scr_width, scr_height, "SSID", app_config.wifi_ssid,
                           sizeof(app_config.wifi_ssid) - 1, wifi_text_changed,
                           &settings_rows[WIFI_SSID_ROW]);
        return;
    }
    if(focused_obj == settings_rows[WIFI_PASSWORD_ROW].row) {
        text_input_ui_show(scr_width, scr_height, "密码", app_config.wifi_password,
                           sizeof(app_config.wifi_password) - 1, wifi_text_changed,
                           &settings_rows[WIFI_PASSWORD_ROW]);
        return;
    }
#endif
    if(focused_obj == settings_rows[INTERNAL_CAPACITY_ROW].row) {
        flags = BSP_STORAGE_INTERNAL_TOTAL | BSP_STORAGE_INTERNAL_FREE;
        free_flag = BSP_STORAGE_INTERNAL_FREE;
        free_space = &capacity.internal_free;
    }
    else if(focused_obj == settings_rows[EXTERNAL_CAPACITY_ROW].row) {
#ifdef ATOMCAM_EMBEDDED
        uint32_t token = atomcam_tf_format_snapshot();
        atomcam_tf_format_state_t state = atomcam_tf_format_state(token);
        if(state == ATOMCAM_TF_FORMAT_OFFERED) {
            format_confirm_token = token;
            format_confirm_at = lv_tick_get();
            update_capacity_text();
            return;
        }
        if(state == ATOMCAM_TF_FORMAT_QUEUED || state == ATOMCAM_TF_FORMAT_RUNNING ||
           state == ATOMCAM_TF_FORMAT_FAILED) return;
#endif
        flags = BSP_STORAGE_EXTERNAL_TOTAL | BSP_STORAGE_EXTERNAL_FREE;
        free_flag = BSP_STORAGE_EXTERNAL_FREE;
        free_space = &capacity.external_free;
    }
    else return;

    /* A queued or active request already satisfies repeated Enter presses.
     * An old request discarded on reopening must not suppress a fresh one. */
    unsigned active = capacity_queued | (capacity_discard_inflight ? 0 : capacity_inflight);
    if(active & free_flag) return;
    if(capacity_timer) capacity_queued |= flags;
    else free_space->status = BSP_STORAGE_CAPACITY_ERROR;
    update_capacity_text();
}
