/**
 * @file camera.c
 *
 * V4L2 camera implementation with YUYV support
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <setjmp.h>
#include <jpeglib.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <linux/videodev2.h>

#include <lvgl.h>
#include "camera.h"

#define CAMERA_BUFFER_COUNT 4

typedef struct {
    void * start;
    size_t length;
} camera_buffer_t;

static struct {
    int fd;
    int width;
    int height;
    uint32_t pixelformat;
    uint32_t bytesperline;
    camera_buffer_t buffers[CAMERA_BUFFER_COUNT];
    int buffer_count;
    bool streaming;
    camera_frame_cb_t frame_cb;
    void * user_data;
} camera_ctx = {
    .fd = -1,
    .width = 0,
    .height = 0,
    .pixelformat = 0,
    .bytesperline = 0,
    .buffer_count = 0,
    .streaming = false,
    .frame_cb = NULL,
    .user_data = NULL
};

static int xioctl(int fd, unsigned long request, void * arg)
{
    int r;
    do {
        r = ioctl(fd, request, arg);
    } while(r == -1 && errno == EINTR);
    return r;
}

static void yuyv_to_rgb24(const uint8_t * yuyv, uint8_t * rgb, int width, int height,
                           uint32_t src_stride, uint32_t dst_stride)
{
    int i, j;
    for(j = 0; j < height; j++) {
        const uint8_t * row = yuyv + (size_t)j * src_stride;
        uint8_t * rgb_row = rgb + (size_t)j * dst_stride;
        for(i = 0; i < width; i += 2) {
            int y0 = row[i * 2 + 0];
            int u  = row[i * 2 + 1] - 128;
            int y1 = row[i * 2 + 2];
            int v  = row[i * 2 + 3] - 128;

            int r0 = y0 + ((1436 * v) >> 10);
            int g0 = y0 - ((352 * u + 731 * v) >> 10);
            int b0 = y0 + ((1814 * u) >> 10);

            int r1 = y1 + ((1436 * v) >> 10);
            int g1 = y1 - ((352 * u + 731 * v) >> 10);
            int b1 = y1 + ((1814 * u) >> 10);

            r0 = r0 < 0 ? 0 : (r0 > 255 ? 255 : r0);
            g0 = g0 < 0 ? 0 : (g0 > 255 ? 255 : g0);
            b0 = b0 < 0 ? 0 : (b0 > 255 ? 255 : b0);
            r1 = r1 < 0 ? 0 : (r1 > 255 ? 255 : r1);
            g1 = g1 < 0 ? 0 : (g1 > 255 ? 255 : g1);
            b1 = b1 < 0 ? 0 : (b1 > 255 ? 255 : b1);

            rgb_row[i * 3 + 0] = b0;
            rgb_row[i * 3 + 1] = g0;
            rgb_row[i * 3 + 2] = r0;
            rgb_row[(i + 1) * 3 + 0] = b1;
            rgb_row[(i + 1) * 3 + 1] = g1;
            rgb_row[(i + 1) * 3 + 2] = r1;
        }
    }
}

/* A zero requested size selects the largest advertised size for each format.
 * Enumeration is optional in V4L2; retain the conservative fallback on failure. */
static void max_frame_size(int fd, uint32_t pixel_format, uint32_t * width, uint32_t * height)
{
    struct v4l2_frmsizeenum size = {0};
    uint64_t best = 0;
    size.pixel_format = pixel_format;
    for(size.index = 0; size.index < 4096; size.index++) {
        if(xioctl(fd, VIDIOC_ENUM_FRAMESIZES, &size) < 0) break;
        uint32_t w, h;
        if(size.type == V4L2_FRMSIZE_TYPE_DISCRETE) {
            w = size.discrete.width;
            h = size.discrete.height;
        } else if(size.type == V4L2_FRMSIZE_TYPE_STEPWISE ||
                  size.type == V4L2_FRMSIZE_TYPE_CONTINUOUS) {
            const struct v4l2_frmsize_stepwise * s = &size.stepwise;
            if(!s->min_width || !s->min_height || s->max_width < s->min_width ||
               s->max_height < s->min_height) break;
            w = s->max_width;
            h = s->max_height;
            if(size.type == V4L2_FRMSIZE_TYPE_STEPWISE) {
                if(!s->step_width || !s->step_height) break;
                w = s->min_width + (w - s->min_width) / s->step_width * s->step_width;
                h = s->min_height + (h - s->min_height) / s->step_height * s->step_height;
            }
        } else break;
        if(w && h && w <= INT_MAX && h <= INT_MAX && (uint64_t)w * h > best) {
            best = (uint64_t)w * h;
            *width = w;
            *height = h;
        }
        if(size.type != V4L2_FRMSIZE_TYPE_DISCRETE) break;
    }
}

