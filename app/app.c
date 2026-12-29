#include "app.h"
#include "app_font.h"
#include "main_ui.h"
#include "status_bar.h"

#ifndef ATOMCAM_LCD_ONLY
#include <string.h>
#include <stdio.h>
#include "src/misc/cache/instance/lv_image_cache.h"
#ifdef ATOMCAM_EMBEDDED
#include "photo_job.h"
#endif
#include "bsp_camera.h"
#include "bsp_input.h"
#include "bsp_photo.h"
#ifndef ATOMCAM_NO_VIDEO
#include "bsp_video.h"
#endif
#include "bsp_system.h"
#include "app_config.h"
#include "camera_ui.h"
#include "settings_ui.h"
#include "gallery_ui.h"
#include "file_browser_ui.h"
#ifndef ATOMCAM_NO_PLAYER
#include "player_ui.h"
#include "bsp_audio.h"
#endif
#ifndef ATOMCAM_EMBEDDED
#include "text_input_ui.h"
#include "wifi_simulator.h"
#endif

static lv_timer_t * camera_timer = NULL;
static focus_controls_t focus;

static void apply_focus(void)
{
#ifdef ATOMCAM_EMBEDDED
    atomcam_camera_set_preview(focus_request(focus.view));
#endif
    camera_ui_set_focus(focus.view);
}
#ifdef ATOMCAM_EMBEDDED
static bsp_camera_frame_t preview_frame;
static lv_image_dsc_t preview_image;
#else
static lv_draw_buf_t * camera_draw_buf = NULL;
#endif
static bool settings_visible = false;
static bool gallery_visible = false;
static bool file_browser_visible = false;
static bool file_browser_shutter_pending = false;
static bool camera_active = false;
#ifdef ATOMCAM_EMBEDDED
#define CAMERA_FRAME_TIMEOUT_MS 1500u
static bool photo_requested, photo_saving, preview_waiting;
static uint32_t photo_requested_at, preview_started_at, photo_started_at;
static bool photo_slow;
#endif
#ifndef ATOMCAM_NO_VIDEO
static bool camera_video_mode = false;
static bool recording_session = false;
static bool recording_finishing;
static uint32_t recording_started_at;
#endif
static int32_t preview_width, preview_height;
#ifndef ATOMCAM_EMBEDDED
static lv_timer_t * text_enter_timer;
static bool text_enter_down, text_enter_consumed;
static uint32_t text_enter_started;
#define TEXT_ENTER_LONG_MS 1000

static void text_enter_long_cb(lv_timer_t * timer)
{
    LV_UNUSED(timer);
    lv_timer_pause(text_enter_timer);
    if(text_enter_down && text_input_ui_is_visible()) {
        text_enter_consumed = true;
        text_input_ui_finish(true);
    }
}
#endif

#ifndef ATOMCAM_NO_PLAYER
static bool player_visible, player_list_visible, player_playing;
#ifdef ATOMCAM_EMBEDDED
__attribute__((section(".psram.bss")))
#endif
static char player_paths[BSP_AUDIO_MAX_TRACKS][BSP_AUDIO_PATH_SIZE];
static size_t player_count, player_index, player_selection;
static lv_timer_t * player_timer;
static bool player_direction_down, player_direction_long;
static bsp_key_t player_direction_key;
static uint32_t player_direction_started;
#define PLAYER_LONG_PRESS_MS 1000

static void player_refresh(void)
{
    const char * name = player_count ? strrchr(player_paths[player_index], '/') : NULL;
    player_ui_set_track(player_count ? (name ? name + 1 : player_paths[player_index]) : "暂无音频文件",
                        app_config.volume, player_playing);
    double position = 0, duration = 0;
    (void)bsp_audio_get_progress(&position, &duration);
    player_ui_set_progress(position, duration);
}

static void player_start(void)
{
    bsp_audio_stop();
    player_playing = player_count && bsp_audio_play(player_paths[player_index], app_config.volume) == 0;
    player_refresh();
}

static void player_change_track(int direction)
{
    if(!player_count) return;
    player_index = direction < 0 ? (player_index + player_count - 1) % player_count :
                   (player_index + 1) % player_count;
    player_start();
}

