#include "bsp_audio.h"
#include "storage.h"
#include <components/system.h>
#include <driver/gpio.h>
#include "gpio_driver.h"
#include <components/bk_audio_player/bk_audio_player.h>
#include <components/bk_audio_player/plugins/decoders/bk_audio_player_mp3_decoder.h>
#include <components/bk_audio_player/plugins/decoders/bk_audio_player_ogg_decoder.h>
#include <components/bk_audio_player/plugins/decoders/bk_audio_player_wav_decoder.h>
#include <components/bk_audio_player/plugins/decoders/bk_audio_player_flac_decoder.h>
#include <components/bk_audio_player/plugins/sinks/bk_audio_player_onboard_speaker_sink.h>
#include "player_osal.h"
#include "source_api.h"
#include "codec_api.h"
#include "play_sm.h"
#include "sink_api.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

static bk_audio_player_handle_t player;
static atomic_bool active;
static atomic_int elapsed, duration, requested_volume;
static bk_audio_player_sink_ops_t speaker_ops;
static bool paused;

static int compare_paths(const void *a, const void *b)
{
    return strcmp(a, b);
}

int bsp_audio_list(char paths[][BSP_AUDIO_PATH_SIZE], size_t capacity)
{
    if (!capacity) return 0;
    if (!paths || !atomcam_storage_acquire()) return -1;
    const char *root = atomcam_storage_volume(ATOMCAM_STORAGE_EXTERNAL_DRIVE, NULL) == ATOMCAM_VOLUME_MOUNTED
                     ? ATOMCAM_STORAGE_EXTERNAL "/music" : ATOMCAM_STORAGE_INTERNAL "/music";
    DIR dir;
    FILINFO info;
    size_t count = 0;
    FRESULT rc = f_opendir(&dir, root);
    if (rc == FR_OK) {
        while (count < capacity && count < BSP_AUDIO_MAX_TRACKS) {
            rc = f_readdir(&dir, &info);
            if (rc != FR_OK || !info.fname[0]) break;
            if ((info.fattrib & AM_DIR) || !bsp_audio_supported(info.fname)) continue;
            int n = snprintf(paths[count], BSP_AUDIO_PATH_SIZE, "%s/%s", root, info.fname);
            if (n > 0 && n < BSP_AUDIO_PATH_SIZE) ++count;
        }
        f_closedir(&dir);
    }
    atomcam_storage_release();
    if (rc != FR_OK && rc != FR_NO_PATH) return -1;
    qsort(paths, count, sizeof(paths[0]), compare_paths);
    return (int)count;
}

/* The SDK's file source uses VFS, not the two FatFs volumes mounted by AtomCam.
 * The player owns the source allocation after a successful open. */
typedef struct {
    FIL file;
    int codec;
} track_t;

static int track_open(char *path, bk_audio_player_source_t **out)
{
    if (!bsp_audio_supported(path)) return AUDIO_PLAYER_INVALID;
    bk_audio_player_source_t *source = audio_source_new(sizeof(track_t));
    if (!source) return AUDIO_PLAYER_NO_MEM;
    track_t *track = source->source_priv;
    track->codec = audio_codec_get_type(strrchr(path, '.'));
    if (atomcam_storage_acquire()) {
        FRESULT rc = f_open(&track->file, path, FA_READ);
        /* The SDK uses signed 32-bit byte offsets for decoding and seeking. */
        if (rc == FR_OK && f_size(&track->file) > INT32_MAX) {
            f_close(&track->file);
            rc = FR_INVALID_PARAMETER;
        }
        atomcam_storage_release();
        if (rc == FR_OK) {
            *out = source;
            return AUDIO_PLAYER_OK;
        }
    }
    player_free(source);
    return AUDIO_PLAYER_ERR;
}

static int track_close(bk_audio_player_source_t *source)
{
    track_t *track = source->source_priv;
    if (!atomcam_storage_acquire()) return AUDIO_PLAYER_ERR;
    FRESULT rc = f_close(&track->file);
    atomcam_storage_release();
    return rc == FR_OK ? AUDIO_PLAYER_OK : AUDIO_PLAYER_ERR;
}

static int track_codec(bk_audio_player_source_t *source)
{
    return ((track_t *)source->source_priv)->codec;
}

static uint32_t track_size(bk_audio_player_source_t *source)
{
    track_t *track = source->source_priv;
    return f_size(&track->file);
}

static int track_read(bk_audio_player_source_t *source, char *data, int len)
{
    track_t *track = source->source_priv;
    UINT got = 0;
    if (len < 0 || !atomcam_storage_acquire()) return -1;
    FRESULT rc = f_read(&track->file, data, len, &got);
    atomcam_storage_release();
    return rc == FR_OK ? (int)got : -1;
}

static int track_seek(bk_audio_player_source_t *source, int offset, uint32_t whence)
{
    track_t *track = source->source_priv;
    int64_t pos = offset;
    if (whence == SEEK_CUR) pos += f_tell(&track->file);
    else if (whence == SEEK_END) pos += f_size(&track->file);
    else if (whence != SEEK_SET) return AUDIO_PLAYER_INVALID;
    if (pos < 0 || pos > (int64_t)f_size(&track->file) || !atomcam_storage_acquire())
        return AUDIO_PLAYER_ERR;
    FRESULT rc = f_lseek(&track->file, pos);
    atomcam_storage_release();
    return rc == FR_OK ? AUDIO_PLAYER_OK : AUDIO_PLAYER_ERR;
}