int camera_init(const char * device, int width, int height)
{
    struct v4l2_capability cap;
    struct v4l2_format fmt;
    struct v4l2_requestbuffers req;
    unsigned int i;

    if(camera_ctx.fd >= 0) {
        return -1;
    }

    camera_ctx.fd = open(device, O_RDWR | O_NONBLOCK, 0);
    if(camera_ctx.fd < 0) {
        perror("Cannot open camera device");
        return -1;
    }

    if(xioctl(camera_ctx.fd, VIDIOC_QUERYCAP, &cap) < 0) {
        perror("VIDIOC_QUERYCAP");
        close(camera_ctx.fd);
        camera_ctx.fd = -1;
        return -1;
    }

    uint32_t capabilities = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps : cap.capabilities;
    if(!(capabilities & V4L2_CAP_VIDEO_CAPTURE)) {
        fprintf(stderr, "Device does not support video capture\n");
        close(camera_ctx.fd);
        camera_ctx.fd = -1;
        return -1;
    }

    if(!(capabilities & V4L2_CAP_STREAMING)) {
        fprintf(stderr, "Device does not support streaming\n");
        close(camera_ctx.fd);
        camera_ctx.fd = -1;
        return -1;
    }

    struct candidate { uint32_t format, w, h; } candidates[] = {
        {V4L2_PIX_FMT_MJPEG, 0, 0}, {V4L2_PIX_FMT_YUYV, 0, 0}, {V4L2_PIX_FMT_RGB24, 0, 0}
    };
    const unsigned count = sizeof(candidates) / sizeof(candidates[0]);
    for(i = 0; i < count; i++) {
        if(width <= 0 || height <= 0)
            max_frame_size(camera_ctx.fd, candidates[i].format, &candidates[i].w, &candidates[i].h);
        else { candidates[i].w = width; candidates[i].h = height; }
    }
    for(i = 0; i < count; i++) for(unsigned j = i + 1; j < count; j++) {
        if((uint64_t)candidates[j].w * candidates[j].h > (uint64_t)candidates[i].w * candidates[i].h) {
            struct candidate tmp = candidates[i]; candidates[i] = candidates[j]; candidates[j] = tmp;
        }
    }
    bool format_ok = false;
    for(i = 0; i < count; i++) {
        uint32_t w = candidates[i].w ? candidates[i].w : 320;
        uint32_t h = candidates[i].h ? candidates[i].h : 240;
        memset(&fmt, 0, sizeof(fmt));
        fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        fmt.fmt.pix.width = w;
        fmt.fmt.pix.height = h;
        fmt.fmt.pix.pixelformat = candidates[i].format;
        fmt.fmt.pix.field = V4L2_FIELD_NONE;
        if(xioctl(camera_ctx.fd, VIDIOC_S_FMT, &fmt) == 0 &&
           fmt.fmt.pix.pixelformat == candidates[i].format) {
            format_ok = true;
            break;
        }
    }
    uint32_t w = fmt.fmt.pix.width, h = fmt.fmt.pix.height;
    uint32_t bpp = fmt.fmt.pix.pixelformat == V4L2_PIX_FMT_YUYV ? 2 : 3;
    if(!format_ok || !w || !h || w > INT_MAX || h > INT_MAX ||
       w > INT_MAX / 3 || (fmt.fmt.pix.pixelformat == V4L2_PIX_FMT_YUYV && (w & 1)) ||
       (fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_MJPEG && fmt.fmt.pix.bytesperline && fmt.fmt.pix.bytesperline < w * bpp) ||
       (size_t)w > SIZE_MAX / 3 / h) {
        fprintf(stderr, "Unsupported camera format or dimensions\n");
        close(camera_ctx.fd);
        camera_ctx.fd = -1;
        return -1;
    }

    camera_ctx.width = fmt.fmt.pix.width;
    camera_ctx.height = fmt.fmt.pix.height;
    camera_ctx.pixelformat = fmt.fmt.pix.pixelformat;
    camera_ctx.bytesperline = fmt.fmt.pix.bytesperline;

    if(camera_ctx.pixelformat == V4L2_PIX_FMT_MJPEG) {
        LV_LOG_USER("Camera format: MJPEG %dx%d", camera_ctx.width, camera_ctx.height);
    } else if(camera_ctx.pixelformat == V4L2_PIX_FMT_YUYV) {
        LV_LOG_USER("Camera format: YUYV %dx%d", camera_ctx.width, camera_ctx.height);
    } else if(camera_ctx.pixelformat == V4L2_PIX_FMT_RGB24) {
        LV_LOG_USER("Camera format: RGB24 %dx%d", camera_ctx.width, camera_ctx.height);
    } else {
        LV_LOG_WARN("Camera format: unknown (0x%08x) %dx%d",
                    camera_ctx.pixelformat, camera_ctx.width, camera_ctx.height);
    }

    memset(&req, 0, sizeof(req));
    req.count = CAMERA_BUFFER_COUNT;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;

    if(xioctl(camera_ctx.fd, VIDIOC_REQBUFS, &req) < 0) {
        perror("VIDIOC_REQBUFS");
        close(camera_ctx.fd);
        camera_ctx.fd = -1;
        return -1;
    }

    if(req.count < 2 || req.count > CAMERA_BUFFER_COUNT) {
        fprintf(stderr, "Insufficient buffer memory\n");
        close(camera_ctx.fd);
        camera_ctx.fd = -1;
        return -1;
    }

    for(i = 0; i < req.count; i++) {
        struct v4l2_buffer buf;
        memset(&buf, 0, sizeof(buf));
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;

        if(xioctl(camera_ctx.fd, VIDIOC_QUERYBUF, &buf) < 0) {
            perror("VIDIOC_QUERYBUF");
            goto cleanup;
        }

        camera_ctx.buffers[i].length = buf.length;
        camera_ctx.buffers[i].start = mmap(NULL, buf.length,
            PROT_READ | PROT_WRITE, MAP_SHARED,
            camera_ctx.fd, buf.m.offset);

        if(camera_ctx.buffers[i].start == MAP_FAILED) {
            perror("mmap");
            goto cleanup;
        }
        camera_ctx.buffer_count++;
    }

    return 0;

cleanup:
    for(i = 0; i < (unsigned int)camera_ctx.buffer_count; i++) {
        munmap(camera_ctx.buffers[i].start, camera_ctx.buffers[i].length);
    }
    close(camera_ctx.fd);
    camera_ctx.fd = -1;
    camera_ctx.buffer_count = 0;
    return -1;
}

