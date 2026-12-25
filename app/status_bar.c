#include "status_bar.h"
#if !defined(ATOMCAM_LCD_ONLY) && !defined(ATOMCAM_EMBEDDED)
#include "app_config.h"
#include "wifi_simulator.h"
#endif

static lv_obj_t * bar = NULL;
static lv_obj_t * time_label = NULL;
static lv_obj_t * title_label = NULL;
static lv_obj_t * battery_label = NULL;
static lv_obj_t * wifi_indicator = NULL;
static bool display_only;

void status_bar_set_display_only(bool enabled)
{
    display_only = enabled;
}

#if !defined(ATOMCAM_LCD_ONLY) && !defined(ATOMCAM_EMBEDDED)
static const char * battery_icon(int level)
{
    if(level >= 80) return LV_SYMBOL_BATTERY_FULL;
    if(level >= 60) return LV_SYMBOL_BATTERY_3;
    if(level >= 40) return LV_SYMBOL_BATTERY_2;
    if(level >= 20) return LV_SYMBOL_BATTERY_1;
    return LV_SYMBOL_BATTERY_EMPTY;
}
#endif

void status_bar_update(void)
{
#if !defined(ATOMCAM_LCD_ONLY) && !defined(ATOMCAM_EMBEDDED)
    if(display_only || !time_label || !battery_label) return;
    char buf[64];
    lv_snprintf(buf, sizeof(buf), "%02d:%02d",
                app_config.time_hour, app_config.time_minute);
    lv_label_set_text(time_label, buf);
    lv_snprintf(buf, sizeof(buf), "%s %d%%",
                battery_icon(app_config.battery_level), app_config.battery_level);
    lv_label_set_text(battery_label, buf);
    if(wifi_indicator) {
        if(wifi_simulator_is_connected()) {
            lv_obj_remove_flag(wifi_indicator, LV_OBJ_FLAG_HIDDEN);
        } else lv_obj_add_flag(wifi_indicator, LV_OBJ_FLAG_HIDDEN);
    }
#endif
}

static void bar_deleted(lv_event_t *event)
{
    if(lv_event_get_target(event) == bar) status_bar_destroy();
}

void status_bar_create(lv_obj_t * parent, int32_t width)
{
    if(bar) {
        lv_obj_t * p = lv_obj_get_parent(bar);
        if(p != parent) {
            lv_obj_del(bar);
            bar = NULL;
        }
    }
    if(!bar) {
        bar = lv_obj_create(parent);
        lv_obj_add_event_cb(bar, bar_deleted, LV_EVENT_DELETE, NULL);
        lv_obj_remove_style_all(bar);
        lv_obj_set_size(bar, width, STATUS_BAR_H);
        lv_obj_set_pos(bar, 0, 0);
        lv_obj_set_style_bg_color(bar, lv_color_hex(0x000000), 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_80, 0);
        lv_obj_set_style_pad_hor(bar, 8, 0);
        lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

        if(display_only) {
            lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        } else {
            time_label = lv_label_create(bar);
            lv_obj_set_style_text_color(time_label, lv_color_hex(0xffffff), 0);
            lv_obj_set_style_text_font(time_label, &lv_font_montserrat_14, 0);
        }

        title_label = lv_label_create(bar);
        lv_obj_set_style_text_color(title_label, lv_color_hex(0xffffff), 0);
        lv_obj_set_style_text_font(title_label, &lv_font_montserrat_14, 0);
        if(display_only) return;

        lv_obj_t * right = lv_obj_create(bar);
        lv_obj_remove_style_all(right);
        lv_obj_set_size(right, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(right, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(right, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(right, 5, 0);

        wifi_indicator = lv_label_create(right);
        lv_label_set_text(wifi_indicator, LV_SYMBOL_WIFI);
        lv_obj_set_style_text_color(wifi_indicator, lv_color_hex(0xffffff), 0);
        lv_obj_set_style_text_font(wifi_indicator, &lv_font_montserrat_14, 0);

        battery_label = lv_label_create(right);
        lv_obj_set_style_text_color(battery_label, lv_color_hex(0x00ff00), 0);
        lv_obj_set_style_text_font(battery_label, &lv_font_montserrat_14, 0);
    }
    status_bar_update();
}

void status_bar_destroy(void)
{
    bar = NULL;
    time_label = NULL;
    title_label = NULL;
    battery_label = NULL;
    wifi_indicator = NULL;
}

void status_bar_set_visible(bool visible)
{
    if(!bar) return;
    if(visible) {
        lv_obj_remove_flag(bar, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(bar, LV_OBJ_FLAG_HIDDEN);
    }
}

bool status_bar_is_visible(void)
{
    return bar && !lv_obj_has_flag(bar, LV_OBJ_FLAG_HIDDEN);
}

void status_bar_set_title(const char * title)
{
    if(!title_label) return;
    lv_label_set_text(title_label, title);
}
