#include "app.h"
#include "main_ui.h"
#include "status_bar.h"

#ifndef ATOMCAM_LCD_ONLY
#include <string.h>
#include <stdio.h>
#include "bsp_camera.h"
#include "bsp_input.h"
#include "bsp_photo.h"
#include "bsp_video.h"
#include "bsp_system.h"
#include "app_config.h"
#include "camera_ui.h"
#include "settings_ui.h"
#include "gallery_ui.h"
#include "file_browser_ui.h"
#include "player_ui.h"
#include "bsp_audio.h"
#include "text_input_ui.h"
#include "wifi_simulator.h"

static lv_timer_t * camera_timer = NULL;
static lv_draw_buf_t * camera_draw_buf = NULL;
static bool settings_visible = false;
static bool gallery_visible = false;
static bool file_browser_visible = false;
static bool file_browser_shutter_pending = false;
static bool camera_active = false;
static bool camera_video_mode = false;
static bool recording_session = false;
static uint32_t recording_started_at;
static int32_t preview_width, preview_height;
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

static bool player_visible, player_list_visible, player_playing;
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
    player_ui_set_track(player_count ? (name ? name + 1 : player_paths[player_index]) : "No MP3 files",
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

#define SHUTTER_LONG_PRESS_MS 1000
static lv_timer_t * shutter_timer = NULL;
static bool shutter_down = false;
static bool camera_shutter_pending = false;
static uint32_t shutter_pressed_at;

static void camera_return_home(void)
{
    bsp_camera_stop();
    camera_active = false;
    camera_ui_clear_focus();
    main_ui_update_status_bar();
    main_ui_show();
}

static void camera_shutter_long(void)
{
    if(recording_session) {
        if(bsp_video_stop() != 0)
            camera_ui_show_status(LV_SYMBOL_CLOSE, lv_color_hex(0xff0000));
        recording_session = false;
        camera_ui_set_recording(false, 0);
    }
    else camera_return_home();
}

static void shutter_long_press_cb(lv_timer_t * timer)
{
    LV_UNUSED(timer);
    lv_timer_pause(shutter_timer);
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

    if(!camera_active) return;
    if(recording_session && !bsp_video_is_recording()) {
        bsp_video_stop();
        recording_session = false;
        camera_ui_set_recording(false, 0);
        camera_ui_show_status(LV_SYMBOL_CLOSE, lv_color_hex(0xff0000));
    }
    if(recording_session)
        camera_ui_set_recording(true, lv_tick_elaps(recording_started_at));
    if(!bsp_camera_is_ready()) return;

    bsp_camera_frame_t frame = {0};
    memset(&frame, 0, sizeof(frame));

    if(bsp_camera_capture(&frame) == 0) {
        if(recording_session && bsp_video_write(&frame) != 0) {
            bsp_video_stop();
            recording_session = false;
            camera_ui_set_recording(false, 0);
            camera_ui_show_status(LV_SYMBOL_CLOSE, lv_color_hex(0xff0000));
        }
        int cam_w = frame.width, cam_h = frame.height;
        uint32_t out_w = 0, out_h = 0;
        if(cam_w > 0 && cam_h > 0 && preview_width > 0 && preview_height > 0 &&
           frame.data && (size_t)cam_w <= SIZE_MAX / 3 / (size_t)cam_h &&
           frame.size >= (size_t)cam_w * cam_h * 3) {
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
        lv_draw_buf_t * new_buf = out_w && out_h ? lv_draw_buf_create(out_w, out_h, LV_COLOR_FORMAT_RGB888, 0) : NULL;
        if(new_buf) {
            for(uint32_t y = 0; y < out_h; y++) {
                const uint8_t * src = frame.data + (size_t)((uint64_t)y * cam_h / out_h) * cam_w * 3;
                uint8_t * dst = new_buf->data + (size_t)y * new_buf->header.stride;
                for(uint32_t x = 0; x < out_w; x++)
                    memcpy(dst + x * 3, src + (size_t)((uint64_t)x * cam_w / out_w) * 3, 3);
            }
            lv_obj_t * image = camera_ui_get_viewfinder();
            lv_obj_set_size(image, out_w, out_h);
            lv_obj_center(image);
            lv_image_set_src(image, new_buf);

            if(camera_draw_buf) {
                lv_draw_buf_destroy(camera_draw_buf);
            }
            camera_draw_buf = new_buf;
        }
        bsp_camera_free(&frame);
    }
}

static void init_camera_display(void)
{
    camera_timer = lv_timer_create(camera_update_timer_cb, 33, NULL);
    lv_timer_set_repeat_count(camera_timer, -1);
}

static void deinit_camera_display(void)
{
    if(camera_timer) {
        lv_timer_delete(camera_timer);
        camera_timer = NULL;
    }
    if(camera_draw_buf) {
        lv_draw_buf_destroy(camera_draw_buf);
        camera_draw_buf = NULL;
    }
}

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

static void camera_shutter_short(void)
{
    if(!camera_video_mode || recording_session) {
        capture_photo();
        return;
    }
    if(!bsp_camera_is_ready() || bsp_video_start(bsp_camera_width(), bsp_camera_height()) != 0) {
        camera_ui_show_status(LV_SYMBOL_CLOSE, lv_color_hex(0xff0000));
        return;
    }
    recording_session = true;
    recording_started_at = lv_tick_get();
    camera_ui_show_status("", lv_color_hex(0xffffff));
    camera_ui_set_recording(true, 0);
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
            camera_active = true;
            camera_ui_show();
            break;
        case MAIN_UI_FEATURE_GALLERY:
            gallery_ui_show();
            gallery_visible = true;
            break;
        case MAIN_UI_FEATURE_FILES:
            file_browser_visible = true;
            file_browser_ui_show();
            break;
        case MAIN_UI_FEATURE_PLAYER:
            player_open();
            break;
        case MAIN_UI_FEATURE_SETTINGS:
            settings_ui_show();
            settings_visible = true;
            break;
    }
}

static void hw_key_callback(bsp_key_t key, bool pressed, void * user_data)
{
    LV_UNUSED(user_data);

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
    /* Consume release after a long press has already exited the browser. */
    if(key == BSP_KEY_SHUTTER && !pressed && shutter_down && !camera_active &&
       !file_browser_shutter_pending) {
        shutter_down = false;
        return;
    }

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
                bsp_system_home_back();
                break;
            default:
                break;
        }
        return;
    }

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

    if(camera_active) {
        switch(key) {
            case BSP_KEY_ENTER:
                if(!recording_session) {
                    camera_video_mode = !camera_video_mode;
                    camera_ui_set_video_mode(camera_video_mode);
                    camera_ui_set_recording(false, 0);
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
    if(app_config.wifi_enabled)
        wifi_simulator_connect(app_config.wifi_ssid, app_config.wifi_password);
    else wifi_simulator_disconnect();
    text_enter_down = text_enter_consumed = false;
    text_enter_timer = lv_timer_create(text_enter_long_cb, TEXT_ENTER_LONG_MS, NULL);
    if(text_enter_timer) lv_timer_pause(text_enter_timer);

    bsp_photo_init();
    bsp_photo_set_callback(on_photo_saved, NULL);

    bool camera_ok = (bsp_camera_init() == 0);
    if(camera_ok) {
        LV_LOG_USER("Camera initialized");
    } else {
        LV_LOG_WARN("Camera not available, running in demo mode");
    }

    camera_ui_create(width, height);
    camera_video_mode = false;
    recording_session = false;
    camera_ui_set_video_mode(false);
    camera_ui_set_recording(false, 0);
    camera_ui_set_button_callback(on_ui_button, NULL);

    settings_ui_create(width, height);

    gallery_ui_create(width, height);
    file_browser_ui_create(width, height);
    player_ui_create(width, height);
    player_timer = lv_timer_create(player_timer_cb, 100, NULL);

    main_ui_create(width, height, false);
    main_ui_set_callback(on_main_ui_feature, NULL);

    if(camera_ok) {
        init_camera_display();
    }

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
    if(text_enter_timer) { lv_timer_delete(text_enter_timer); text_enter_timer = NULL; }
    if(text_input_ui_is_visible()) text_input_ui_finish(false);
    if(player_visible) player_exit();
    else bsp_audio_stop();
    if(player_timer) { lv_timer_delete(player_timer); player_timer = NULL; }
    if(shutter_timer) {
        lv_timer_delete(shutter_timer);
        shutter_timer = NULL;
    }
    shutter_down = false;
    camera_shutter_pending = false;
    if(recording_session) {
        bsp_video_stop();
        recording_session = false;
    }
    deinit_camera_display();
    camera_ui_destroy();
    settings_ui_destroy();
    gallery_ui_destroy();
    file_browser_ui_destroy();
    player_ui_destroy();
    main_ui_destroy();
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
    status_bar_set_display_only(false);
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
        return;
    }
#endif
    main_ui_destroy();
}