static void player_open_list(void)
{
    const char * names[BSP_AUDIO_MAX_TRACKS];
    player_selection = player_index;
    for(size_t i = 0; i < player_count; i++) {
        const char * name = strrchr(player_paths[i], '/');
        names[i] = name ? name + 1 : player_paths[i];
    }
    player_direction_down = false;
    player_list_visible = true;
    player_ui_show_list(names, player_count, player_selection);
}

static void player_exit(void)
{
    player_direction_down = false;
    bsp_audio_stop();
    player_playing = false;
    if(player_count) {
        snprintf(app_config.player_track, sizeof(app_config.player_track), "%s", player_paths[player_index]);
        app_config_save();
    }
    player_visible = player_list_visible = false;
    main_ui_show();
}

static void player_direction_long_action(bsp_key_t key)
{
    if(key == BSP_KEY_UP || key == BSP_KEY_DOWN) player_open_list();
    else player_change_track(key == BSP_KEY_LEFT ? -1 : 1);
}

static void player_timer_cb(lv_timer_t * timer)
{
    LV_UNUSED(timer);
    if(!player_visible) return;
    if(player_direction_down && !player_direction_long &&
       lv_tick_elaps(player_direction_started) >= PLAYER_LONG_PRESS_MS) {
        player_direction_long = true;
        player_direction_long_action(player_direction_key);
    }
    if(player_playing && !bsp_audio_is_playing()) player_playing = false;
    player_refresh();
}

static void player_open(void)
{
    int count = bsp_audio_list(player_paths, BSP_AUDIO_MAX_TRACKS);
    player_count = count > 0 ? (size_t)count : 0;
    player_index = 0;
    for(size_t i = 0; i < player_count; i++)
        if(strcmp(player_paths[i], app_config.player_track) == 0) { player_index = i; break; }
    if(app_config.volume < 0) app_config.volume = 0;
    if(app_config.volume > 100) app_config.volume = 100;
    player_visible = true;
    player_list_visible = player_direction_down = false;
    player_ui_show();
    player_start();
}
#endif

#define SHUTTER_LONG_PRESS_MS 1000
static lv_timer_t * shutter_timer = NULL;
static bool shutter_down = false;
static bool camera_shutter_pending = false;
#ifdef ATOMCAM_EMBEDDED
static bool home_shutter_pending;
#endif
static uint32_t shutter_pressed_at;

static void release_preview(void)
{
#ifdef ATOMCAM_EMBEDDED
    if(!preview_frame.data) return;
    lv_image_set_src(camera_ui_get_viewfinder(), NULL);
    lv_image_cache_drop(&preview_image);
    bsp_camera_free(&preview_frame);
    preview_image = (lv_image_dsc_t){0};
#else
    if(!camera_draw_buf) return;
    lv_image_set_src(camera_ui_get_viewfinder(), NULL);
    lv_image_cache_drop(camera_draw_buf);
    lv_draw_buf_destroy(camera_draw_buf);
    camera_draw_buf = NULL;
#endif
}

static void camera_return_home(void)
{
#ifdef ATOMCAM_EMBEDDED
    photo_requested = false;
#endif
    bsp_camera_stop();
    camera_active = false;
    release_preview();
    camera_ui_clear_focus();
    main_ui_update_status_bar();
    main_ui_show();
#ifdef ATOMCAM_EMBEDDED
    if(photo_saving) status_bar_set_title("主页 | 正在保存");
#endif
}

static void camera_shutter_long(void)
{
#ifndef ATOMCAM_NO_VIDEO
    if(recording_session) {
#ifdef ATOMCAM_EMBEDDED
        atomcam_video_finish();
        recording_finishing = true;
        camera_ui_show_status("正在保存...", lv_color_hex(0xffffff));
#else
        if(bsp_video_stop() != 0)
            camera_ui_show_status(LV_SYMBOL_CLOSE, lv_color_hex(0xff0000));
        recording_session = false;
#endif
        camera_ui_set_recording(false, 0);
        return;
    }
#endif
    camera_return_home();
}

static void shutter_long_press_cb(lv_timer_t * timer)
{
    LV_UNUSED(timer);
    lv_timer_pause(shutter_timer);
#ifdef ATOMCAM_EMBEDDED
    if(home_shutter_pending) {
        status_bar_set_title("松开快门休眠");
        return;
    }
#endif
    if(shutter_down && file_browser_shutter_pending && file_browser_visible) {
        file_browser_shutter_pending = false;
        file_browser_visible = false;
        main_ui_show();
    }
    else if(shutter_down && camera_shutter_pending && camera_active) {
        camera_shutter_pending = false;
        camera_shutter_long();
    }
}

