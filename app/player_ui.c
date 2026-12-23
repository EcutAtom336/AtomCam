#include "player_ui.h"
#include <lvgl.h>
#include "status_bar.h"
#include <math.h>
#include <stdio.h>

static lv_obj_t *screen;
static lv_obj_t *previous_screen;
static lv_obj_t *owned_bar;
static lv_obj_t *player_page;
static lv_obj_t *list_page;
static lv_obj_t *track_label;
static lv_obj_t *state_label;
static lv_obj_t *volume_label;
static lv_obj_t *progress_bar;
static lv_obj_t *position_label;
static lv_obj_t *duration_label;
static lv_obj_t *selected_row;
static size_t list_count;
static int32_t screen_width;

static void bar_deleted(lv_event_t *e)
{
    LV_UNUSED(e);
    owned_bar = NULL;
}

static void attach_status_bar(void)
{
    status_bar_create(screen, screen_width);
    if(!owned_bar) {
        /* A newly created status bar is the last child of the screen. */
        owned_bar = lv_obj_get_child(screen, -1);
        lv_obj_add_event_cb(owned_bar, bar_deleted, LV_EVENT_DELETE, NULL);
    }
    status_bar_set_visible(true);
    status_bar_set_title("Player");
    status_bar_update();
}

void player_ui_destroy(void)
{
    if(!screen) return;
    if(lv_scr_act() == screen) {
        lv_obj_t *target = previous_screen;
        if(!target || target == screen || !lv_obj_is_valid(target)) target = lv_obj_create(NULL);
        if(target) lv_scr_load(target);
        else return;
    }
    if(owned_bar) status_bar_destroy();
    lv_obj_delete(screen);
    screen = NULL;
    previous_screen = NULL;
    owned_bar = NULL;
    player_page = NULL;
    list_page = NULL;
    track_label = NULL;
    state_label = NULL;
    volume_label = NULL;
    progress_bar = NULL;
    position_label = NULL;
    duration_label = NULL;
    selected_row = NULL;
    list_count = 0;
}