static const bk_audio_player_source_ops_t source_ops = {
    .open = track_open, .close = track_close, .read = track_read, .seek = track_seek,
    .get_codec_type = track_codec, .get_total_bytes = track_size,
};

/* Run gain changes on the worker: the SDK volume setter dereferences the
 * live sink and cannot safely run before open or concurrently with EOF. */
static int speaker_write(bk_audio_player_sink_t *sink, char *data, int len)
{
    int volume = requested_volume;
    if (volume != bk_audio_player_get_volume(player)) {
        if (!volume) bk_gpio_set_output_low(GPIO_7);
        bk_audio_player_set_volume(player, volume);
        if (volume) bk_gpio_set_output_high(GPIO_7);
    }
    if (!duration) {
        double ms = play_sm_get_total_time(player);
        if (ms > 0 && ms < INT32_MAX) duration = (int)ms;
        else duration = -1;
    }
    /* Only the differential left output is wired to the speaker. Keep the
     * stereo frame width so the SDK's byte-based playback clock stays valid. */
    if (sink->info.nChans == 2 && sink->info.bitsPerSample == 16) {
        int16_t *pcm = (int16_t *)data;
        for (int i = 0; i + 1 < len / 2; i += 2)
            pcm[i] = ((int)pcm[i] + pcm[i + 1]) / 2;
    }
    return bk_audio_player_get_onboard_speaker_sink_ops()->write(sink, data, len);
}

/* Only the decoder worker may inspect the live codec. Publish integers to LVGL. */
static void player_event(audio_player_event_type_t event, void *data, void *args)
{
    (void)args;
    switch (event) {
    case AUDIO_PLAYER_EVENT_SONG_START:
        active = true;
        if (bk_audio_player_get_volume(player)) bk_gpio_set_output_high(GPIO_7);
        break;
    case AUDIO_PLAYER_EVENT_SONG_TICK:
        elapsed = *(int *)data;
        break;
    case AUDIO_PLAYER_EVENT_SONG_FAILURE:
    case AUDIO_PLAYER_EVENT_SONG_FINISH:
        bk_gpio_set_output_low(GPIO_7);
        active = false;
        break;
    default: break;
    }
}

void bsp_audio_stop(void)
{
    if (!player) return;
    bk_gpio_set_output_low(GPIO_7);
    bk_audio_player_stop(player);
    bk_audio_player_delete(player);
    /* A pending gain change may have run before the worker stopped. */
    bk_gpio_set_output_low(GPIO_7);
    player = NULL;
    active = paused = false;
    elapsed = duration = 0;
}

int bsp_audio_play(const char *path, int volume)
{
    if (!path || !bsp_audio_supported(path) || volume < 0 || volume > 100) return -1;
    bsp_audio_stop();
    /* GPIO7 switches both the amplifier and its 5 V boost converter. */
    if (gpio_dev_unmap(GPIO_7) != BK_OK || bk_gpio_enable_output(GPIO_7) != BK_OK ||
        bk_gpio_set_output_low(GPIO_7) != BK_OK) return -1;
    bk_audio_player_cfg_t cfg = DEFAULT_AUDIO_PLAYER_CONFIG();
    cfg.event_handler = player_event;
    bk_audio_player_handle_t handle = NULL;
    if (bk_audio_player_new(&handle, &cfg) != AUDIO_PLAYER_OK) return -1;
    player = handle;
    requested_volume = volume;
    player->spk_gain = volume;
    speaker_ops = *bk_audio_player_get_onboard_speaker_sink_ops();
    speaker_ops.write = speaker_write;
    if (bk_audio_player_register_source(player, &source_ops) ||
        bk_audio_player_register_sink(player, &speaker_ops) ||
        bk_audio_player_register_decoder(player, bk_audio_player_get_mp3_decoder_ops()) ||
        bk_audio_player_register_decoder(player, bk_audio_player_get_ogg_decoder_ops()) ||
        bk_audio_player_register_decoder(player, bk_audio_player_get_wav_decoder_ops()) ||
        bk_audio_player_register_decoder(player, bk_audio_player_get_flac_decoder_ops()) ||
        bk_audio_player_set_play_mode(player, AUDIO_PLAYER_MODE_ONE_SONG) ||
        bk_audio_player_add_music(player, (char *)path, (char *)path) ||
        bk_audio_player_start(player)) {
        bsp_audio_stop();
        return -1;
    }
    return 0;
}

int bsp_audio_pause(bool pause)
{
    if (!active) return -1;
    if (pause == paused) return 0;
    if (pause ? bk_audio_player_pause(player) : bk_audio_player_resume(player)) return -1;
    paused = pause;
    return 0;
}

int bsp_audio_set_volume(int volume)
{
    if (!active || volume < 0 || volume > 100) return -1;
    requested_volume = volume;
    return 0;
}

int bsp_audio_seek(int seconds)
{
    if (!active) return -1;
    int64_t target = (int64_t)elapsed + seconds;
    if (target < 0) target = 0;
    if (duration > 0 && target > duration / 1000) target = duration / 1000;
    if (target > INT32_MAX / 1000) return -1;
    return bk_audio_player_seek(player, (int)target) == AUDIO_PLAYER_OK ? 0 : -1;
}

bool bsp_audio_get_progress(double *pos, double *dur)
{
    if (!active || !pos || !dur) return false;
    *pos = elapsed;
    *dur = duration > 0 ? duration / 1000.0 : 0;
    return true;
}

bool bsp_audio_is_playing(void)
{
    return active;
}
