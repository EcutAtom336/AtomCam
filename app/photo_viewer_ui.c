#include <lvgl.h>
#include "app_font.h"
#include "photo_viewer_ui.h"
#include "bsp_storage.h"
#ifdef ATOMCAM_EMBEDDED
#include "gallery_media.h"
#else
#include "src/draw/lv_image_decoder_private.h"
#endif
#ifndef ATOMCAM_NO_VIDEO
#include "bsp_video_player.h"
#include "video_status_format.h"
#endif

static int32_t scr_w = 320;
static int32_t scr_h = 240;
static lv_obj_t * scr_parent = NULL;

static lv_obj_t * fs_cont = NULL;
static lv_obj_t * fs_img = NULL;
static lv_obj_t * fs_label = NULL;
static lv_obj_t * fs_message = NULL;
#ifdef ATOMCAM_EMBEDDED
static lv_image_dsc_t * photo_image;
static lv_timer_t * media_timer;
static bool media_pending;
static gallery_media_op_t media_op;
static void media_tick(lv_timer_t * timer);
#endif
#ifndef ATOMCAM_EMBEDDED
static lv_draw_buf_t * fs_buf = NULL;
#elif !defined(ATOMCAM_NO_VIDEO)
static lv_image_dsc_t video_image;
#endif

static lv_obj_t * dialog_cont = NULL;
static lv_obj_t * dialog_label = NULL;

static bool active = false;
static int cur_index = 0;
static int total_count = 0;
static char current_filepath[BSP_STORAGE_PHOTO_PATH_SIZE];
static bool was_deleted = false;
static bool is_video = false;
#ifndef ATOMCAM_NO_VIDEO
static bool video_paused = false;
static bsp_video_player * video_player = NULL;
static lv_timer_t * video_timer = NULL;
static lv_obj_t * video_status = NULL;

static void video_stop(void)
{
    if(video_timer) { lv_timer_delete(video_timer); video_timer = NULL; }
#ifdef ATOMCAM_EMBEDDED
    if(video_image.data) {
        lv_image_set_src(fs_img, NULL);
        lv_image_cache_drop(&video_image);
        video_image = (lv_image_dsc_t){0};
    }
#endif
    if(video_player) { bsp_video_player_close(video_player); video_player = NULL; }
    if(video_status) { lv_obj_delete(video_status); video_status = NULL; }
}

static void update_video_status(void)
{
    double duration, position;
    int paused;
    char total[32], current[32], text[100];
    if(!video_status || !video_player || bsp_video_player_get_status(video_player, &duration, &position, &paused) != 0) return;
    video_format_time(total, sizeof(total), duration);
    video_format_time(current, sizeof(current), position);
    if(duration > 0) snprintf(text, sizeof(text), "%s-%s-%d%%-%c", total, current,
                              (int)(position / duration * 100), paused ? 'S' : 'P');
    else snprintf(text, sizeof(text), "%s-%s---%%-%c", total, current, paused ? 'S' : 'P');
    lv_label_set_text(video_status, text);
    lv_obj_align(video_status, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
}

static void video_tick(lv_timer_t * timer)
{
    LV_UNUSED(timer);
    bsp_video_player_frame frame;
    int result = bsp_video_player_poll(video_player, &frame);
    if(result == BSP_VIDEO_PLAYER_FRAME && frame.width == scr_w && frame.height == scr_h) {
#ifdef ATOMCAM_EMBEDDED
        /* Like the viewfinder, keep the displayed PSRAM slot pinned instead
         * of allocating an additional full-screen LVGL draw buffer. */
        bool first = !video_image.data;
        if(!first) lv_image_cache_drop(&video_image);
        video_image = (lv_image_dsc_t){
            .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
                       .w = frame.width, .h = frame.height, .stride = frame.stride},
            .data = (const uint8_t *)frame.rgb565, .data_size = frame.stride * frame.height,
        };
        if(first) {
            lv_image_set_src(fs_img, &video_image);
            lv_obj_center(fs_img);
        }
#else
        for(int y = 0; y < frame.height; y++) {
            uint16_t * dst = (uint16_t *)((uint8_t *)fs_buf->data + y * fs_buf->header.stride);
            const uint8_t * src = frame.rgb24 + y * frame.stride;
            for(int x = 0; x < frame.width; x++, src += 3)
                dst[x] = (uint16_t)(((src[0] >> 3) << 11) | ((src[1] >> 2) << 5) | (src[2] >> 3));
        }
        lv_image_cache_drop(fs_buf);
#endif
        lv_obj_invalidate(fs_img);
    } else if(result == BSP_VIDEO_PLAYER_ERROR || result == BSP_VIDEO_PLAYER_EOF) {
        if(result == BSP_VIDEO_PLAYER_ERROR && video_status) lv_label_set_text(video_status, "视频播放失败");
        if(result == BSP_VIDEO_PLAYER_ERROR && video_timer) { lv_timer_delete(video_timer); video_timer = NULL; }
    }
    if(result != BSP_VIDEO_PLAYER_ERROR) update_video_status();
}
#endif