static void camera_update_timer_cb(lv_timer_t * timer)
{
    LV_UNUSED(timer);

#ifdef ATOMCAM_EMBEDDED
    if(photo_saving) {
        int result = atomcam_photo_poll();
        if(result) {
            photo_saving = false;
            if(camera_active) {
                camera_ui_show_status(result > 0 ? LV_SYMBOL_OK " Saved" : LV_SYMBOL_CLOSE " Save failed",
                                      lv_color_hex(result > 0 ? 0x00ff00 : 0xff6060));
            } else if(main_ui_is_visible()) {
                status_bar_set_title(result > 0 ? "主页 | 已保存" : "主页 | 保存失败");
            }
        } else {
            if(!photo_slow && lv_tick_elaps(photo_started_at) >= 5000) {
                photo_slow = true;
                if(camera_active) camera_ui_show_status("存储较慢，长按快门退出", lv_color_hex(0xffd580));
                else if(main_ui_is_visible()) status_bar_set_title("主页 | 存储忙");
            }
            /* The camera worker resumes DVP independently of the file write. */
        }
    }
#endif
    if(!camera_active) return;
    if(focus_tick(&focus, lv_tick_get())) apply_focus();
#ifdef ATOMCAM_EMBEDDED
    if(photo_requested && lv_tick_elaps(photo_requested_at) >= CAMERA_FRAME_TIMEOUT_MS) {
        photo_requested = false;
        camera_ui_show_status("暂无画面", lv_color_hex(0xff6060));
    }
    if(preview_waiting && lv_tick_elaps(preview_started_at) >= CAMERA_FRAME_TIMEOUT_MS) {
        preview_waiting = false;
        camera_ui_show_status("暂无画面", lv_color_hex(0xff6060));
    }
#endif
#ifndef ATOMCAM_NO_VIDEO
    if(recording_session && !bsp_video_is_recording()) {
        int result = bsp_video_stop();
        recording_session = recording_finishing = false;
        camera_ui_set_recording(false, 0);
        if(result < 0) camera_ui_show_status(LV_SYMBOL_CLOSE " Record failed", lv_color_hex(0xff6060));
        else if(result > 0) camera_ui_show_status("存储较慢，已提前保存", lv_color_hex(0xffd580));
        else camera_ui_show_status(LV_SYMBOL_OK " Saved", lv_color_hex(0x00ff00));
    }
    if(recording_session && !recording_finishing)
        camera_ui_set_recording(true, lv_tick_elaps(recording_started_at));
#endif
    if(!bsp_camera_is_ready()) return;

    bsp_camera_frame_t frame = {0};
    if(bsp_camera_capture(&frame) == 0) {
#if !defined(ATOMCAM_NO_VIDEO) && !defined(ATOMCAM_EMBEDDED)
        if(recording_session && bsp_video_write(&frame) != 0) {
            bsp_video_stop();
            recording_session = false;
            camera_ui_set_recording(false, 0);
            camera_ui_show_status(LV_SYMBOL_CLOSE, lv_color_hex(0xff0000));
        }
#endif
#ifdef ATOMCAM_EMBEDDED
        /* The camera worker already produced a native RGB565 view. Keep it
         * alive until LVGL switches to its replacement. A shutter frame is
         * a full-size JPEG and goes only to storage, never to LVGL. */
        if(frame.width == preview_width && frame.height == preview_height) {
            /* A key may have changed the window while this slot was filling. */
            if(frame.preview_request != focus_request(focus.view)) {
                bsp_camera_free(&frame);
                return;
            }
            if(focus.view.peaking) camera_ui_focus_sample(frame.sobel_x10);
            lv_obj_t * image = camera_ui_get_viewfinder();
            bsp_camera_frame_t old = preview_frame;
            if(old.data) lv_image_cache_drop(&preview_image);
            preview_frame = frame;
            preview_image = (lv_image_dsc_t){
                .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
                           .w = frame.width, .h = frame.height, .stride = frame.width * 2},
                .data = frame.data, .data_size = frame.size,
            };
            if(!old.data) {
                lv_image_set_src(image, &preview_image);
                preview_waiting = false;
                if(!photo_saving) camera_ui_show_status("", lv_color_hex(0xffffff));
            } else {
                lv_obj_invalidate(image);
                bsp_camera_free(&old);
            }
            return;
        }
#else
        int cam_w = frame.width, cam_h = frame.height;
        const size_t pixel_bytes = 3;
        uint32_t out_w = 0, out_h = 0;
        if(cam_w > 0 && cam_h > 0 && preview_width > 0 && preview_height > 0 &&
           frame.data && (size_t)cam_w <= SIZE_MAX / pixel_bytes / (size_t)cam_h &&
           frame.size >= (size_t)cam_w * cam_h * pixel_bytes) {
            if((uint64_t)preview_width * cam_h <= (uint64_t)preview_height * cam_w) {
                out_w = preview_width;
                out_h = (uint64_t)cam_h * out_w / cam_w;
            } else {
                out_h = preview_height;
                out_w = (uint64_t)cam_w * out_h / cam_h;
            }
            if(!out_w) out_w = 1;
            if(!out_h) out_h = 1;
        }
        if(out_w && out_h) {
            bool new_buffer = !camera_draw_buf || camera_draw_buf->header.w != out_w ||
                              camera_draw_buf->header.h != out_h;
            if(new_buffer) {
                release_preview();
                camera_draw_buf = lv_draw_buf_create(out_w, out_h, LV_COLOR_FORMAT_RGB888, 0);
            }
            if(camera_draw_buf) {
                unsigned score = focus_sim_preview(focus.view, camera_draw_buf->data, out_w, out_h,
                                                   camera_draw_buf->header.stride, frame.data, cam_w, cam_h);
                if(focus.view.peaking) camera_ui_focus_sample(score);
                lv_obj_t * image = camera_ui_get_viewfinder();
                if(new_buffer) {
                    lv_obj_set_size(image, out_w, out_h);
                    lv_obj_center(image);
                    lv_image_set_src(image, camera_draw_buf);
                }
                else {
                    lv_image_cache_drop(camera_draw_buf);
                    lv_obj_invalidate(image);
                }
            }
        }
#endif
#ifdef ATOMCAM_EMBEDDED
        if(photo_requested) {
            photo_requested = false;
            photo_started_at = lv_tick_get();
            photo_slow = false;
            photo_saving = atomcam_photo_submit(&frame);
            camera_ui_show_status(photo_saving ? "正在保存..." : "保存失败",
                                  lv_color_hex(photo_saving ? 0xffffff : 0xff6060));
        }
#endif
        bsp_camera_free(&frame);
    }
}

