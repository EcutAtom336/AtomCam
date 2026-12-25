#include <lvgl.h>
#include "gallery_ui.h"
#include "photo_viewer_ui.h"
#include "nav_util.h"
#include "status_bar.h"
#include "bsp_storage.h"
#ifdef ATOMCAM_EMBEDDED
#include "gallery_media.h"
#else
#include "src/draw/lv_image_decoder_private.h"
#include "thumbnail_geometry.h"
#endif

#define COLS 4
#define MARGIN 8
#define COL_PAD 6
#define ROW_PAD 6
#ifdef ATOMCAM_EMBEDDED
#define PAGE_SIZE (COLS * 2)
#else
#define PAGE_SIZE BSP_STORAGE_MAX_PHOTOS
#endif

static int32_t scr_width = 320;
static int32_t scr_height = 240;
static lv_obj_t * gallery_scr;
static lv_obj_t * grid_cont;
static lv_obj_t * prev_scr;
static lv_obj_t * thumbnails[PAGE_SIZE];
static int page_first;
static int photo_count;
static int focused_index = -1;
static int fs_index;
#ifdef ATOMCAM_EMBEDDED
static lv_image_dsc_t * thumb_bufs[PAGE_SIZE];
static gallery_media_path_t * photo_files;
static lv_timer_t * media_timer;
static bool scanning;
static bool media_pending;
static int next_thumb;
static int scan_focus;
static void media_tick(lv_timer_t * timer);
#else
static lv_draw_buf_t * thumb_bufs[PAGE_SIZE];
static char photo_files[BSP_STORAGE_MAX_PHOTOS][BSP_STORAGE_PHOTO_PATH_SIZE];
#endif

static void on_thumbnail_clicked(lv_event_t * e);