static photo_viewer_ui_close_cb_t close_cb = NULL;
static void * close_cb_user_data = NULL;

static void dialog_close(void);
static void show_delete_dialog(void);
static void on_fullscreen_clicked(lv_event_t * e);

#ifndef ATOMCAM_EMBEDDED
static lv_draw_buf_t * load_image_scaled(const char * filepath, int target_w, int target_h)
{
    lv_image_decoder_dsc_t dsc;
    lv_image_decoder_args_t args = { .stride_align = true };
    lv_result_t res = lv_image_decoder_open(&dsc, filepath, &args);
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

    int out_w = orig_w, out_h = orig_h;
    if(target_w > 0 && target_h > 0 && orig_w > 0 && orig_h > 0) {
        if((int64_t)target_w * orig_h <= (int64_t)target_h * orig_w) {
            out_w = target_w;
            out_h = (int)((int64_t)orig_h * target_w / orig_w);
        } else {
            out_h = target_h;
            out_w = (int)((int64_t)orig_w * target_h / orig_h);
        }
        if(out_w < 1) out_w = 1;
        if(out_h < 1) out_h = 1;
    }

    lv_draw_buf_t * buf = lv_draw_buf_create(out_w, out_h, LV_COLOR_FORMAT_RGB565, LV_STRIDE_AUTO);
    if(!buf) {
        lv_image_decoder_close(&dsc);
        return NULL;
    }
    buf->header.flags |= LV_IMAGE_FLAGS_MODIFIABLE;

    uint32_t src_stride = src->header.stride;
    uint32_t dst_stride = buf->header.stride;
    uint8_t * src_data = (uint8_t *)src->data;
    uint8_t * dst_data = (uint8_t *)buf->data;

    for(int y = 0; y < out_h; y++) {
        int src_y = (y * orig_h) / out_h;
        for(int x = 0; x < out_w; x++) {
            int src_x = (x * orig_w) / out_w;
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

static void clear_media(void)
{
#ifdef ATOMCAM_EMBEDDED
    if(media_timer) lv_timer_pause(media_timer);
    if(media_pending) gallery_media_cancel(media_op);
    media_pending = false;
#endif
#ifndef ATOMCAM_NO_VIDEO
    video_stop();
#endif
    if(fs_img) { lv_obj_delete(fs_img); fs_img = NULL; }
    if(fs_label) { lv_obj_delete(fs_label); fs_label = NULL; }
    if(fs_message) { lv_obj_delete(fs_message); fs_message = NULL; }
#ifdef ATOMCAM_EMBEDDED
    gallery_media_free_image(photo_image);
    photo_image = NULL;
#endif
#ifndef ATOMCAM_EMBEDDED
    if(fs_buf) {
        lv_image_cache_drop(fs_buf);
        lv_draw_buf_destroy(fs_buf);
        fs_buf = NULL;
    }
#endif
}

static void show_image(const void * image)
{
    fs_img = lv_image_create(fs_cont);
    lv_image_set_src(fs_img, image);
    lv_obj_center(fs_img);
}

static void show_message(const char * text)
{
    if(!fs_message) fs_message = lv_label_create(fs_cont);
    lv_label_set_text(fs_message, text);
    lv_obj_set_style_text_color(fs_message, lv_color_hex(0xffffff), 0);
    lv_obj_center(fs_message);
}

#ifdef ATOMCAM_EMBEDDED
static void queue_media(gallery_media_op_t op)
{
    if(media_pending) gallery_media_cancel(media_op);
    media_pending = false;
    media_op = op;
    lv_timer_resume(media_timer);
    lv_timer_ready(media_timer);
}

static void media_tick(lv_timer_t * timer)
{
    gallery_media_result_t result;
    if(!media_pending) {
        int state = gallery_media_start(media_op, current_filepath, scr_w, scr_h);
        if(state == 0) return;
        if(state > 0) { media_pending = true; return; }
        result = (gallery_media_result_t){-1, NULL};
    } else if(!gallery_media_poll(media_op, &result)) return;

    lv_timer_pause(timer);
    media_pending = false;
    if(media_op == GALLERY_MEDIA_DELETE) {
        if(result.status != 0) {
            lv_label_set_text(dialog_label, "删除失败\n确定键重试    快门取消");
            return;
        }
        was_deleted = true;
        photo_viewer_ui_hide();
    } else if(result.data) {
        photo_image = result.data;
        if(fs_message) { lv_obj_delete(fs_message); fs_message = NULL; }
        show_image(photo_image);
        if(fs_label) lv_obj_move_foreground(fs_label);
    } else {
        show_message("无法打开照片");
    }
}
#endif

static void show_index(void)
{
    char buf[32];
    lv_snprintf(buf, sizeof(buf), "%d/%d", cur_index + 1, total_count);
    fs_label = lv_label_create(fs_cont);
    lv_label_set_text(fs_label, buf);
    lv_obj_align(fs_label, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_set_style_text_color(fs_label, lv_color_hex(0xffffff), 0);
#if LV_FONT_MONTSERRAT_16
    lv_obj_set_style_text_font(fs_label, APP_FONT_BODY, 0);
#endif
    lv_obj_set_style_bg_color(fs_label, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(fs_label, LV_OPA_60, 0);
    lv_obj_set_style_pad_all(fs_label, 4, 0);
    lv_obj_set_style_radius(fs_label, 4, 0);
}

void photo_viewer_ui_create(int32_t width, int32_t height, lv_obj_t * parent)
{
    scr_w = width;
    scr_h = height;
    scr_parent = parent;

    fs_cont = lv_obj_create(scr_parent);
    lv_obj_remove_style_all(fs_cont);
    lv_obj_set_size(fs_cont, scr_w, scr_h);
    lv_obj_set_pos(fs_cont, 0, 0);
    lv_obj_set_style_bg_color(fs_cont, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(fs_cont, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(fs_cont, on_fullscreen_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_add_flag(fs_cont, LV_OBJ_FLAG_HIDDEN);
#ifdef ATOMCAM_EMBEDDED
    media_timer = lv_timer_create(media_tick, 25, NULL);
    if(media_timer) lv_timer_pause(media_timer);
#endif
}

void photo_viewer_ui_destroy(void)
{
    clear_media();
#ifdef ATOMCAM_EMBEDDED
    if(media_timer) { lv_timer_delete(media_timer); media_timer = NULL; }
#endif
    if(dialog_cont) dialog_close();
    if(fs_cont) { lv_obj_delete(fs_cont); fs_cont = NULL; }
    active = false;
    close_cb = NULL;
    close_cb_user_data = NULL;
}

bool photo_viewer_ui_is_active(void)
{
    return active;
}

bool photo_viewer_ui_dialog_is_active(void)
{
    return dialog_cont != NULL;
}

void photo_viewer_ui_set_close_callback(photo_viewer_ui_close_cb_t cb, void * user_data)
{
    close_cb = cb;
    close_cb_user_data = user_data;
}

void photo_viewer_ui_show(const char * filepath, int index, int total)
{
    if(!fs_cont || !filepath || dialog_cont) return;
    clear_media();
    cur_index = index;
    total_count = total;
    was_deleted = false;
    is_video = bsp_storage_is_video(filepath);
    lv_snprintf(current_filepath, sizeof(current_filepath), "%s", filepath);
    active = true;
    if(!is_video) {
#ifdef ATOMCAM_EMBEDDED
        if(media_timer) {
            show_message("正在加载照片...");
            queue_media(GALLERY_MEDIA_PHOTO);
        } else show_message("无法打开照片");
#else
        fs_buf = load_image_scaled(filepath, scr_w, scr_h);
        if(fs_buf) show_image(fs_buf);
        else show_message("无法打开照片");
#endif
    } else {
#ifdef ATOMCAM_NO_VIDEO
        show_message("无法播放视频");
#else
        video_paused = true;
        int w = scr_w;
        int h = scr_h;
#ifdef ATOMCAM_EMBEDDED
        fs_img = lv_image_create(fs_cont);
        video_player = bsp_video_player_open(filepath, w, h, 1);
#else
        fs_buf = lv_draw_buf_create(w, h, LV_COLOR_FORMAT_RGB565, LV_STRIDE_AUTO);
        if(fs_buf) {
            memset(fs_buf->data, 0, fs_buf->data_size);
            show_image(fs_buf);
            video_player = bsp_video_player_open(filepath, w, h, 1);
        }
#endif
        video_status = lv_label_create(fs_cont);
        lv_label_set_text(video_status, video_player ? "--:-----:-----%%-S" : "视频播放失败");
        lv_obj_set_style_text_color(video_status, lv_color_hex(0xffffff), 0);
        lv_obj_set_style_bg_color(video_status, lv_color_hex(0x000000), 0);
        lv_obj_set_style_bg_opa(video_status, LV_OPA_60, 0);
        lv_obj_align(video_status, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
        if(video_player) { update_video_status(); video_timer = lv_timer_create(video_tick, 30, NULL); }
#endif
    }
    show_index();
    lv_obj_remove_flag(fs_cont, LV_OBJ_FLAG_HIDDEN);
}

void photo_viewer_ui_hide(void)
{
    if(!active) return;
    bool deleted = was_deleted;
    clear_media();
    if(dialog_cont) dialog_close();
    active = false;
    was_deleted = false;
    lv_obj_add_flag(fs_cont, LV_OBJ_FLAG_HIDDEN);
    if(close_cb) close_cb(deleted, close_cb_user_data);
}

void photo_viewer_ui_activate(void)
{
    if(!active) return;
    if(dialog_cont) {
#ifdef ATOMCAM_EMBEDDED
        if(!media_timer) {
            lv_label_set_text(dialog_label, "无法删除");
            return;
        }
        if(media_op == GALLERY_MEDIA_DELETE && !lv_timer_get_paused(media_timer)) return;
        lv_label_set_text(dialog_label, "正在删除...");
        queue_media(GALLERY_MEDIA_DELETE);
#else
        if(bsp_storage_delete_photo(current_filepath) != 0) {
            lv_label_set_text(dialog_label, "删除失败\n确定键重试    快门取消");
            return;
        }
        was_deleted = true;
        photo_viewer_ui_hide();
#endif
        return;
    }
    if(is_video) {
#ifndef ATOMCAM_NO_VIDEO
        int paused;
        if(video_player && bsp_video_player_get_status(video_player, NULL, NULL, &paused) == 0) video_paused = paused != 0;
        if(video_player && bsp_video_player_pause(video_player, !video_paused) == 0) {
            video_paused = !video_paused;
            update_video_status();
        }
#endif
        return;
    }
#ifdef ATOMCAM_EMBEDDED
    if(media_timer && !lv_timer_get_paused(media_timer)) return;
#endif
    show_delete_dialog();
}

void photo_viewer_ui_back(void)
{
    if(dialog_cont) {
#ifdef ATOMCAM_EMBEDDED
        if(media_timer && media_op == GALLERY_MEDIA_DELETE && !lv_timer_get_paused(media_timer)) return;
#endif
        dialog_close();
    } else if(active) {
        was_deleted = false;
        photo_viewer_ui_hide();
    }
}

static void on_fullscreen_clicked(lv_event_t * e)
{
    LV_UNUSED(e);
    if(dialog_cont) return;
    was_deleted = false;
    photo_viewer_ui_hide();
}

static void dialog_close(void)
{
    if(!dialog_cont) return;
    dialog_label = NULL;
    lv_obj_t * dc = dialog_cont;
    dialog_cont = NULL;
    lv_obj_delete(dc);
}

static void show_delete_dialog(void)
{
    if(dialog_cont) return;

    dialog_cont = lv_obj_create(scr_parent);
    lv_obj_remove_style_all(dialog_cont);
    lv_obj_set_size(dialog_cont, scr_w, scr_h);
    lv_obj_set_pos(dialog_cont, 0, 0);
    lv_obj_set_style_bg_color(dialog_cont, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(dialog_cont, LV_OPA_50, 0);
    lv_obj_set_style_pad_all(dialog_cont, 0, 0);

    lv_obj_t * box = lv_obj_create(dialog_cont);
    lv_obj_set_size(box, scr_w - 80, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(box, 24, 0);
    lv_obj_set_style_radius(box, 12, 0);
    lv_obj_set_style_border_width(box, 0, 0);
    lv_obj_set_style_bg_color(box, lv_color_hex(0x2a2a2a), 0);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_center(box);

    lv_obj_t * title = lv_label_create(box);
    lv_label_set_text(title, "删除照片？");
#if LV_FONT_MONTSERRAT_18
    lv_obj_set_style_text_font(title, APP_FONT_TITLE, 0);
#endif
    lv_obj_set_style_text_color(title, lv_color_hex(0xffffff), 0);

    dialog_label = lv_label_create(box);
    lv_label_set_text(dialog_label, "确定删除这张照片吗？");
    lv_obj_set_style_text_color(dialog_label, lv_color_hex(0xcccccc), 0);
    lv_obj_set_style_text_align(dialog_label, LV_TEXT_ALIGN_CENTER, 0);

    lv_obj_t * hint = lv_label_create(box);
    lv_label_set_text(hint, "确定键删除    快门取消");
    lv_obj_set_style_text_color(hint, lv_color_hex(0x888888), 0);
#if LV_FONT_MONTSERRAT_12
    lv_obj_set_style_text_font(hint, APP_FONT_CAPTION, 0);
#endif
    lv_obj_set_style_pad_top(hint, 12, 0);
}

void photo_viewer_ui_navigate_left(void)
{
#ifndef ATOMCAM_NO_VIDEO
    if(is_video && video_player && !dialog_cont && bsp_video_player_seek(video_player, -10) == 0 && !video_timer)
        video_timer = lv_timer_create(video_tick, 30, NULL);
#endif
}

void photo_viewer_ui_navigate_right(void)
{
#ifndef ATOMCAM_NO_VIDEO
    if(is_video && video_player && !dialog_cont && bsp_video_player_seek(video_player, 10) == 0 && !video_timer)
        video_timer = lv_timer_create(video_tick, 30, NULL);
#endif
}
