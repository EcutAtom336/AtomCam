/**
 * @file photo_saver.c
 *
 * Photo saving implementation - saves as JPEG using libjpeg
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <errno.h>

#include <jpeglib.h>

#include "photo_saver.h"
#include "app_config.h"
#include "simulator_disk.h"

static struct {
    char output_dir[256];
    photo_save_cb_t callback;
    void * user_data;
    int photo_count;
} photo_ctx = {
    .output_dir = "./photo/",
    .callback = NULL,
    .user_data = NULL,
    .photo_count = 0
};

int photo_saver_init(const char * output_dir)
{
    if(output_dir) {
        strncpy(photo_ctx.output_dir, output_dir, sizeof(photo_ctx.output_dir) - 1);
        photo_ctx.output_dir[sizeof(photo_ctx.output_dir) - 1] = '\0';
    }

    struct stat st = {0};
    if(stat(photo_ctx.output_dir, &st) == -1) {
        if(mkdir(photo_ctx.output_dir, 0755) < 0) {
            perror("Cannot create photo directory");
            return -1;
        }
    }

    photo_ctx.photo_count = 0;
    return 0;
}

void photo_saver_deinit(void)
{
    photo_ctx.callback = NULL;
    photo_ctx.user_data = NULL;
}

void photo_saver_set_callback(photo_save_cb_t cb, void * user_data)
{
    photo_ctx.callback = cb;
    photo_ctx.user_data = user_data;
}

int photo_save_frame(camera_frame_t * frame)
{
    char filename[512];
    const char *disk = simulator_media_disk();
    time_t now = time(NULL);
    struct tm * t = localtime(&now);
    if(!t || simulator_prepare_photo_dir(disk) < 0) return -1;
    snprintf(photo_ctx.output_dir, sizeof(photo_ctx.output_dir), "%s/photo/", disk);

    snprintf(filename, sizeof(filename), "%sIMG_%04d%02d%02d_%02d%02d%02d_%04d.jpg",
        photo_ctx.output_dir,
        t->tm_year + 1900, t->tm_mon + 1, t->tm_mday,
        t->tm_hour, t->tm_min, t->tm_sec,
        photo_ctx.photo_count++);

    return photo_save_frame_with_name(frame, filename);
}

int photo_save_frame_with_name(camera_frame_t * frame, const char * filename)
{
    FILE * fp;
    photo_save_event_t event;

    if(!frame || !frame->data || !filename) {
        return -1;
    }

    fp = fopen(filename, "wb");
    if(!fp) {
        perror("Cannot open file for writing");
        return -1;
    }

    struct jpeg_compress_struct cinfo;
    struct jpeg_error_mgr jerr;
    cinfo.err = jpeg_std_error(&jerr);
    jpeg_create_compress(&cinfo);
    jpeg_stdio_dest(&cinfo, fp);

    cinfo.image_width = frame->width;
    cinfo.image_height = frame->height;
    cinfo.input_components = 3;
    cinfo.in_color_space = JCS_RGB;

    jpeg_set_defaults(&cinfo);
    static const int quality[JPEG_QUALITY_COUNT] = {
        [JPEG_QUALITY_LOW] = 75, [JPEG_QUALITY_NORMAL] = 90, [JPEG_QUALITY_HIGH] = 95
    };
    jpeg_set_quality(&cinfo, quality[app_jpeg_quality(app_config.jpeg_quality)], TRUE);
    jpeg_start_compress(&cinfo, TRUE);

    uint8_t * row_buf = malloc(frame->width * 3);
    if(!row_buf) {
        jpeg_destroy_compress(&cinfo);
        fclose(fp);
        return -1;
    }

    JSAMPROW row_pointer[1];
    while(cinfo.next_scanline < cinfo.image_height) {
        uint8_t * src = frame->data + cinfo.next_scanline * frame->width * 3;
        for(int x = 0; x < (int)cinfo.image_width; x++) {
            row_buf[x * 3 + 0] = src[x * 3 + 2];
            row_buf[x * 3 + 1] = src[x * 3 + 1];
            row_buf[x * 3 + 2] = src[x * 3 + 0];
        }
        row_pointer[0] = row_buf;
        jpeg_write_scanlines(&cinfo, row_pointer, 1);
    }
    free(row_buf);

    jpeg_finish_compress(&cinfo);
    jpeg_destroy_compress(&cinfo);
    fclose(fp);

    if(photo_ctx.callback) {
        event.filename = filename;
        event.frame = frame;
        event.success = true;
        photo_ctx.callback(&event, photo_ctx.user_data);
    }

    return 0;
}

const char * photo_saver_get_output_dir(void)
{
    return photo_ctx.output_dir;
}