void camera_deinit(void)
{
    unsigned int i;

    if(camera_ctx.streaming) {
        camera_stop();
    }

    for(i = 0; i < (unsigned int)camera_ctx.buffer_count; i++) {
        munmap(camera_ctx.buffers[i].start, camera_ctx.buffers[i].length);
    }

    if(camera_ctx.fd >= 0) {
        close(camera_ctx.fd);
        camera_ctx.fd = -1;
    }

    camera_ctx.buffer_count = 0;
}

int camera_start(camera_frame_cb_t cb, void * user_data)
{
    unsigned int i;
    enum v4l2_buf_type type;

    if(camera_ctx.fd < 0) {
        return -1;
    }

    for(i = 0; i < (unsigned int)camera_ctx.buffer_count; i++) {
        struct v4l2_buffer buf;
        memset(&buf, 0, sizeof(buf));
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;

        if(xioctl(camera_ctx.fd, VIDIOC_QBUF, &buf) < 0) {
            perror("VIDIOC_QBUF");
            return -1;
        }
    }

    type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if(xioctl(camera_ctx.fd, VIDIOC_STREAMON, &type) < 0) {
        perror("VIDIOC_STREAMON");
        return -1;
    }

    camera_ctx.streaming = true;
    camera_ctx.frame_cb = cb;
    camera_ctx.user_data = user_data;

    return 0;
}