static void init_camera_display(void)
{
    camera_timer = lv_timer_create(camera_update_timer_cb, 33, NULL);
    if(camera_timer) lv_timer_set_repeat_count(camera_timer, -1);
}

static void deinit_camera_display(void)
{
    if(camera_timer) {
        lv_timer_delete(camera_timer);
        camera_timer = NULL;
    }
    release_preview();
}

#ifndef ATOMCAM_EMBEDDED
static void on_photo_saved(const bsp_photo_event_t * event, void * user_data)
{
    LV_UNUSED(user_data);
    if(event->success) {
        LV_LOG_USER("Photo saved: %s", event->filename);
        camera_ui_show_status(LV_SYMBOL_OK, lv_color_hex(0x00ff00));
    } else {
        LV_LOG_ERROR("Failed to save photo");
        camera_ui_show_status(LV_SYMBOL_CLOSE, lv_color_hex(0xff0000));
    }
}

static void capture_photo(void)
{
    if(!bsp_camera_is_ready()) {
        LV_LOG_WARN("Camera not ready");
        camera_ui_show_status(LV_SYMBOL_CLOSE, lv_color_hex(0xff0000));
        return;
    }

    bsp_camera_frame_t frame = {0};
    if(bsp_camera_capture(&frame) == 0) {
        if(bsp_photo_save(&frame) != 0) {
            LV_LOG_ERROR("Failed to save photo");
            camera_ui_show_status(LV_SYMBOL_CLOSE, lv_color_hex(0xff0000));
        }
        bsp_camera_free(&frame);
    } else {
        LV_LOG_ERROR("Failed to capture frame");
        camera_ui_show_status(LV_SYMBOL_WARNING, lv_color_hex(0xff0000));
    }
}

#endif

