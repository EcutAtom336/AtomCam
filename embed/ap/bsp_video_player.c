#include "bsp_video_player.h"
#include "app_config.h"
#include "bsp_storage.h"
#include "video_audio.h"
#include "video_file.h"
#include "photo_jpeg.h"
#include "photo_pixels.h"
#include "storage.h"
#include <os/mem.h>
#include <os/os.h>
#include <string.h>

struct bsp_video_player {
    char path[BSP_STORAGE_PHOTO_PATH_SIZE];
    unsigned width, height, volume;
    bool audio;
    beken_semaphore_t wake, joined;
    /* Only exchange pointers and control state under the SMP lock. */
    unsigned generation, position, duration;
    bool paused, eof, failed, quit;
    uint16_t *buffers, *ready, *display;
};

static bool decode_picture(mp4_t *mp4, unsigned index, bsp_video_player *p, uint16_t *pixels)
{
    uint32_t size;
    if (MP4_set_video_read_index(mp4, index, &size) || !size || size > PHOTO_JPEG_MAX_BYTES)
        return false;
    frame_buffer_t *jpeg = frame_buffer_encode_malloc(size + PHOTO_JPEG_PADDING);
    if (!jpeg) return false;
    frame_buffer_t *yuv = NULL;
    jpeg->length = size;
    if (MP4_read_next_video_sample(mp4, jpeg->frame, size) == size && atomcam_storage_acquire()) {
        /* Serialize the hardware decoder against outstanding gallery jobs. */
        yuv = photo_jpeg_decode(jpeg);
        atomcam_storage_release();
    }
    frame_buffer_encode_free(jpeg);
    if (!yuv) return false;
    unsigned w = p->width, h = p->height;
    if (w * yuv->height > h * yuv->width) w = h * yuv->width / yuv->height;
    else h = w * yuv->height / yuv->width;
    if (w != p->width || h != p->height) memset(pixels, 0, p->width * p->height * 2);
    for (unsigned y = 0; y < h; ++y) {
        const uint8_t *src = yuv->frame + (y * yuv->height / h) * yuv->width * 2;
        uint16_t *dst = pixels + (y + (p->height - h) / 2) * p->width + (p->width - w) / 2;
        for (unsigned x = 0; x < w; ++x) dst[x] = jpeg_pixel(src, x * yuv->width / w);
    }
    frame_buffer_display_free(yuv);
    return true;
}

static bool play_audio(mp4_t *mp4, unsigned index, uint8_t *aac)
{
    uint32_t size;
    return !MP4_set_audio_read_index(mp4, index, &size) && size && size <= VIDEO_AAC_BYTES &&
           MP4_read_next_audio_sample(mp4, aac, size) == size && video_speaker_write(aac, size);
}

static bool play(bsp_video_player *p, mp4_t *mp4)
{
    unsigned frames = MP4_video_frames(mp4), samples = MP4_audio_samples(mp4);
    double fps = MP4_video_frame_rate(mp4);
    if (!MP4_has_index(mp4) || MP4_video_codec(mp4) != MP4_CODEC_MJPEG || !frames ||
        !(fps >= 1 && fps <= 120) || frames / fps > 86400) return false;
    if (p->audio && (!samples || MP4_audio_format(mp4) != MP4_CODEC_AAC ||
        MP4_audio_rate(mp4) != 16000 || MP4_audio_channels(mp4) != 1)) return false;
    unsigned duration = (unsigned)(frames * 1000.0 / fps + 0.5);
    uint32_t irq = rtos_enter_critical();
    p->duration = duration;
    rtos_exit_critical(irq);

    uint8_t aac[VIDEO_AAC_BYTES];
    unsigned area = p->width * p->height;
    p->buffers = psram_malloc(3 * area * sizeof(*p->buffers));
    if (!p->buffers) return false;
    bool speaker = false, ok = true;
    unsigned session = 0, last = UINT32_MAX;
    uint32_t due = 0;
    while (ok) {
        irq = rtos_enter_critical();
        unsigned generation = p->generation, pos = p->position;
        bool paused = p->paused, quit = p->quit;
        /* Poll can only promote ready to display. The third slot stays
         * private to this worker until the next publish. */
        uint16_t *back = p->buffers;
        while (back == p->ready || back == p->display) back += area;
        rtos_exit_critical(irq);
        if (quit) break;
        bool reset = generation != session;
        if (reset || paused) {
            if (speaker) video_speaker_close();
            speaker = false;
            if (paused && !reset) {
                (void)rtos_get_semaphore(&p->wake, BEKEN_WAIT_FOREVER);
                continue;
            }
            session = generation;
            last = UINT32_MAX;
            due = rtos_get_time();
        }
        if (pos >= duration) {
            if (speaker) video_speaker_drain();
            irq = rtos_enter_critical();
            if (p->generation == session) p->eof = p->paused = true;
            rtos_exit_critical(irq);
            continue;
        }
        unsigned sample = pos / VIDEO_SAMPLE_MS;
        if (speaker && sample >= samples) {
            video_speaker_drain();
            video_speaker_close();
            speaker = false;
            due = rtos_get_time();
        }
        if (!paused && p->audio && sample < samples && !speaker) {
            speaker = video_speaker_open(p->volume);
            if (!speaker) { ok = false; break; }
            due = rtos_get_time();
        }
        int32_t wait = (int32_t)(due - rtos_get_time());
        /* The speaker ring provides backpressure. Start the next read
         * immediately, rather than waiting for the DAC to run dry. */
        if (!paused && !speaker && wait > 0) {
            (void)rtos_get_semaphore(&p->wake, wait);
            continue;
        }
        /* Keep feeding the DAC even if a slow JPEG costs us a display slot.
         * Seek both tracks from the same media clock, never from UI ticks. */
        unsigned index = (unsigned)(pos * fps / 1000.0);
        if (index >= frames) index = frames - 1;
        bool late = wait <= -(int32_t)VIDEO_SAMPLE_MS;
        if (late) due = rtos_get_time();
        bool picture = last != index && (reset || !late);
        if (picture) {
            if (!decode_picture(mp4, index, p, back)) { ok = false; break; }
            last = index;
        }
        irq = rtos_enter_critical();
        bool stale = session != p->generation || p->quit;
        rtos_exit_critical(irq);
        if (stale) continue;
        if (speaker && !play_audio(mp4, sample, aac)) { ok = false; break; }
        due += VIDEO_SAMPLE_MS;
        /* Don't present a picture while its audio is still waiting for
         * space in the speaker ring. Pause/seek may have arrived meanwhile. */
        irq = rtos_enter_critical();
        if (session == p->generation && !p->quit) {
            if (picture) p->ready = back;
            if (!paused) {
                unsigned next = (sample + 1) * VIDEO_SAMPLE_MS;
                p->position = next < duration ? next : duration;
            }
        }
        rtos_exit_critical(irq);
    }
    if (speaker) video_speaker_close();
    return ok;
}