void camera_stop(void)
{
    enum v4l2_buf_type type;

    if(!camera_ctx.streaming) {
        return;
    }

    type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    xioctl(camera_ctx.fd, VIDIOC_STREAMOFF, &type);
    camera_ctx.streaming = false;
}

struct jpeg_error { struct jpeg_error_mgr base; jmp_buf jump; };
static void jpeg_failed(j_common_ptr info)
{
    struct jpeg_error * error = (struct jpeg_error *)info->err;
    longjmp(error->jump, 1);
}

static int decode_mjpeg(const uint8_t * data, size_t len, camera_frame_t * frame)
{
    struct jpeg_decompress_struct info = {0};
    struct jpeg_error error;
    info.err = jpeg_std_error(&error.base);
    error.base.error_exit = jpeg_failed;
    if(setjmp(error.jump)) { jpeg_destroy_decompress(&info); return -1; }
    jpeg_create_decompress(&info);
    jpeg_mem_src(&info, data, len);
    jpeg_read_header(&info, TRUE);
    info.out_color_space = JCS_RGB;
    jpeg_start_decompress(&info);
    if(info.output_width != (unsigned)frame->width || info.output_height != (unsigned)frame->height || info.output_components != 3) {
        jpeg_destroy_decompress(&info);
        return -1;
    }
    while(info.output_scanline < info.output_height) {
        uint8_t * row = frame->data + (size_t)info.output_scanline * frame->width * 3;
        JSAMPROW rows[] = {row};
        jpeg_read_scanlines(&info, rows, 1);
        for(int x = 0; x < frame->width; x++) {
            uint8_t tmp = row[x * 3]; row[x * 3] = row[x * 3 + 2]; row[x * 3 + 2] = tmp;
        }
    }
    jpeg_finish_decompress(&info);
    jpeg_destroy_decompress(&info);
    return 0;
}