static void camera_shutter_short(void)
{
#ifdef ATOMCAM_EMBEDDED
    if(photo_requested || photo_saving) return;
#endif
#ifndef ATOMCAM_NO_VIDEO
    if(camera_video_mode && !recording_session) {
        if(!bsp_camera_is_ready() || bsp_video_start(bsp_camera_width(), bsp_camera_height()) != 0) {
            camera_ui_show_status(LV_SYMBOL_CLOSE, lv_color_hex(0xff0000));
            return;
        }
        recording_session = true;
        recording_started_at = lv_tick_get();
        camera_ui_show_status("", lv_color_hex(0xffffff));
        camera_ui_set_recording(true, 0);
        return;
    }
    if(recording_finishing) return;
#endif
#ifdef ATOMCAM_EMBEDDED
    atomcam_camera_request_fresh_frame();
    photo_requested = true;
    photo_requested_at = lv_tick_get();
#else
    capture_photo();
#endif
}

static void on_ui_button(void * user_data)
{
    LV_UNUSED(user_data);
    LV_LOG_USER("Flash pressed");
}

static void on_main_ui_feature(main_ui_feature_t feature, void * user_data)
{
    LV_UNUSED(user_data);
    switch(feature) {
        case MAIN_UI_FEATURE_CAMERA:
#ifdef ATOMCAM_EMBEDDED
            if(!camera_timer || !bsp_camera_is_ready()) {
                status_bar_set_title("相机不可用");
                break;
            }
#endif
            camera_active = true;
            focus_reset(&focus);
            apply_focus();
            camera_ui_show();
#ifdef ATOMCAM_EMBEDDED
            atomcam_photo_prepare();
            preview_waiting = true;
            preview_started_at = lv_tick_get();
            camera_ui_show_status(photo_saving ? (photo_slow ? "存储忙" : "正在保存...")
                                               : "正在启动相机...", lv_color_hex(0xffffff));
#endif
            break;
        case MAIN_UI_FEATURE_GALLERY:
            gallery_ui_show();
            gallery_visible = true;
            break;
        case MAIN_UI_FEATURE_FILES:
#ifdef ATOMCAM_EMBEDDED
            if(photo_saving) {
                status_bar_set_title("文件 | 存储忙");
                break;
            }
#endif
            file_browser_visible = true;
            file_browser_ui_show();
            break;
        case MAIN_UI_FEATURE_PLAYER:
#ifdef ATOMCAM_NO_PLAYER
            status_bar_set_title("播放器不可用");
#else
            player_open();
#endif
            break;
#ifdef ATOMCAM_EMBEDDED
        case MAIN_UI_FEATURE_REBOOT:
            if(photo_saving) status_bar_set_title("保存中，稍后重启");
            else bsp_system_request_reboot();
            break;
#endif
        case MAIN_UI_FEATURE_SETTINGS:
#ifdef ATOMCAM_EMBEDDED
            if(photo_saving) {
                status_bar_set_title("设置 | 存储忙");
                break;
            }
#endif
            settings_ui_show();
            settings_visible = true;
            break;
    }
}

