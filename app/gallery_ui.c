#include <lvgl.h>
#include "src/draw/lv_image_decoder_private.h"
#include "gallery_ui.h"
#include "photo_viewer_ui.h"
#include "nav_util.h"
#include "status_bar.h"
#include "bsp_storage.h"
#include "thumbnail_geometry.h"

#define MAX_PHOTOS BSP_STORAGE_MAX_PHOTOS
#define COLS 4
#define MARGIN 8
#define COL_PAD 6
#define ROW_PAD 6

static int32_t scr_width = 320;
static int32_t scr_height = 240;

static lv_obj_t * gallery_scr = NULL;
static lv_obj_t * grid_cont = NULL;
static lv_obj_t * empty_label = NULL;

static lv_obj_t * focused_obj = NULL;
static lv_obj_t * prev_scr = NULL;

static lv_obj_t * thumbnails[MAX_PHOTOS];
static lv_draw_buf_t * thumb_bufs[MAX_PHOTOS];
static char photo_files[MAX_PHOTOS][BSP_STORAGE_PHOTO_PATH_SIZE];
static int photo_count = 0;

static int fs_index = 0;

static void on_thumbnail_clicked(lv_event_t * e);

static int get_thumb_w(void)
{
    int avail = scr_width - MARGIN * 2 - COL_PAD * (COLS - 1);
    return avail / COLS;
}

static int get_thumb_h(void)
{
    return get_thumb_w() * 3 / 4;
}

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
    if(focused_obj == obj) return;
    if(focused_obj) update_focus_style(focused_obj, false);
    focused_obj = obj;
    if(focused_obj) {
        update_focus_style(focused_obj, true);
        lv_obj_scroll_to_view(focused_obj, LV_ANIM_ON);
    }
}

static lv_draw_buf_t * load_image_scaled(const char * filepath, int target_w, int target_h)
{
    lv_image_decoder_dsc_t dsc;
    lv_result_t res = lv_image_decoder_open(&dsc, filepath, NULL);
    if(res != LV_RESULT_OK) return NULL;

    int orig_w = (int)dsc.header.w;
    int orig_h = (int)dsc.header.h;
    lv_color_format_t cf = dsc.header.cf;
    uint8_t bpp = lv_color_format_get_bpp(cf);
    uint8_t bpp_byte = (bpp + 7) / 8;

    if(!dsc.decoded) {
        lv_draw_buf_t * full = lv_draw_buf_create(orig_w, orig_h, cf, LV_STRIDE_AUTO);
        if(!full) { lv_image_decoder_close(&dsc); return NULL; }
        full->header.flags |= LV_IMAGE_FLAGS_MODIFIABLE;

        lv_area_t decoded_area = {LV_COORD_MIN, LV_COORD_MIN, LV_COORD_MIN, LV_COORD_MIN};
        for(int y = 0; y < orig_h; y++) {
            lv_area_t area = {0, y, orig_w - 1, y};
            dsc.decoded = full;
            res = lv_image_decoder_get_area(&dsc, &area, &decoded_area);
            if(res != LV_RESULT_OK) {
                lv_draw_buf_destroy(full);
                lv_image_decoder_close(&dsc);
                return NULL;
            }
        }
        dsc.decoded = full;
    }

    const lv_draw_buf_t * src = dsc.decoded;

    thumbnail_crop_t crop;
    if(!thumbnail_center_crop(orig_w, orig_h, target_w, target_h, &crop)) {
        lv_image_decoder_close(&dsc);
        return NULL;
    }
    int out_w = target_w, out_h = target_h;
    lv_draw_buf_t * buf = lv_draw_buf_create(out_w, out_h, LV_COLOR_FORMAT_RGB565, LV_STRIDE_AUTO);
    if(!buf) {
        lv_image_decoder_close(&dsc);
        return NULL;
    }
    buf->header.flags |= LV_IMAGE_FLAGS_MODIFIABLE;

    uint32_t src_stride = src->header.stride;
    uint32_t dst_stride = buf->header.stride;
    const uint8_t * src_data = src->data;
    uint8_t * dst_data = (uint8_t *)buf->data;

    for(int y = 0; y < out_h; y++) {
        int src_y = crop.y + (int)((int64_t)y * crop.height / out_h);
        for(int x = 0; x < out_w; x++) {
            int src_x = crop.x + (int)((int64_t)x * crop.width / out_w);
            const uint8_t * px = src_data + src_y * src_stride + src_x * bpp_byte;
            uint8_t r, g, b;
            switch(cf) {
                case LV_COLOR_FORMAT_RGB565: {
                    uint16_t p = *(const uint16_t *)px;
                    r = (uint8_t)(((p >> 11) & 0x1F) << 3);
                    g = (uint8_t)(((p >> 5) & 0x3F) << 2);
                    b = (uint8_t)((p & 0x1F) << 3);
                    break;
                }
                case LV_COLOR_FORMAT_RGB888: {
                    r = px[2]; g = px[1]; b = px[0];
                    break;
                }
                default: {
                    r = px[2]; g = px[1]; b = px[0];
                    break;
                }
            }
            uint16_t r5 = (r >> 3) & 0x1F;
            uint16_t g6 = (g >> 2) & 0x3F;
            uint16_t b5 = (b >> 3) & 0x1F;
            ((uint16_t *)dst_data)[y * dst_stride / 2 + x] = (r5 << 11) | (g6 << 5) | b5;
        }
    }

    lv_image_decoder_close(&dsc);
    return buf;
}

