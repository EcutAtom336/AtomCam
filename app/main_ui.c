#include <lvgl.h>
#include "app_font.h"
#include "main_ui.h"
#include "status_bar.h"

typedef struct {
    const char * symbol;
    const char * label;
    main_ui_feature_t feature;
} feature_item_t;

static const feature_item_t feature_items[] = {
    { LV_SYMBOL_IMAGE,  "相册", MAIN_UI_FEATURE_GALLERY  },
    { LV_SYMBOL_SETTINGS, "设置",  MAIN_UI_FEATURE_SETTINGS },
    { LV_SYMBOL_IMAGE,   "相机", MAIN_UI_FEATURE_CAMERA },
    { LV_SYMBOL_AUDIO,   "播放器", MAIN_UI_FEATURE_PLAYER },
    { LV_SYMBOL_DIRECTORY, "文件", MAIN_UI_FEATURE_FILES },
#ifdef ATOMCAM_EMBEDDED
    { LV_SYMBOL_REFRESH, "重启", MAIN_UI_FEATURE_REBOOT },
#endif
};

#define ITEM_COUNT (sizeof(feature_items) / sizeof(feature_items[0]))

static lv_obj_t * main_scr = NULL;
static lv_obj_t * grid_cont = NULL;
static lv_obj_t * cards[ITEM_COUNT];
static lv_obj_t * focused_obj = NULL;
static lv_obj_t * prev_scr = NULL;

static main_ui_cb_t feature_cb = NULL;
static void * cb_user_data = NULL;

static int32_t scr_width = 320;
static int cols = 4;
static bool display_only;

static void update_focus_style(lv_obj_t * obj, bool focused)
{
    if(focused) {
        lv_obj_set_style_outline_color(obj, lv_color_hex(0xffdd00), 0);
        lv_obj_set_style_outline_width(obj, 2, 0);
        lv_obj_set_style_outline_pad(obj, 2, 0);
    } else {
        lv_obj_set_style_outline_width(obj, 0, 0);
    }
}

static void set_focused(lv_obj_t * obj)
{
    if(display_only || focused_obj == obj) return;
    if(focused_obj) update_focus_style(focused_obj, false);
    focused_obj = obj;
    if(focused_obj) {
        if(main_ui_is_visible()) status_bar_set_title("主页");
        update_focus_style(focused_obj, true);
        lv_obj_scroll_to_view(focused_obj, LV_ANIM_OFF);
    }
}

static int get_index(lv_obj_t * obj)
{
    for(size_t i = 0; i < ITEM_COUNT; i++) {
        if(cards[i] == obj) return (int)i;
    }
    return -1;
}

void main_ui_update_status_bar(void)
{
    status_bar_update();
}