static void hw_key_callback(bsp_key_t key, bool pressed, void * user_data)
{
    LV_UNUSED(user_data);

#ifndef ATOMCAM_EMBEDDED
    /* Consume the release even if a long press already closed the editor. */
    if(key == BSP_KEY_ENTER && !pressed && text_enter_down) {
        text_enter_down = false;
        if(text_enter_timer) lv_timer_pause(text_enter_timer);
        if(!text_enter_consumed && text_input_ui_is_visible()) {
            if(lv_tick_elaps(text_enter_started) >= TEXT_ENTER_LONG_MS)
                text_input_ui_finish(true);
            else text_input_ui_confirm();
        }
        text_enter_consumed = false;
        return;
    }
    if(text_input_ui_is_visible()) {
        if(key == BSP_KEY_ENTER && pressed && !text_enter_down) {
            text_enter_down = true;
            text_enter_consumed = false;
            text_enter_started = lv_tick_get();
            if(text_enter_timer) {
                lv_timer_reset(text_enter_timer);
                lv_timer_resume(text_enter_timer);
            }
        }
        else if(key == BSP_KEY_SHUTTER && pressed) {
            text_enter_consumed = true;
            if(text_enter_timer) lv_timer_pause(text_enter_timer);
            text_input_ui_finish(false);
        }
        else if(pressed && !text_enter_down) text_input_ui_navigate(key);
        return;
    }
#endif

    if(file_browser_visible || file_browser_shutter_pending) {
        if(key == BSP_KEY_SHUTTER) {
            if(pressed && !shutter_down) {
                shutter_down = true;
                file_browser_shutter_pending = true;
                shutter_pressed_at = lv_tick_get();
                if(shutter_timer) {
                    lv_timer_reset(shutter_timer);
                    lv_timer_resume(shutter_timer);
                }
            }
            else if(!pressed && shutter_down) {
                shutter_down = false;
                if(shutter_timer) lv_timer_pause(shutter_timer);
                if(file_browser_shutter_pending) {
                    file_browser_shutter_pending = false;
                    if(lv_tick_elaps(shutter_pressed_at) >= SHUTTER_LONG_PRESS_MS) {
                        file_browser_visible = false;
                        main_ui_show();
                    }
                    else if(file_browser_ui_back()) {
                        file_browser_visible = false;
                        main_ui_show();
                    }
                }
            }
        }
        else if(pressed && !shutter_down) {
            if(key == BSP_KEY_UP) file_browser_ui_navigate(-1);
            else if(key == BSP_KEY_DOWN) file_browser_ui_navigate(1);
            else if(key == BSP_KEY_ENTER) file_browser_ui_activate();
        }
        return;
    }
#ifdef ATOMCAM_EMBEDDED
    /* Only a press that started on Home can put the device to sleep. */
    if(home_shutter_pending) {
        if(key == BSP_KEY_SHUTTER && !pressed) {
            home_shutter_pending = shutter_down = false;
            if(shutter_timer) lv_timer_pause(shutter_timer);
            if(lv_tick_elaps(shutter_pressed_at) < SHUTTER_LONG_PRESS_MS)
                on_main_ui_feature(MAIN_UI_FEATURE_CAMERA, NULL);
            else if(photo_saving)
                status_bar_set_title("保存中，稍后休眠");
            else
                bsp_system_request_sleep();
        }
        return;
    }
#endif
    /* Consume release after a long press has already exited the browser. */
    if(key == BSP_KEY_SHUTTER && !pressed && shutter_down && !camera_active &&
       !file_browser_shutter_pending) {
        shutter_down = false;
        return;
    }

#ifndef ATOMCAM_NO_PLAYER
    if(player_visible && !player_list_visible &&
       (key == BSP_KEY_UP || key == BSP_KEY_DOWN || key == BSP_KEY_LEFT || key == BSP_KEY_RIGHT)) {
        if(pressed) {
            if(!player_direction_down) {
                player_direction_down = true;
                player_direction_long = false;
                player_direction_key = key;
                player_direction_started = lv_tick_get();
            }
        }
        else if(player_direction_down && player_direction_key == key) {
            if(!player_direction_long && lv_tick_elaps(player_direction_started) >= PLAYER_LONG_PRESS_MS) {
                player_direction_long = true;
                player_direction_long_action(key);
            }
            if(!player_direction_long) {
                if(key == BSP_KEY_UP || key == BSP_KEY_DOWN) {
                    int volume = app_config.volume + (key == BSP_KEY_UP ? 5 : -5);
                    if(volume < 0) volume = 0;
                    if(volume > 100) volume = 100;
                    if(volume != app_config.volume &&
                       (!bsp_audio_is_playing() || bsp_audio_set_volume(volume) == 0)) {
                        app_config.volume = volume;
                        app_config_save();
                    }
                }
                else (void)bsp_audio_seek(key == BSP_KEY_LEFT ? -10 : 10);
                player_refresh();
            }
            player_direction_down = false;
        }
        return;
    }
#endif

    if(key == BSP_KEY_SHUTTER) {
        if(pressed) {
            if(shutter_down) return;
            shutter_down = true;
            if(camera_active) {
                camera_shutter_pending = true;
                shutter_pressed_at = lv_tick_get();
                if(shutter_timer) {
                    lv_timer_reset(shutter_timer);
                    lv_timer_resume(shutter_timer);
                }
                return;
            }
        }
        else {
            if(!shutter_down) return;
            shutter_down = false;
            if(shutter_timer) lv_timer_pause(shutter_timer);
            if(camera_shutter_pending) {
                camera_shutter_pending = false;
                if(camera_active) {
                    if(lv_tick_elaps(shutter_pressed_at) >= SHUTTER_LONG_PRESS_MS)
                        camera_shutter_long();
                    else
                        camera_shutter_short();
                }
            }
            return;
        }
    }
    else if(camera_active) {
#ifndef ATOMCAM_NO_VIDEO
        if(key == BSP_KEY_ENTER && pressed && !focus.view.zoom && !recording_session) {
            camera_video_mode = !camera_video_mode;
            camera_ui_set_video_mode(camera_video_mode);
            camera_ui_set_recording(false, 0);
        }
#endif
        if(focus_key(&focus, key, pressed, lv_tick_get())) apply_focus();
        return;
    }
    else if(!pressed) return;

    if(main_ui_is_visible()) {
        switch(key) {
            case BSP_KEY_UP:
                main_ui_navigate_up();
                break;
            case BSP_KEY_DOWN:
                main_ui_navigate_down();
                break;
            case BSP_KEY_LEFT:
                main_ui_navigate_left();
                break;
            case BSP_KEY_RIGHT:
                main_ui_navigate_right();
                break;
            case BSP_KEY_ENTER:
                main_ui_activate();
                break;
            case BSP_KEY_SHUTTER:
#ifdef ATOMCAM_EMBEDDED
                home_shutter_pending = true;
                shutter_pressed_at = lv_tick_get();
                if(shutter_timer) {
                    lv_timer_reset(shutter_timer);
                    lv_timer_resume(shutter_timer);
                }
#else
                bsp_system_home_back();
#endif
                break;
            default:
                break;
        }
        return;
    }

#ifndef ATOMCAM_NO_PLAYER
    if(player_visible) {
        if(player_list_visible) {
            if((key == BSP_KEY_UP || key == BSP_KEY_DOWN) && player_count) {
                player_selection = key == BSP_KEY_UP ? (player_selection + player_count - 1) % player_count :
                                   (player_selection + 1) % player_count;
                player_ui_list_select(player_selection);
            }
            else if(key == BSP_KEY_ENTER || key == BSP_KEY_SHUTTER) {
                player_list_visible = false;
                player_ui_show_player();
                if(key == BSP_KEY_ENTER && player_count && player_selection != player_index) {
                    player_index = player_selection;
                    player_start();
                }
                else player_refresh();
            }
        }
        else if(key == BSP_KEY_SHUTTER) player_exit();
        else if(key == BSP_KEY_ENTER && player_count) {
            if(player_playing) {
                if(bsp_audio_pause(true) == 0) player_playing = false;
            }
            else if(bsp_audio_pause(false) == 0) player_playing = true;
            else player_start();
            player_refresh();
        }
        return;
    }
#endif

    if(settings_visible) {
        switch(key) {
            case BSP_KEY_UP:
                settings_ui_navigate_up();
                break;
            case BSP_KEY_DOWN:
                settings_ui_navigate_down();
                break;
            case BSP_KEY_LEFT:
                settings_ui_navigate_left();
                break;
            case BSP_KEY_RIGHT:
                settings_ui_navigate_right();
                break;
            case BSP_KEY_ENTER:
                settings_ui_activate();
                break;
            case BSP_KEY_SHUTTER:
                settings_ui_hide();
                settings_visible = false;
                main_ui_show();
                break;
            default:
                break;
        }
        return;
    }

    if(gallery_visible) {
        switch(key) {
            case BSP_KEY_UP:
                gallery_ui_navigate_up();
                break;
            case BSP_KEY_DOWN:
                gallery_ui_navigate_down();
                break;
            case BSP_KEY_LEFT:
                gallery_ui_navigate_left();
                break;
            case BSP_KEY_RIGHT:
                gallery_ui_navigate_right();
                break;
            case BSP_KEY_ENTER:
                gallery_ui_activate();
                break;
            case BSP_KEY_SHUTTER:
                gallery_ui_back();
                if(!gallery_ui_is_visible()) {
                    gallery_visible = false;
                    main_ui_show();
                }
                break;
            default:
                break;
        }
        return;
    }
}

