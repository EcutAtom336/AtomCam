#ifndef APP_CONFIG_H
#define APP_CONFIG_H

#ifdef __cplusplus
extern "C" {
#endif

#include <lvgl.h>


#define CAMERA_FUNC_FLASH     0
#define CAMERA_FUNC_EXPOSURE  1
#define CAMERA_FUNC_COUNT     2

#define WIFI_SSID_MAX_LEN     32
#define WIFI_PASSWORD_MAX_LEN 64

typedef enum {
    MEDIA_STORAGE_AUTO = 0,
    MEDIA_STORAGE_EXTERNAL = 1,
    MEDIA_STORAGE_INTERNAL = 2
} media_storage_t;

/* Persisted level, not a libjpeg percentage or a hardware quantizer. */
typedef enum {
    JPEG_QUALITY_LOW = 0,
    JPEG_QUALITY_NORMAL = 1,
    JPEG_QUALITY_HIGH = 2,
    JPEG_QUALITY_COUNT
} jpeg_quality_t;

static inline jpeg_quality_t app_jpeg_quality(long value)
{
    return value >= JPEG_QUALITY_LOW && value < JPEG_QUALITY_COUNT
           ? (jpeg_quality_t)value : JPEG_QUALITY_NORMAL;
}

typedef struct {
    int brightness;
    int volume;
    int media_storage;             /* media_storage_t; int for setting controls */
    int jpeg_quality;              /* jpeg_quality_t; int for setting controls */
    int battery_level;
    int time_hour;
    int time_minute;
    int cam_func_active;           /* currently selected camera function index */
    int cam_func_flash_on;         /* switch: 0=off, 1=on */
    int cam_func_exposure_value;   /* value: -2..+2 */
    char player_track[256];        /* last selected audio path */
    int wifi_enabled;              /* 0=off, 1=on */
    char wifi_ssid[WIFI_SSID_MAX_LEN + 1];
    char wifi_password[WIFI_PASSWORD_MAX_LEN + 1];
} app_config_t;

extern app_config_t app_config;

void app_config_init(void);
void app_config_save(void);
void app_config_load(void);

#ifdef __cplusplus
}
#endif

#endif /*APP_CONFIG_H*/