void player_ui_create(int32_t width, int32_t height)
{
    player_ui_destroy();
    if(screen || width <= 0 || height <= STATUS_BAR_H) return;
    screen_width = width;
    screen = lv_obj_create(NULL);
    if(!screen) return;
    lv_obj_set_style_bg_color(screen, lv_color_hex(0x1a1a1a), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(screen, 0, 0);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

    player_page = lv_obj_create(screen);
    lv_obj_remove_style_all(player_page);
    lv_obj_set_size(player_page, width, height - STATUS_BAR_H);
    lv_obj_set_pos(player_page, 0, STATUS_BAR_H);
    lv_obj_set_flex_flow(player_page, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(player_page, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(player_page, 10, 0);
    lv_obj_remove_flag(player_page, LV_OBJ_FLAG_SCROLLABLE);

    track_label = lv_label_create(player_page);
    lv_obj_set_width(track_label, width > 24 ? width - 24 : width);
    lv_label_set_long_mode(track_label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(track_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(track_label, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_text_font(track_label, &lv_font_montserrat_20, 0);
    state_label = lv_label_create(player_page);
    lv_obj_set_style_text_color(state_label, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_text_font(state_label, &lv_font_montserrat_16, 0);
    volume_label = lv_label_create(player_page);
    lv_obj_set_style_text_color(volume_label, lv_color_hex(0xaaaaaa), 0);
    lv_obj_set_style_text_font(volume_label, &lv_font_montserrat_14, 0);

    lv_obj_t *progress_area = lv_obj_create(player_page);
    lv_obj_remove_style_all(progress_area);
    lv_obj_set_size(progress_area, width > 32 ? width - 32 : width, 38);
    lv_obj_remove_flag(progress_area, LV_OBJ_FLAG_SCROLLABLE);
    progress_bar = lv_bar_create(progress_area);
    lv_obj_set_size(progress_bar, LV_PCT(100), 6);
    lv_obj_align(progress_bar, LV_ALIGN_TOP_MID, 0, 0);
    lv_bar_set_range(progress_bar, 0, 1000);
    lv_obj_set_style_bg_color(progress_bar, lv_color_hex(0x555555), LV_PART_MAIN);
    lv_obj_set_style_bg_color(progress_bar, lv_color_hex(0xffdd00), LV_PART_INDICATOR);
    position_label = lv_label_create(progress_area);
    duration_label = lv_label_create(progress_area);
    lv_obj_set_style_text_color(position_label, lv_color_hex(0xaaaaaa), 0);
    lv_obj_set_style_text_color(duration_label, lv_color_hex(0xaaaaaa), 0);
    lv_obj_set_style_text_font(position_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_font(duration_label, &lv_font_montserrat_14, 0);
    lv_obj_align(position_label, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_align(duration_label, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    player_ui_set_progress(0, 0);

    list_page = lv_obj_create(screen);
    lv_obj_remove_style_all(list_page);
    lv_obj_set_size(list_page, width, height - STATUS_BAR_H);
    lv_obj_set_pos(list_page, 0, STATUS_BAR_H);
    lv_obj_set_style_pad_all(list_page, 8, 0);
    lv_obj_set_style_pad_row(list_page, 6, 0);
    lv_obj_set_flex_flow(list_page, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(list_page, LV_DIR_VER);
    lv_obj_add_flag(list_page, LV_OBJ_FLAG_HIDDEN);
    player_ui_set_track(NULL, 0, false);
}

void player_ui_show(void)
{
    if(!screen) return;
    if(lv_scr_act() != screen) previous_screen = lv_scr_act();
    attach_status_bar();
    lv_scr_load(screen);
}

void player_ui_set_track(const char *name, int volume, bool playing)
{
    if(!screen) return;
    if(volume < 0) volume = 0;
    if(volume > 100) volume = 100;
    lv_label_set_text(track_label, name && *name ? name : "No track");
    lv_label_set_text(state_label, playing ? LV_SYMBOL_PLAY " Playing" : LV_SYMBOL_PAUSE " Paused");
    lv_label_set_text_fmt(volume_label, "Volume: %d%%", volume);
}

static void set_time_label(lv_obj_t *label, double seconds)
{
    char text[32];
    if(!isfinite(seconds) || seconds < 0) {
        lv_label_set_text(label, "--:--");
        return;
    }
    /* Bound the conversion even for unrealistic input values. */
    if(seconds > UINT32_MAX) seconds = UINT32_MAX;
    uint32_t value = (uint32_t)seconds;
    unsigned long hours = (unsigned long)(value / 3600);
    unsigned long minutes = (unsigned long)((value / 60) % 60);
    unsigned long secs = (unsigned long)(value % 60);
    if(hours) snprintf(text, sizeof(text), "%lu:%02lu:%02lu", hours, minutes, secs);
    else snprintf(text, sizeof(text), "%02lu:%02lu", minutes, secs);
    lv_label_set_text(label, text);
}

void player_ui_set_progress(double position, double duration)
{
    if(!progress_bar) return;
    bool known_duration = isfinite(duration) && duration > 0;
    if(!isfinite(position) || position < 0) position = 0;
    if(known_duration && position > duration) position = duration;
    lv_bar_set_value(progress_bar, known_duration ? (int32_t)((position / duration) * 1000) : 0, LV_ANIM_OFF);
    set_time_label(position_label, position);
    set_time_label(duration_label, known_duration ? duration : -1);
    /* Re-align after changing label widths. */
    lv_obj_align(duration_label, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
}

void player_ui_list_select(size_t selected)
{
    if(!list_page) return;
    if(selected_row) lv_obj_set_style_border_width(selected_row, 0, 0);
    selected_row = NULL;
    if(selected >= list_count) return;
    selected_row = lv_obj_get_child(list_page, (int32_t)selected);
    if(!selected_row) return;
    lv_obj_set_style_border_color(selected_row, lv_color_hex(0xffdd00), 0);
    lv_obj_set_style_border_width(selected_row, 2, 0);
    lv_obj_update_layout(list_page);
    lv_obj_scroll_to_view(selected_row, LV_ANIM_OFF);
}

void player_ui_show_list(const char *const *names, size_t count, size_t selected)
{
    if(!screen) return;
    selected_row = NULL;
    list_count = 0;
    lv_obj_clean(list_page);
    if(!names) count = 0;
    for(size_t i = 0; i < count && i < INT32_MAX; i++) {
        lv_obj_t *row = lv_obj_create(list_page);
        lv_obj_remove_style_all(row);
        lv_obj_set_width(row, LV_PCT(100));
        lv_obj_set_height(row, 40);
        lv_obj_set_style_bg_color(row, lv_color_hex(0x333333), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(row, 4, 0);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t *label = lv_label_create(row);
        lv_obj_set_width(label, LV_PCT(90));
        lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
        lv_label_set_text(label, names[i] ? names[i] : "");
        lv_obj_set_style_text_color(label, lv_color_hex(0xffffff), 0);
        lv_obj_align(label, LV_ALIGN_LEFT_MID, 8, 0);
        list_count++;
    }
    if(!list_count) {
        lv_obj_t *label = lv_label_create(list_page);
        lv_label_set_text(label, "No audio files");
        lv_obj_set_style_text_color(label, lv_color_hex(0x888888), 0);
    }
    lv_obj_add_flag(player_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(list_page, LV_OBJ_FLAG_HIDDEN);
    player_ui_list_select(selected);
}

void player_ui_show_player(void)
{
    if(!screen) return;
    lv_obj_add_flag(list_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(player_page, LV_OBJ_FLAG_HIDDEN);
}
