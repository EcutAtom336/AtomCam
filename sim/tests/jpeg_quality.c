#include <stdio.h>
#include <string.h>
#include <jpeglib.h>
#include "app_config.h"
#include "bsp_settings.h"
#include "bsp_storage.h"
#include "photo_saver.h"

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "failed: %s\n", #expr); return 1; } } while (0)

/* Check the actual JPEG, not just the preference passed to libjpeg. */
static int luma_dc(void)
{
    uint8_t pixels[16 * 16 * 3] = {0};
    camera_frame_t frame = {16, 16, pixels, sizeof(pixels)};
    if (photo_save_frame_with_name(&frame, "test.jpg") != 0) return -1;
    FILE *fp = fopen("test.jpg", "rb");
    if (!fp) return -1;
    struct jpeg_decompress_struct cinfo;
    struct jpeg_error_mgr error;
    cinfo.err = jpeg_std_error(&error);
    jpeg_create_decompress(&cinfo);
    jpeg_stdio_src(&cinfo, fp);
    int dc = -1;
    if (jpeg_read_header(&cinfo, TRUE) == JPEG_HEADER_OK && cinfo.quant_tbl_ptrs[0])
        dc = cinfo.quant_tbl_ptrs[0]->quantval[0];
    jpeg_destroy_decompress(&cinfo);
    fclose(fp);
    return dc;
}

int main(void)
{
    CHECK(bsp_storage_init() == 0);
    const char *fixtures[] = {
        "media_storage=2\n", /* before JPEG settings existed */
        "jpeg_quality=\n", "jpeg_quality=2x\n", "jpeg_quality=-1\n",
        "jpeg_quality=3\n", "jpeg_quality=18446744073709551618\n"
    };
    for (size_t i = 0; i < sizeof(fixtures) / sizeof(fixtures[0]); ++i) {
        CHECK(bsp_settings_write(fixtures[i], strlen(fixtures[i])) == 0);
        app_config_init();
        CHECK(app_config.jpeg_quality == JPEG_QUALITY_NORMAL);
        if (i == 0) CHECK(app_config.media_storage == MEDIA_STORAGE_INTERNAL);
    }

    /* Maximal hex strings must still fit alongside the new key. */
    memset(app_config.player_track, 'p', sizeof(app_config.player_track) - 1);
    memset(app_config.wifi_ssid, 's', WIFI_SSID_MAX_LEN);
    memset(app_config.wifi_password, 'w', WIFI_PASSWORD_MAX_LEN);
    const int dc[] = {8, 3, 2}; /* libjpeg quality 75, 90 (original), 95 */
    for (int i = 0; i < JPEG_QUALITY_COUNT; ++i) {
        app_config.jpeg_quality = i;
        app_config_save();
        app_config_init();
        CHECK(app_config.jpeg_quality == i);
        CHECK(strlen(app_config.player_track) == sizeof(app_config.player_track) - 1);
        CHECK(strlen(app_config.wifi_ssid) == WIFI_SSID_MAX_LEN);
        CHECK(strlen(app_config.wifi_password) == WIFI_PASSWORD_MAX_LEN);
        CHECK(luma_dc() == dc[i]);
    }
    app_config.jpeg_quality = -1;
    CHECK(luma_dc() == dc[JPEG_QUALITY_NORMAL]);
    return 0;
}