void main_ui_create(int32_t width, int32_t height, bool lcd_only)
{
    scr_width = width;
    cols = width < 220 ? 2 : width < 300 ? 3 : 4;
    display_only = lcd_only;

    main_scr = app_screen_create();
    lv_obj_set_style_bg_color(main_scr, lv_color_hex(0x1a1a1a), 0);
    lv_obj_set_style_pad_all(main_scr, 0, 0);

    int32_t grid_w = width;
    int32_t grid_h = height - STATUS_BAR_H;
    /* Account for container padding and gaps in the flex layout. */
    int32_t tile_w = (grid_w - 16 - (cols - 1) * 8) / cols;
    int32_t tile_h = 80;

    grid_cont = lv_obj_create(main_scr);
    lv_obj_remove_style_all(grid_cont);
    lv_obj_set_size(grid_cont, grid_w, grid_h);
    lv_obj_set_pos(grid_cont, 0, STATUS_BAR_H);
    lv_obj_set_style_pad_all(grid_cont, 8, 0);
    lv_obj_set_style_pad_column(grid_cont, 8, 0);
    lv_obj_set_style_pad_row(grid_cont, 8, 0);
    lv_obj_set_flex_flow(grid_cont, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_scrollbar_mode(grid_cont, LV_SCROLLBAR_MODE_AUTO);

    for(size_t i = 0; i < ITEM_COUNT; i++) {
        lv_obj_t * card = lv_obj_create(grid_cont);
        lv_obj_remove_style_all(card);
        lv_obj_set_size(card, tile_w, tile_h);
        lv_obj_set_style_bg_color(card, lv_color_hex(0x2a2a2a), 0);
        lv_obj_set_style_bg_opa(card, LV_OPA_90, 0);
        lv_obj_set_style_radius(card, 8, 0);
        lv_obj_set_style_border_width(card, 0, 0);
        lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(card, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_all(card, 4, 0);

        lv_obj_t * icon = lv_label_create(card);
        lv_label_set_text(icon, feature_items[i].symbol);
        lv_obj_set_style_text_color(icon, lv_color_hex(display_only ? 0x888888 : 0xffffff), 0);
        lv_obj_set_style_text_font(icon, APP_FONT_ICON, 0);

        lv_obj_t * lbl = lv_label_create(card);
        lv_label_set_text(lbl, feature_items[i].label);
        lv_obj_set_style_text_color(lbl, lv_color_hex(display_only ? 0x888888 : 0xcccccc), 0);
        lv_obj_set_style_text_font(lbl, APP_FONT_SMALL, 0);

        if(display_only) {
            lv_obj_remove_flag(card, LV_OBJ_FLAG_CLICKABLE);
        }
        cards[i] = card;
    }

    set_focused(cards[0]);
}

void main_ui_destroy(void)
{
    if(main_scr) {
        main_ui_hide();
        lv_obj_del(main_scr);
    }
    main_scr = NULL;
    prev_scr = NULL;
    grid_cont = NULL;
    focused_obj = NULL;
    for(size_t i = 0; i < ITEM_COUNT; i++) {
        cards[i] = NULL;
    }
}

void main_ui_show(void)
{
    if(!main_scr) return;
    /* Keep the original screen: feature screens are destroyed before Home. */
    if(!prev_scr && lv_scr_act() != main_scr) prev_scr = lv_scr_act();
    status_bar_create(main_scr, scr_width);
    status_bar_set_visible(true);
    status_bar_set_title(display_only ? "主页 | 仅显示" : "主页");
    status_bar_update();
    lv_scr_load(main_scr);
    if(!focused_obj) {
        set_focused(cards[0]);
    }
}

void main_ui_hide(void)
{
    if(focused_obj) {
        update_focus_style(focused_obj, false);
        focused_obj = NULL;
    }
    if(prev_scr) {
        lv_scr_load(prev_scr);
        prev_scr = NULL;
    }
}

bool main_ui_is_visible(void)
{
    return main_scr && lv_scr_act() == main_scr;
}

void main_ui_set_callback(main_ui_cb_t cb, void * user_data)
{
    feature_cb = cb;
    cb_user_data = user_data;
}

void main_ui_navigate_up(void)
{
    int idx = get_index(focused_obj);
    if(idx < 0) return;
    int next = idx - cols;
    if(next < 0) next = (int)ITEM_COUNT - 1;
    if(next >= 0 && next < (int)ITEM_COUNT) {
        set_focused(cards[next]);
    }
}

void main_ui_navigate_down(void)
{
    int idx = get_index(focused_obj);
    if(idx < 0) return;
    int next = idx + cols;
    if(next >= (int)ITEM_COUNT) next = 0;
    if(next >= 0 && next < (int)ITEM_COUNT) {
        set_focused(cards[next]);
    }
}

void main_ui_navigate_left(void)
{
    int idx = get_index(focused_obj);
    if(idx < 0) return;
    int next = idx - 1;
    if(next < 0) next = (int)ITEM_COUNT - 1;
    set_focused(cards[next]);
}

void main_ui_navigate_right(void)
{
    int idx = get_index(focused_obj);
    if(idx < 0) return;
    int next = idx + 1;
    if(next >= (int)ITEM_COUNT) next = 0;
    set_focused(cards[next]);
}

void main_ui_activate(void)
{
    int idx = get_index(focused_obj);
    if(idx < 0) return;
    if(feature_cb) {
        feature_cb(feature_items[idx].feature, cb_user_data);
    }
}