static void player_worker(beken_thread_arg_t arg)
{
    bsp_video_player *p = arg;
    mp4_t *mp4 = video_file_open(p->path);
    bool ok = mp4 && play(p, mp4);
    if (mp4) video_file_close(mp4, false);
    uint32_t irq = rtos_enter_critical();
    p->failed = !ok;
    p->paused = true;
    rtos_exit_critical(irq);
    rtos_set_semaphore(&p->joined);
    rtos_delete_thread(NULL);
}

bsp_video_player *bsp_video_player_open(const char *path, int width, int height, int audio)
{
    if (!path || strlen(path) >= BSP_STORAGE_PHOTO_PATH_SIZE ||
        width <= 0 || height <= 0 || width > 320 || height > 320) return NULL;
    bsp_video_player *p = os_zalloc(sizeof(*p));
    if (!p) return NULL;
    strcpy(p->path, path);
    p->width = width;
    p->height = height;
    p->volume = app_config.volume < 0 ? 0 : app_config.volume > 100 ? 100 : app_config.volume;
    p->audio = audio && p->volume;
    p->paused = true;
    p->generation = 1;
    if (rtos_init_semaphore_ex(&p->wake, 1, 0) != BK_OK ||
        rtos_init_semaphore_ex(&p->joined, 1, 0) != BK_OK ||
        rtos_create_thread(NULL, BEKEN_APPLICATION_PRIORITY, "video_play", player_worker,
                           12288, p) != BK_OK) {
        if (p->wake) rtos_deinit_semaphore(&p->wake);
        if (p->joined) rtos_deinit_semaphore(&p->joined);
        os_free(p);
        return NULL;
    }
    return p;
}

int bsp_video_player_poll(bsp_video_player *p, bsp_video_player_frame *frame)
{
    if (!p || !frame) return BSP_VIDEO_PLAYER_ERROR;
    uint32_t irq = rtos_enter_critical();
    bool failed = p->failed, eof = p->eof;
    uint16_t *pixels = p->ready;
    p->ready = NULL;
    if (pixels) p->display = pixels;
    rtos_exit_critical(irq);
    if (pixels) {
        *frame = (bsp_video_player_frame){pixels, p->width, p->height, p->width * 2};
        return BSP_VIDEO_PLAYER_FRAME;
    }
    return failed ? BSP_VIDEO_PLAYER_ERROR : eof ? BSP_VIDEO_PLAYER_EOF : BSP_VIDEO_PLAYER_AGAIN;
}

static int control(bsp_video_player *p, int pause, int32_t delta)
{
    if (!p) return -1;
    uint32_t irq = rtos_enter_critical();
    if (p->failed) { rtos_exit_critical(irq); return -1; }
    if (pause < 0) {
        int64_t target = (int64_t)p->position + delta;
        p->position = target <= 0 ? 0 : target >= p->duration ? p->duration : (unsigned)target;
        p->position -= p->position % VIDEO_SAMPLE_MS;
    } else {
        if (!pause && p->eof) p->position = 0;
        p->paused = pause;
    }
    p->eof = false;
    ++p->generation;
    p->ready = NULL;
    rtos_exit_critical(irq);
    rtos_set_semaphore(&p->wake);
    return 0;
}

int bsp_video_player_pause(bsp_video_player *p, int paused)
{
    return control(p, !!paused, 0);
}

int bsp_video_player_seek(bsp_video_player *p, double seconds)
{
    if (!(seconds >= -86400 && seconds <= 86400)) return -1;
    return control(p, -1, (int32_t)(seconds * 1000));
}

int bsp_video_player_get_status(bsp_video_player *p, double *duration, double *position, int *paused)
{
    if (!p) return -1;
    uint32_t irq = rtos_enter_critical();
    unsigned length = p->duration, pos = p->position;
    if (paused) *paused = p->paused;
    rtos_exit_critical(irq);
    if (duration) *duration = length ? length / 1000.0 : -1;
    if (position) *position = pos / 1000.0;
    return 0;
}

void bsp_video_player_close(bsp_video_player *p)
{
    if (!p) return;
    uint32_t irq = rtos_enter_critical();
    p->quit = true;
    rtos_exit_critical(irq);
    rtos_set_semaphore(&p->wake);
    rtos_get_semaphore(&p->joined, BEKEN_WAIT_FOREVER);
    rtos_deinit_semaphore(&p->wake);
    rtos_deinit_semaphore(&p->joined);
    if (p->buffers) psram_free(p->buffers);
    os_free(p);
}