static void free_thumb_bufs(void)
{
    for(int i = 0; i < MAX_PHOTOS; i++) {
        if(thumb_bufs[i]) {
            lv_draw_buf_destroy(thumb_bufs[i]);
            thumb_bufs[i] = NULL;
        }
    }
}

static lv_obj_t * create_thumbnail(int idx, int tw, int th)
{
    bool video = bsp_storage_is_video(photo_files[idx]);
    thumb_bufs[idx] = video ? NULL : load_image_scaled(photo_files[idx], tw, th);

    lv_obj_t * thumb;
    if(thumb_bufs[idx]) {
        thumb = lv_canvas_create(grid_cont);
        lv_obj_remove_style_all(thumb);
        lv_canvas_set_buffer(thumb, thumb_bufs[idx]->data, thumb_bufs[idx]->header.w,
                             thumb_bufs[idx]->header.h, LV_COLOR_FORMAT_RGB565);
    } else {
        thumb = lv_obj_create(grid_cont);
        lv_obj_set_style_bg_color(thumb, lv_color_hex(0x333333), 0);
        lv_obj_set_style_bg_opa(thumb, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(thumb, 0, 0);
    }
    lv_obj_set_size(thumb, tw, th);
    if(video) {
        lv_obj_t * label = lv_label_create(thumb);
        lv_label_set_text(label, LV_SYMBOL_PLAY " VIDEO");
        lv_obj_set_style_text_color(label, lv_color_hex(0xffffff), 0);
        lv_obj_center(label);
    }
    lv_obj_set_style_radius(thumb, 4, 0);
    lv_obj_set_style_clip_corner(thumb, true, 0);
    lv_obj_add_flag(thumb, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_add_event_cb(thumb, on_thumbnail_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_set_user_data(thumb, (void *)(intptr_t)idx);
    return thumb;
}

static void on_thumbnail_clicked(lv_event_t * e)
{
    lv_obj_t * obj = lv_event_get_target(e);
    int index = (int)(intptr_t)lv_obj_get_user_data(obj);
    if(index >= 0 && index < photo_count) {
        fs_index = index;
        status_bar_set_visible(false);
        lv_obj_add_flag(grid_cont, LV_OBJ_FLAG_HIDDEN);
        photo_viewer_ui_show(photo_files[index], index, photo_count);
    }
}

static void scan_photos(void)
{
    int count = bsp_storage_list_photos(photo_files, MAX_PHOTOS);
    photo_count = count < 0 ? 0 : count;
}

static void clear_thumbnails(void)
{
    for(int i = 0; i < MAX_PHOTOS; i++) {
        thumbnails[i] = NULL;
    }
}

int gallery_ui_get_photo_count(void)
{
    return photo_count;
}

const char * gallery_ui_get_photo_path(int index)
{
    if(index < 0 || index >= photo_count) return NULL;
    return photo_files[index];
}

static void on_photo_viewer_close(bool deleted, void * user_data)
{
    LV_UNUSED(user_data);
    if(deleted) gallery_ui_refresh();
    status_bar_set_visible(true);
    status_bar_set_title("Gallery");
    status_bar_update();
    lv_obj_remove_flag(grid_cont, LV_OBJ_FLAG_HIDDEN);
    if(photo_count > 0) {
        if(fs_index >= photo_count) fs_index = photo_count - 1;
        set_focused(thumbnails[fs_index]);
    }
}

void gallery_ui_create(int32_t width, int32_t height)
{
    scr_width = width;
    scr_height = height;

    gallery_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(gallery_scr, lv_color_hex(0x1a1a1a), 0);
    lv_obj_set_style_bg_opa(gallery_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(gallery_scr, 0, 0);

    status_bar_create(gallery_scr, width);
    status_bar_set_title("Gallery");

    grid_cont = lv_obj_create(gallery_scr);
    lv_obj_remove_style_all(grid_cont);
    lv_obj_set_size(grid_cont, width, height - STATUS_BAR_H);
    lv_obj_set_pos(grid_cont, 0, STATUS_BAR_H);
    lv_obj_set_style_bg_color(grid_cont, lv_color_hex(0x1a1a1a), 0);
    lv_obj_set_style_pad_all(grid_cont, MARGIN, 0);
    lv_obj_set_flex_flow(grid_cont, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(grid_cont, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_column(grid_cont, COL_PAD, 0);
    lv_obj_set_style_pad_row(grid_cont, ROW_PAD, 0);
    lv_obj_set_scroll_dir(grid_cont, LV_DIR_VER);
    lv_obj_set_scroll_snap_y(grid_cont, LV_SCROLL_SNAP_NONE);

    clear_thumbnails();
    photo_viewer_ui_create(width, height, gallery_scr);
    photo_viewer_ui_set_close_callback(on_photo_viewer_close, NULL);

    lv_obj_add_flag(grid_cont, LV_OBJ_FLAG_HIDDEN);
}

void gallery_ui_destroy(void)
{
    photo_viewer_ui_destroy();
    free_thumb_bufs();
    gallery_scr = NULL;
    grid_cont = NULL;
    empty_label = NULL;
    focused_obj = NULL;
    clear_thumbnails();
    photo_count = 0;
}

void gallery_ui_show(void)
{
    if(!gallery_scr) return;
    prev_scr = lv_scr_act();

    lv_obj_clean(grid_cont);
    clear_thumbnails();
    free_thumb_bufs();
    empty_label = NULL;

    scan_photos();

    int tw = get_thumb_w();
    int th = get_thumb_h();

    for(int i = 0; i < photo_count; i++) {
        thumbnails[i] = create_thumbnail(i, tw, th);
    }

    if(photo_count == 0) {
        empty_label = lv_label_create(grid_cont);
        lv_label_set_text(empty_label, "No photos");
        lv_obj_set_style_text_color(empty_label, lv_color_hex(0x888888), 0);
        lv_obj_set_style_text_font(empty_label, &lv_font_montserrat_20, 0);
        lv_obj_center(empty_label);
    }

    status_bar_create(gallery_scr, scr_width);
    status_bar_set_visible(true);
    status_bar_set_title("Gallery");
    status_bar_update();
    lv_scr_load(gallery_scr);

    lv_obj_clear_flag(grid_cont, LV_OBJ_FLAG_HIDDEN);

    if(photo_count > 0) {
        set_focused(thumbnails[0]);
    }
}

void gallery_ui_hide(void)
{
    photo_viewer_ui_hide();
    if(focused_obj) {
        update_focus_style(focused_obj, false);
        focused_obj = NULL;
    }
    lv_obj_clean(grid_cont);
    empty_label = NULL;
    clear_thumbnails();
    free_thumb_bufs();
    if(prev_scr) {
        lv_scr_load(prev_scr);
        prev_scr = NULL;
    }
}

bool gallery_ui_is_visible(void)
{
    return gallery_scr && lv_scr_act() == gallery_scr;
}

static lv_obj_t * find_nearest_in_grid(nav_dir_t dir)
{
    int focused_idx = -1;
    for(int i = 0; i < photo_count; i++) {
        if(thumbnails[i] == focused_obj) {
            focused_idx = i;
            break;
        }
    }
    if(focused_idx < 0) return NULL;

    int cur_row = focused_idx / COLS;
    int cur_col = focused_idx % COLS;
    int target_idx = -1;

    switch(dir) {
        case NAV_DIR_UP:
            if(cur_row > 0) target_idx = (cur_row - 1) * COLS + cur_col;
            break;
        case NAV_DIR_DOWN:
            target_idx = (cur_row + 1) * COLS + cur_col;
            break;
        case NAV_DIR_LEFT:
            if(cur_col > 0) target_idx = cur_row * COLS + (cur_col - 1);
            break;
        case NAV_DIR_RIGHT:
            if(cur_col < COLS - 1) target_idx = cur_row * COLS + (cur_col + 1);
            break;
    }

    if(target_idx < 0 || target_idx >= photo_count) return NULL;
    return thumbnails[target_idx];
}

void gallery_ui_navigate_up(void)
{
    if(photo_viewer_ui_is_active()) {
        if(photo_viewer_ui_dialog_is_active()) return;
        int new_idx = fs_index - 1;
        if(new_idx < 0) new_idx = photo_count - 1;
        if(new_idx == fs_index) return;
        fs_index = new_idx;
        photo_viewer_ui_show(photo_files[fs_index], fs_index, photo_count);
        return;
    }
    if(!focused_obj) {
        if(photo_count > 0) set_focused(thumbnails[0]);
        return;
    }

    lv_obj_t * next = find_nearest_in_grid(NAV_DIR_UP);
    if(next) set_focused(next);
}

void gallery_ui_navigate_down(void)
{
    if(photo_viewer_ui_is_active()) {
        if(photo_viewer_ui_dialog_is_active()) return;
        int new_idx = fs_index + 1;
        if(new_idx >= photo_count) new_idx = 0;
        if(new_idx == fs_index) return;
        fs_index = new_idx;
        photo_viewer_ui_show(photo_files[fs_index], fs_index, photo_count);
        return;
    }
    if(!focused_obj) {
        if(photo_count > 0) set_focused(thumbnails[0]);
        return;
    }

    lv_obj_t * next = find_nearest_in_grid(NAV_DIR_DOWN);
    if(next) set_focused(next);
}

void gallery_ui_navigate_left(void)
{
    if(photo_viewer_ui_is_active()) {
        photo_viewer_ui_navigate_left();
        return;
    }
    if(!focused_obj) return;
    lv_obj_t * next = find_nearest_in_grid(NAV_DIR_LEFT);
    if(next) set_focused(next);
}

void gallery_ui_navigate_right(void)
{
    if(photo_viewer_ui_is_active()) {
        photo_viewer_ui_navigate_right();
        return;
    }
    if(!focused_obj) return;

    lv_obj_t * next = find_nearest_in_grid(NAV_DIR_RIGHT);
    if(next) set_focused(next);
}

void gallery_ui_activate(void)
{
    if(photo_viewer_ui_is_active()) {
        if(photo_viewer_ui_dialog_is_active()) {
            photo_viewer_ui_activate();
            return;
        }
        photo_viewer_ui_activate();
        return;
    }
    if(!focused_obj) return;
    for(int i = 0; i < photo_count; i++) {
        if(thumbnails[i] == focused_obj) {
            fs_index = i;
            status_bar_set_visible(false);
            lv_obj_add_flag(grid_cont, LV_OBJ_FLAG_HIDDEN);
            photo_viewer_ui_show(photo_files[i], i, photo_count);
            return;
        }
    }
}

void gallery_ui_back(void)
{
    if(photo_viewer_ui_is_active()) {
        photo_viewer_ui_back();
        return;
    }
    gallery_ui_hide();
}

void gallery_ui_refresh(void)
{
    if(!gallery_scr || lv_scr_act() != gallery_scr) return;
    focused_obj = NULL;
    lv_obj_clean(grid_cont);
    clear_thumbnails();
    free_thumb_bufs();
    empty_label = NULL;

    photo_viewer_ui_destroy();
    photo_viewer_ui_create(scr_width, scr_height, gallery_scr);
    photo_viewer_ui_set_close_callback(on_photo_viewer_close, NULL);

    scan_photos();

    int tw = get_thumb_w();
    int th = get_thumb_h();

    for(int i = 0; i < photo_count; i++) {
        thumbnails[i] = create_thumbnail(i, tw, th);
    }

    if(photo_count == 0) {
        empty_label = lv_label_create(grid_cont);
        lv_label_set_text(empty_label, "No photos");
        lv_obj_set_style_text_color(empty_label, lv_color_hex(0x888888), 0);
        lv_obj_set_style_text_font(empty_label, &lv_font_montserrat_20, 0);
        lv_obj_center(empty_label);
    }

    if(photo_count > 0) {
        set_focused(thumbnails[0]);
    }
}