static int get_thumb_w(void)
{
    int width = (scr_width - MARGIN * 2 - COL_PAD * (COLS - 1)) / COLS;
#ifdef ATOMCAM_EMBEDDED
    if(width > 80) width = 80;
#endif
    return width < 2 ? 2 : width;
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

#ifndef ATOMCAM_EMBEDDED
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

#endif

static void show_grid_message(const char * text)
{
    lv_obj_t * label = lv_label_create(grid_cont);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_color(label, lv_color_hex(0x888888), 0);
#if LV_FONT_MONTSERRAT_20
    lv_obj_set_style_text_font(label, &lv_font_montserrat_20, 0);
#endif
    lv_obj_center(label);
}

static void update_title(void)
{
#ifdef ATOMCAM_EMBEDDED
    if(photo_count > PAGE_SIZE) {
        char title[32];
        lv_snprintf(title, sizeof(title), "Gallery %d/%d", page_first / PAGE_SIZE + 1,
                    (photo_count + PAGE_SIZE - 1) / PAGE_SIZE);
        status_bar_set_title(title);
        return;
    }
#endif
    status_bar_set_title("Gallery");
}

static void clear_page(void)
{
#ifdef ATOMCAM_EMBEDDED
    gallery_media_cancel(GALLERY_MEDIA_THUMBNAIL);
    if(!scanning) media_pending = false;
    next_thumb = 0;
#endif
    focused_index = -1;
    lv_obj_clean(grid_cont);
    lv_obj_scroll_to_y(grid_cont, 0, LV_ANIM_OFF);
    for(int i = 0; i < PAGE_SIZE; i++) {
        thumbnails[i] = NULL;
#ifdef ATOMCAM_EMBEDDED
        gallery_media_free_image(thumb_bufs[i]);
#else
        if(thumb_bufs[i]) {
            lv_image_cache_drop(thumb_bufs[i]);
            lv_draw_buf_destroy(thumb_bufs[i]);
        }
#endif
        thumb_bufs[i] = NULL;
    }
}

static void create_thumbnail(int slot, int tw, int th)
{
    int index = page_first + slot;
    bool video = bsp_storage_is_video(photo_files[index]);
    lv_obj_t * thumb;
#ifndef ATOMCAM_EMBEDDED
    thumb_bufs[slot] = video ? NULL : load_image_scaled(photo_files[index], tw, th);
    if(thumb_bufs[slot]) {
        thumb = lv_image_create(grid_cont);
        lv_obj_remove_style_all(thumb);
        lv_image_set_src(thumb, thumb_bufs[slot]);
    } else
#endif
    {
        thumb = lv_obj_create(grid_cont);
        lv_obj_set_style_bg_color(thumb, lv_color_hex(0x333333), 0);
        lv_obj_set_style_bg_opa(thumb, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(thumb, 0, 0);
        lv_obj_set_style_pad_all(thumb, 0, 0);
        const char * label_text = video ? LV_SYMBOL_PLAY " VIDEO" : NULL;
#ifdef ATOMCAM_EMBEDDED
        if(!label_text) label_text = "Photo";
#endif
        if(label_text) {
            lv_obj_t * label = lv_label_create(thumb);
            lv_label_set_text(label, label_text);
            lv_obj_set_style_text_color(label, lv_color_hex(0xffffff), 0);
            lv_obj_center(label);
        }
    }
    lv_obj_set_size(thumb, tw, th);
    lv_obj_set_style_radius(thumb, 4, 0);
    lv_obj_set_style_clip_corner(thumb, true, 0);
    lv_obj_remove_flag(thumb, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(thumb, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(thumb, on_thumbnail_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_set_user_data(thumb, (void *)(intptr_t)index);
    thumbnails[slot] = thumb;
}

static void build_page(int first)
{
    clear_page();
    page_first = first;
    int tw = get_thumb_w();
    for(int i = 0; i < PAGE_SIZE && first + i < photo_count; i++)
        create_thumbnail(i, tw, tw * 3 / 4);
    update_title();
#ifdef ATOMCAM_EMBEDDED
    if(media_timer) lv_timer_resume(media_timer);
#endif
}

static void focus_photo(int index)
{
    if(index < 0 || index >= photo_count || index == focused_index) return;
    if(index < page_first || index >= page_first + PAGE_SIZE) build_page(index / PAGE_SIZE * PAGE_SIZE);
    if(focused_index >= 0) update_focus_style(thumbnails[focused_index - page_first], false);
    focused_index = index;
    lv_obj_t * thumb = thumbnails[index - page_first];
    update_focus_style(thumb, true);
    lv_obj_scroll_to_view(thumb, LV_ANIM_ON);
}

static void open_photo(int index)
{
    fs_index = index;
#ifdef ATOMCAM_EMBEDDED
    gallery_media_cancel(GALLERY_MEDIA_THUMBNAIL);
    media_pending = false;
    if(media_timer) lv_timer_pause(media_timer);
#endif
    status_bar_set_visible(false);
    lv_obj_add_flag(grid_cont, LV_OBJ_FLAG_HIDDEN);
    photo_viewer_ui_show(photo_files[index], index, photo_count);
}

static void on_thumbnail_clicked(lv_event_t * e)
{
    int index = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_target_obj(e));
    if(index >= 0 && index < photo_count) open_photo(index);
}

static void reset_gallery(void)
{
#ifdef ATOMCAM_EMBEDDED
    if(media_timer) lv_timer_pause(media_timer);
    gallery_media_cancel(GALLERY_MEDIA_LIST);
    scanning = false;
    gallery_media_free_paths(photo_files);
    photo_files = NULL;
#endif
    clear_page();
    page_first = 0;
    photo_count = 0;
}

static void finish_scan(int count, int index)
{
    photo_count = count < 0 ? 0 : count;
    update_title();
    if(photo_count > 0) {
        if(index >= photo_count) index = photo_count - 1;
        build_page(index / PAGE_SIZE * PAGE_SIZE);
        focus_photo(index);
    } else {
        lv_obj_clean(grid_cont);
#ifdef ATOMCAM_EMBEDDED
        show_grid_message(count < 0 ? "Cannot read storage" : "No photos");
#else
        show_grid_message("No photos");
#endif
    }
}

static void scan_photos(int index)
{
    reset_gallery();
#ifdef ATOMCAM_EMBEDDED
    if(!media_timer) {
        finish_scan(-1, index);
        return;
    }
    scanning = true;
    scan_focus = index;
    show_grid_message("Loading gallery...");
    lv_timer_resume(media_timer);
    lv_timer_ready(media_timer);
#else
    finish_scan(bsp_storage_list_photos(photo_files, BSP_STORAGE_MAX_PHOTOS), index);
#endif
}

#ifdef ATOMCAM_EMBEDDED
static void media_tick(lv_timer_t * timer)
{
    gallery_media_result_t result;
    if(scanning) {
        if(!media_pending) {
            int state = gallery_media_start(GALLERY_MEDIA_LIST, NULL, 0, 0);
            if(state == 0) return;
            if(state < 0) result = (gallery_media_result_t){-1, NULL};
            else { media_pending = true; return; }
        } else if(!gallery_media_poll(GALLERY_MEDIA_LIST, &result)) return;
        scanning = false;
        media_pending = false;
        photo_files = result.data;
        if(result.status <= 0) lv_timer_pause(timer);
        finish_scan(result.status, scan_focus);
        return;
    }

    if(media_pending) {
        if(!gallery_media_poll(GALLERY_MEDIA_THUMBNAIL, &result)) return;
        media_pending = false;
        if(result.data) {
            thumb_bufs[next_thumb] = result.data;
            lv_obj_t * thumb = thumbnails[next_thumb];
            lv_obj_clean(thumb);
            lv_obj_t * img = lv_image_create(thumb);
            lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
            lv_image_set_src(img, result.data);
            lv_obj_center(img);
        }
        next_thumb++;
    }
    while(next_thumb < PAGE_SIZE && page_first + next_thumb < photo_count) {
        const char * path = photo_files[page_first + next_thumb];
        if(!bsp_storage_is_video(path)) {
            int tw = get_thumb_w();
            int state = gallery_media_start(GALLERY_MEDIA_THUMBNAIL, path, tw, tw * 3 / 4);
            if(state >= 0) { media_pending = state > 0; return; }
        }
        next_thumb++;
    }
    lv_timer_pause(timer);
}
#endif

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
    status_bar_set_visible(true);
    status_bar_update();
    lv_obj_remove_flag(grid_cont, LV_OBJ_FLAG_HIDDEN);
    if(deleted) scan_photos(fs_index);
    else if(photo_count > 0) focus_photo(fs_index);
    update_title();
#ifdef ATOMCAM_EMBEDDED
    if(media_timer && (scanning || photo_count > 0)) lv_timer_resume(media_timer);
#endif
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
    lv_obj_add_flag(grid_cont, LV_OBJ_FLAG_HIDDEN);

#ifdef ATOMCAM_EMBEDDED
    media_timer = lv_timer_create(media_tick, 30, NULL);
    if(media_timer) lv_timer_pause(media_timer);
#endif
    photo_viewer_ui_create(width, height, gallery_scr);
    photo_viewer_ui_set_close_callback(on_photo_viewer_close, NULL);
}

void gallery_ui_destroy(void)
{
    if(!gallery_scr) return;
    photo_viewer_ui_destroy();
    reset_gallery();
#ifdef ATOMCAM_EMBEDDED
    if(media_timer) { lv_timer_delete(media_timer); media_timer = NULL; }
#endif
    if(prev_scr && lv_screen_active() == gallery_scr && lv_obj_is_valid(prev_scr)) lv_screen_load(prev_scr);
    lv_obj_delete(gallery_scr);
    gallery_scr = grid_cont = prev_scr = NULL;
}

void gallery_ui_show(void)
{
    if(!gallery_scr || gallery_ui_is_visible()) return;
    prev_scr = lv_screen_active();
    status_bar_create(gallery_scr, scr_width);
    status_bar_set_visible(true);
    status_bar_update();
    lv_screen_load(gallery_scr);
    lv_obj_remove_flag(grid_cont, LV_OBJ_FLAG_HIDDEN);
    fs_index = 0;
    scan_photos(0);
}

void gallery_ui_hide(void)
{
    if(!gallery_ui_is_visible()) return;
    if(photo_viewer_ui_is_active()) photo_viewer_ui_hide();
    reset_gallery();
    if(prev_scr) {
        lv_screen_load(prev_scr);
        prev_scr = NULL;
    }
}

bool gallery_ui_is_visible(void)
{
    return gallery_scr && lv_screen_active() == gallery_scr;
}

static void navigate_gallery(nav_dir_t dir)
{
    if(focused_index < 0) {
        if(dir == NAV_DIR_UP || dir == NAV_DIR_DOWN) focus_photo(0);
        return;
    }
    int col = focused_index % COLS;
    switch(dir) {
        case NAV_DIR_UP: focus_photo(focused_index - COLS); break;
        case NAV_DIR_DOWN: {
            int next_row = focused_index - col + COLS;
#ifdef ATOMCAM_EMBEDDED
            /* Reach a partially filled final row even from a missing column. */
            if(next_row < photo_count && next_row + col >= photo_count) col = photo_count - next_row - 1;
#endif
            focus_photo(next_row + col);
            break;
        }
        case NAV_DIR_LEFT: if(col > 0) focus_photo(focused_index - 1); break;
        case NAV_DIR_RIGHT: if(col < COLS - 1) focus_photo(focused_index + 1); break;
    }
}

static void navigate_viewer(int delta)
{
    if(photo_viewer_ui_dialog_is_active() || photo_count <= 1) return;
    fs_index = (fs_index + delta + photo_count) % photo_count;
    photo_viewer_ui_show(photo_files[fs_index], fs_index, photo_count);
}

void gallery_ui_navigate_up(void)
{
    if(photo_viewer_ui_is_active()) navigate_viewer(-1);
    else navigate_gallery(NAV_DIR_UP);
}

void gallery_ui_navigate_down(void)
{
    if(photo_viewer_ui_is_active()) navigate_viewer(1);
    else navigate_gallery(NAV_DIR_DOWN);
}

void gallery_ui_navigate_left(void)
{
    if(photo_viewer_ui_is_active()) photo_viewer_ui_navigate_left();
    else navigate_gallery(NAV_DIR_LEFT);
}

void gallery_ui_navigate_right(void)
{
    if(photo_viewer_ui_is_active()) photo_viewer_ui_navigate_right();
    else navigate_gallery(NAV_DIR_RIGHT);
}

void gallery_ui_activate(void)
{
    if(photo_viewer_ui_is_active()) photo_viewer_ui_activate();
    else if(focused_index >= 0) open_photo(focused_index);
}

void gallery_ui_back(void)
{
    if(photo_viewer_ui_is_active()) photo_viewer_ui_back();
    else gallery_ui_hide();
}

void gallery_ui_refresh(void)
{
    if(!gallery_ui_is_visible() || photo_viewer_ui_is_active()) return;
    scan_photos(0);
}
