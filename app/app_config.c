#include "app_config.h"
#include "bsp_settings.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

app_config_t app_config;

/* Encode bytes, not characters, so delimiters and UTF-8 round-trip safely. */
static int append_hex(char *buf, size_t capacity, size_t *pos,
                      const char *key, const char *value, size_t value_size)
{
    static const char hex[] = "0123456789abcdef";
    size_t n = 0, key_len = strlen(key), i;
    while(n < value_size && value[n]) n++;
    if(n == value_size || *pos + key_len + 2 * n + 2 > capacity) return -1;
    memcpy(buf + *pos, key, key_len);
    *pos += key_len;
    buf[(*pos)++] = '=';
    for(i = 0; i < n; i++) {
        unsigned char byte = (unsigned char)value[i];
        buf[(*pos)++] = hex[byte >> 4];
        buf[(*pos)++] = hex[byte & 15];
    }
    buf[(*pos)++] = '\n';
    return 0;
}

static int hex_digit(char c)
{
    if(c >= '0' && c <= '9') return c - '0';
    if(c >= 'a' && c <= 'f') return c - 'a' + 10;
    if(c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void decode_hex(char *dest, size_t capacity, const char *encoded)
{
    size_t n = strlen(encoded), i;
    if((n & 1) || n / 2 >= capacity) return;
    /* Validate the whole value before changing the destination. */
    for(i = 0; i < n; i += 2) {
        int hi = hex_digit(encoded[i]), lo = hex_digit(encoded[i + 1]);
        if(hi < 0 || lo < 0 || (hi == 0 && lo == 0)) return;
    }
    for(i = 0; i < n / 2; i++)
        dest[i] = (char)((hex_digit(encoded[2 * i]) << 4) | hex_digit(encoded[2 * i + 1]));
    dest[n / 2] = '\0';
}

void app_config_init(void)
{
    app_config.brightness = 80;
    app_config.volume = 50;
    app_config.media_storage = MEDIA_STORAGE_AUTO;
    app_config.jpeg_quality = JPEG_QUALITY_NORMAL;
    app_config.battery_level = 85;
    app_config.cam_func_active = 0;
    app_config.cam_func_flash_on = 0;
    app_config.cam_func_exposure_value = 0;
    app_config.player_track[0] = '\0';
    app_config.wifi_enabled = 0;
    app_config.wifi_ssid[0] = '\0';
    app_config.wifi_password[0] = '\0';
    app_config.time_hour = 0;
    app_config.time_minute = 0;
    (void)bsp_clock_get_time(&app_config.time_hour, &app_config.time_minute);
    app_config_load();
}

void app_config_save(void)
{
    char buf[1024];
    int len = snprintf(buf, sizeof(buf),
                       "brightness=%d\nvolume=%d\nmedia_storage=%d\njpeg_quality=%d\ncam_func_active=%d\n"
                       "cam_func_flash_on=%d\ncam_func_exposure_value=%d\nwifi_enabled=%d\n",
                       app_config.brightness, app_config.volume, app_config.media_storage,
                       (int)app_jpeg_quality(app_config.jpeg_quality),
                       app_config.cam_func_active, app_config.cam_func_flash_on,
                       app_config.cam_func_exposure_value, app_config.wifi_enabled == 1);
    size_t pos;
    if(len < 0 || (size_t)len >= sizeof(buf)) return;
    pos = (size_t)len;
    if(append_hex(buf, sizeof(buf), &pos, "player_track_hex", app_config.player_track,
                  sizeof(app_config.player_track)) != 0 ||
       append_hex(buf, sizeof(buf), &pos, "wifi_ssid_hex", app_config.wifi_ssid,
                  sizeof(app_config.wifi_ssid)) != 0 ||
       append_hex(buf, sizeof(buf), &pos, "wifi_password_hex", app_config.wifi_password,
                  sizeof(app_config.wifi_password)) != 0) return;
    if(bsp_settings_write(buf, pos) != 0) {
        LV_LOG_WARN("Could not save settings");
    }
}

void app_config_load(void)
{
    char buf[4096];
    char *line;

    if(bsp_settings_read(buf, sizeof(buf)) != 0) return;
    line = buf;
    while(*line) {
        char *next = strchr(line, '\n');
        char *eq;
        char *end;
        long value;
        if(next) *next++ = '\0';
        eq = strchr(line, '=');
        if(eq) {
            *eq++ = '\0';
            if(strcmp(line, "player_track_hex") == 0) {
                decode_hex(app_config.player_track, sizeof(app_config.player_track), eq);
            }
            else if(strcmp(line, "wifi_ssid_hex") == 0) {
                decode_hex(app_config.wifi_ssid, sizeof(app_config.wifi_ssid), eq);
            }
            else if(strcmp(line, "wifi_password_hex") == 0) {
                decode_hex(app_config.wifi_password, sizeof(app_config.wifi_password), eq);
            }
            errno = 0;
            value = strtol(eq, &end, 10);
            if(strcmp(line, "media_storage") == 0) {
                app_config.media_storage = end != eq && *end == '\0' && errno != ERANGE &&
                                           value >= MEDIA_STORAGE_AUTO && value <= MEDIA_STORAGE_INTERNAL
                                           ? (int)value : MEDIA_STORAGE_AUTO;
            }
            else if(strcmp(line, "jpeg_quality") == 0) {
                app_config.jpeg_quality = end != eq && *end == '\0' && errno != ERANGE
                                          ? app_jpeg_quality(value) : JPEG_QUALITY_NORMAL;
            }
            else if(strcmp(line, "wifi_enabled") == 0) {
                if(end != eq && *end == '\0' && errno != ERANGE && (value == 0 || value == 1))
                    app_config.wifi_enabled = (int)value;
            }
            else if(end != eq && errno != ERANGE && value >= INT_MIN && value <= INT_MAX) {
                int val = (int)value;
                if(strcmp(line, "brightness") == 0) app_config.brightness = val;
                else if(strcmp(line, "volume") == 0) app_config.volume = val;
                else if(strcmp(line, "cam_func_active") == 0) app_config.cam_func_active = val;
                else if(strcmp(line, "cam_func_flash_on") == 0) app_config.cam_func_flash_on = val;
                else if(strcmp(line, "cam_func_exposure_value") == 0) app_config.cam_func_exposure_value = val;
            }
        }
        if(!next) break;
        line = next;
    }
}