static bool full_app_running;

static void app_init_full(int32_t width, int32_t height)
{
    full_app_running = true;
    preview_width = width;
    preview_height = height;
    app_config_init();
#ifndef ATOMCAM_EMBEDDED
    if(app_config.wifi_enabled)
        wifi_simulator_connect(app_config.wifi_ssid, app_config.wifi_password);
    else wifi_simulator_disconnect();
    text_enter_down = text_enter_consumed = false;
    text_enter_timer = lv_timer_create(text_enter_long_cb, TEXT_ENTER_LONG_MS, NULL);
    if(text_enter_timer) lv_timer_pause(text_enter_timer);
#endif

    bsp_photo_init();
#ifndef ATOMCAM_EMBEDDED
    bsp_photo_set_callback(on_photo_saved, NULL);
#endif

    bool camera_ok = (bsp_camera_init() == 0);
    if(camera_ok) {
        LV_LOG_USER("Camera initialized");
    } else {
        LV_LOG_WARN("Camera not available, running in demo mode");
    }

    camera_ui_create(width, height);
#ifndef ATOMCAM_NO_VIDEO
    camera_video_mode = false;
    recording_session = recording_finishing = false;
#endif
    camera_ui_set_video_mode(false);
    camera_ui_set_recording(false, 0);
    camera_ui_set_button_callback(on_ui_button, NULL);

    settings_ui_create(width, height);

    gallery_ui_create(width, height);
    file_browser_ui_create(width, height);
#ifndef ATOMCAM_NO_PLAYER
    player_ui_create(width, height);
    player_timer = lv_timer_create(player_timer_cb, 100, NULL);
#endif

    main_ui_create(width, height, false);
    main_ui_set_callback(on_main_ui_feature, NULL);

    /* Also time long-down in the simulator without a V4L2 device. */
    init_camera_display();

    main_ui_show();

    shutter_timer = lv_timer_create(shutter_long_press_cb, SHUTTER_LONG_PRESS_MS, NULL);
    if(shutter_timer) lv_timer_pause(shutter_timer);
    shutter_down = false;
    camera_shutter_pending = false;
    bsp_input_set_callback(hw_key_callback, NULL);

}