int camera_capture_frame(camera_frame_t * frame)
{
    struct v4l2_buffer buf;
    fd_set fds;
    struct timeval tv;
    int r;
    unsigned int i;

    if(camera_ctx.fd < 0 || !frame || frame->data) {
        return -1;
    }

    if(!camera_ctx.streaming) {
        for(i = 0; i < (unsigned int)camera_ctx.buffer_count; i++) {
            memset(&buf, 0, sizeof(buf));
            buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            buf.memory = V4L2_MEMORY_MMAP;
            buf.index = i;

            if(xioctl(camera_ctx.fd, VIDIOC_QBUF, &buf) < 0) {
                perror("VIDIOC_QBUF (initial)");
                return -1;
            }
        }

        enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if(xioctl(camera_ctx.fd, VIDIOC_STREAMON, &type) < 0) {
            perror("VIDIOC_STREAMON");
            return -1;
        }
        camera_ctx.streaming = true;
    }

    do {
        FD_ZERO(&fds);
        FD_SET(camera_ctx.fd, &fds);

        tv.tv_sec = 2;
        tv.tv_usec = 0;

        r = select(camera_ctx.fd + 1, &fds, NULL, NULL, &tv);
    } while(r < 0 && errno == EINTR);

    if(r < 0) {
        perror("select");
        return -1;
    }

    if(r == 0) {
        fprintf(stderr, "Camera timeout\n");
        return -1;
    }

    memset(&buf, 0, sizeof(buf));
    buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buf.memory = V4L2_MEMORY_MMAP;

    if(xioctl(camera_ctx.fd, VIDIOC_DQBUF, &buf) < 0) {
        perror("VIDIOC_DQBUF");
        return -1;
    }

    uint32_t row_bytes = (uint32_t)camera_ctx.width *
                         (camera_ctx.pixelformat == V4L2_PIX_FMT_YUYV ? 2u : 3u);
    uint32_t stride = camera_ctx.bytesperline ? camera_ctx.bytesperline : row_bytes;
    if((size_t)(camera_ctx.height - 1) > (SIZE_MAX - row_bytes) / stride) {
        xioctl(camera_ctx.fd, VIDIOC_QBUF, &buf);
        return -1;
    }
    size_t required = (size_t)(camera_ctx.height - 1) * stride + row_bytes;
    if(buf.index >= (unsigned)camera_ctx.buffer_count ||
       buf.bytesused > camera_ctx.buffers[buf.index].length || !buf.bytesused ||
       (camera_ctx.pixelformat != V4L2_PIX_FMT_MJPEG &&
        (required > camera_ctx.buffers[buf.index].length || required > buf.bytesused)) ||
       (buf.flags & V4L2_BUF_FLAG_ERROR)) {
        xioctl(camera_ctx.fd, VIDIOC_QBUF, &buf);
        return -1;
    }
    frame->width = camera_ctx.width;
    frame->height = camera_ctx.height;
    frame->size = (size_t)camera_ctx.width * camera_ctx.height * 3;
    frame->data = malloc(frame->size);

    if(frame->data) {
        if(camera_ctx.pixelformat == V4L2_PIX_FMT_MJPEG) {
            if(decode_mjpeg(camera_ctx.buffers[buf.index].start, buf.bytesused, frame) != 0) {
                free(frame->data);
                frame->data = NULL;
                frame->size = 0;
            }
        } else if(camera_ctx.pixelformat == V4L2_PIX_FMT_YUYV) {
            uint32_t src_stride = camera_ctx.bytesperline ? camera_ctx.bytesperline : (uint32_t)camera_ctx.width * 2;
            yuyv_to_rgb24(camera_ctx.buffers[buf.index].start,
                         frame->data,
                         camera_ctx.width,
                         camera_ctx.height,
                         src_stride,
                         (uint32_t)camera_ctx.width * 3);
        } else if(camera_ctx.pixelformat == V4L2_PIX_FMT_RGB24) {
            uint32_t src_stride = camera_ctx.bytesperline ? camera_ctx.bytesperline : (uint32_t)camera_ctx.width * 3;
            uint32_t dst_stride = (uint32_t)camera_ctx.width * 3;
            for(int y = 0; y < camera_ctx.height; y++) {
                const uint8_t * src_row = (uint8_t *)camera_ctx.buffers[buf.index].start + (size_t)y * src_stride;
                uint8_t * dst_row = frame->data + (size_t)y * dst_stride;
                for(int x = 0; x < camera_ctx.width; x++) {
                    dst_row[x * 3 + 0] = src_row[x * 3 + 2];
                    dst_row[x * 3 + 1] = src_row[x * 3 + 1];
                    dst_row[x * 3 + 2] = src_row[x * 3 + 0];
                }
            }
        } else {
            memset(frame->data, 0x40, frame->size);
        }
    }

    if(xioctl(camera_ctx.fd, VIDIOC_QBUF, &buf) < 0) {
        perror("VIDIOC_QBUF");
    }

    return frame->data ? 0 : -1;
}

void camera_free_frame(camera_frame_t * frame)
{
    if(frame && frame->data) {
        free(frame->data);
        frame->data = NULL;
        frame->size = 0;
    }
}

bool camera_is_ready(void)
{
    return camera_ctx.fd >= 0;
}

int camera_get_width(void)
{
    return camera_ctx.width;
}

int camera_get_height(void)
{
    return camera_ctx.height;
}