static void app_deinit_full(void)
{
    full_app_running = false;
    bsp_input_set_callback(NULL, NULL);
#ifndef ATOMCAM_EMBEDDED
    if(text_enter_timer) { lv_timer_delete(text_enter_timer); text_enter_timer = NULL; }
    if(text_input_ui_is_visible()) text_input_ui_finish(false);
#endif
#ifndef ATOMCAM_NO_PLAYER
    if(player_visible) player_exit();
    else bsp_audio_stop();
    if(player_timer) { lv_timer_delete(player_timer); player_timer = NULL; }
#endif
    if(shutter_timer) {
        lv_timer_delete(shutter_timer);
        shutter_timer = NULL;
    }
    shutter_down = false;
    camera_shutter_pending = false;
#ifndef ATOMCAM_NO_VIDEO
    if(recording_session) {
        bsp_video_stop();
        recording_session = false;
    }
#endif
    deinit_camera_display();
    /* After long shutter, Home still references Camera as its previous screen. */
    main_ui_destroy();
    camera_ui_destroy();
    settings_ui_destroy();
    gallery_ui_destroy();
    file_browser_ui_destroy();
#ifndef ATOMCAM_NO_PLAYER
    player_ui_destroy();
#endif
#ifdef ATOMCAM_EMBEDDED
    atomcam_photo_drain();
    home_shutter_pending = false;
    photo_requested = photo_saving = preview_waiting = false;
#endif
    bsp_camera_deinit();
    bsp_photo_deinit();
}
#endif

void app_init(int32_t width, int32_t height)
{
#ifdef ATOMCAM_LCD_ONLY
    /* The device can navigate Home, but does not build the feature services. */
    status_bar_set_display_only(true);
    main_ui_set_callback(NULL, NULL);
    main_ui_create(width, height, false);
    main_ui_show();
#else
#ifdef ATOMCAM_EMBEDDED
    status_bar_set_display_only(true); /* No RTC, battery or Wi-Fi data. */
#else
    status_bar_set_display_only(false);
#endif
    app_font_init();
    app_init_full(width, height);
#endif
}

void app_init_lcd_only(int32_t width, int32_t height)
{
    status_bar_set_display_only(true);
    main_ui_set_callback(NULL, NULL);
    main_ui_create(width, height, true);
    main_ui_show();
}

void app_deinit(void)
{
#ifndef ATOMCAM_LCD_ONLY
    if(full_app_running) {
        app_deinit_full();
        app_font_deinit();
        return;
    }
#endif
    main_ui_destroy();
}
