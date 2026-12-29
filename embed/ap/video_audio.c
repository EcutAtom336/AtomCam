#include "video_audio.h"

#include <components/system.h>
#include <components/bk_audio/audio_pipeline/rb_port.h>
#include <components/bk_audio/audio_streams/onboard_mic_stream.h>
#include <components/bk_audio/audio_streams/onboard_speaker_stream.h>
#include <driver/gpio.h>
#include "gpio_driver.h"
#include <modules/aacdec.h>
#include <modules/fdk_aac_enc/aacenc_lib.h>
#include <modules/pm.h>
#include <os/mem.h>
#include <os/os.h>

#define TAG "video_audio"

enum {
    SAMPLE_RATE = 16000,
    FRAME_SAMPLES = 1024,
    PCM_BYTES = FRAME_SAMPLES * sizeof(INT_PCM),
    /* The speaker replaces short DMA blocks with silence. Use four whole
     * 16 ms blocks per access unit, not the SDK's usual 20 ms blocks. */
    DMA_BYTES = PCM_BYTES / 4,
    IO_TIMEOUT_MS = 160,
};

static enum { IDLE, CAPTURE, PLAYBACK } mode;
static audio_element_handle_t device;
static audio_port_handle_t port;
static INT_PCM *pcm;

static HANDLE_AACENCODER encoder;
static MEMORY_TYPE encoder_memory;
static unsigned priming_frames;
static bool flushing, drained;

static HAACDecoder decoder;
static aac_mem_type_t decoder_memory;
static bool enable_amp;

/* Only the hardware end needs a task. Connect its ADK ring port directly to
 * this worker, so both I/O and teardown have explicit, finite waits. */
static bool stop_stream(void)
{
    if (device) {
        audio_element_stop(device);
        if (audio_element_terminate_with_ticks(device, BK_MS_TO_TICKS(500)) != BK_OK) {
            /* The mic task may still be waiting on its DMA semaphore. Never
             * free a live task's element or port; retry before the next open. */
            BK_LOGE(TAG, "Audio stream did not stop\r\n");
            return false;
        }
        audio_element_deinit(device);
        device = NULL;
    }
    if (port) {
        audio_port_deinit(port);
        port = NULL;
    }
    return true;
}

static bool acquire_audio(void)
{
    return mode == IDLE && stop_stream() &&
           bk_pm_module_vote_cpu_freq(PM_DEV_ID_AUDIO, PM_CPU_FRQ_480M) == BK_OK;
}

static void release_audio(void)
{
    stop_stream();
    if (pcm) psram_free(pcm);
    pcm = NULL;
    bk_pm_module_vote_cpu_freq(PM_DEV_ID_AUDIO, PM_CPU_FRQ_DEFAULT);
    mode = IDLE;
}

static bool start_stream(void)
{
    if (!device) return false;
    /* 256 ms capture headroom; just 64 ms queued ahead of the playback DMA. */
    ringbuf_port_cfg_t cfg = {.ringbuf_size = mode == CAPTURE ? 4 * PCM_BYTES : PCM_BYTES};
    port = ringbuf_port_init(&cfg);
    if (!port) return false;
    if (mode == CAPTURE) {
        if (audio_element_set_output_port(device, port) != BK_OK ||
            audio_element_set_output_timeout(device, BK_MS_TO_TICKS(IO_TIMEOUT_MS)) != BK_OK)
            return false;
    } else if (audio_element_set_input_port(device, port) != BK_OK) {
        return false;
    }
    if (audio_element_run(device) != BK_OK ||
        audio_element_resume(device, 0, BK_MS_TO_TICKS(500)) != BK_OK) return false;

    /* The SDK signals RESUMED_BIT before calling the hardware open method. */
    for (int i = 0; i < 100; ++i) {
        audio_element_state_t state = audio_element_get_state(device);
        if (state == AEL_STATE_RUNNING) return true;
        if (state != AEL_STATE_INIT && state != AEL_STATE_INITIALIZING) break;
        rtos_delay_milliseconds(2);
    }
    return false;
}

void video_mic_close(void)
{
    if (mode != CAPTURE) return;
    if (encoder) aacEncClose(&encoder);
    encoder = NULL;
    aacEncSetMemType(encoder_memory);
    release_audio();
}

bool video_mic_open(void)
{
    if (!acquire_audio()) return false;
    mode = CAPTURE;
    flushing = drained = false;
    encoder_memory = aacEncGetMemType();
    pcm = psram_malloc(PCM_BYTES);
    AACENC_InfoStruct info = {0};
    if (!pcm || aacEncSetMemType(MEM_TYPE_PSRAM) != 0 ||
        aacEncOpen(&encoder, 1, 1) != AACENC_OK || /* AAC core only */
        aacEncoder_SetParam(encoder, AACENC_AOT, AOT_AAC_LC) != AACENC_OK ||
        aacEncoder_SetParam(encoder, AACENC_SAMPLERATE, SAMPLE_RATE) != AACENC_OK ||
        aacEncoder_SetParam(encoder, AACENC_CHANNELMODE, MODE_1) != AACENC_OK ||
        aacEncoder_SetParam(encoder, AACENC_BITRATE, 32000) != AACENC_OK ||
        aacEncoder_SetParam(encoder, AACENC_TRANSMUX, TT_MP4_RAW) != AACENC_OK ||
        aacEncoder_SetParam(encoder, AACENC_AFTERBURNER, 0) != AACENC_OK ||
        aacEncEncode(encoder, NULL, NULL, NULL, NULL) != AACENC_OK ||
        aacEncInfo(encoder, &info) != AACENC_OK || info.frameLength != FRAME_SAMPLES ||
        info.inputChannels != 1 || info.maxOutBufBytes > VIDEO_AAC_BYTES) goto fail;
    /* A partial delay frame already contains real audio. */
    priming_frames = info.nDelay / info.frameLength;

    onboard_mic_stream_cfg_t cfg = DEFAULT_ONBOARD_MIC_ADC_STREAM_CONFIG();
    cfg.adc_cfg.sample_rate = SAMPLE_RATE;
    cfg.adc_cfg.mode = AUD_ADC_MODE_DIFFEN; /* MIC1, mono PCM16 */
    /* Use the native 16 kHz XTAL setting in both directions: selecting APLL
     * would retrigger calibration on the shared 98.304 MHz NAND SPI clock. */
    cfg.adc_cfg.clk_src = AUD_CLK_XTAL;
    cfg.frame_size = DMA_BYTES;
    cfg.out_block_size = DMA_BYTES;
    cfg.task_stack = 2048;
    device = onboard_mic_stream_init(&cfg);
    if (start_stream()) return true;
fail:
    video_mic_close();
    return false;
}

int video_mic_read(uint8_t *aac, bool flush)
{
    if (mode != CAPTURE || !aac || (!flush && flushing)) return -1;
    if (drained) return 0;
    flushing = flush;
    /* rb_read accumulates DMA blocks internally; a short read means timeout. */
    if (!flush && (audio_element_get_state(device) != AEL_STATE_RUNNING ||
        audio_port_read(port, (char *)pcm, PCM_BYTES, BK_MS_TO_TICKS(IO_TIMEOUT_MS)) != PCM_BYTES))
        goto fail;

    void *src = pcm, *dst = aac;
    int in_id = IN_AUDIO_DATA, in_size = PCM_BYTES, in_width = sizeof(*pcm);
    int out_id = OUT_BITSTREAM_DATA, out_size = VIDEO_AAC_BYTES, out_width = 1;
    AACENC_BufDesc in = {1, &src, &in_id, &in_size, &in_width};
    AACENC_BufDesc out = {1, &dst, &out_id, &out_size, &out_width};
    AACENC_InArgs args = {.numInSamples = flush ? -1 : FRAME_SAMPLES};
    /* Bound retries without output, not the number of delayed frames the
     * caller may drain. During flush only EOF may return zero. */
    for (int attempt = 0; attempt < 8; ++attempt) {
        AACENC_OutArgs result = {0};
        AACENC_ERROR rc = aacEncEncode(encoder, &in, &out, &args, &result);
        if (flush && rc == AACENC_ENCODE_EOF) drained = true;
        else if (rc != AACENC_OK) goto fail;
        if ((!flush && result.numInSamples != FRAME_SAMPLES) ||
            result.numOutBytes < 0 || result.numOutBytes > VIDEO_AAC_BYTES) goto fail;
        if (result.numOutBytes && priming_frames) {
            --priming_frames;
            result.numOutBytes = 0;
        }
        if (!flush || drained || result.numOutBytes) return result.numOutBytes;
    }
fail:
    video_mic_close();
    return -1;
}

void video_speaker_drain(void)
{
    if (mode == PLAYBACK && audio_port_write_done(port) == BK_OK)
        (void)audio_element_wait_for_stop_ms(device, BK_MS_TO_TICKS(IO_TIMEOUT_MS));
}

void video_speaker_close(void)
{
    if (mode != PLAYBACK) return;
    if (device) onboard_speaker_stream_dac_mute_en(device, 1);
    bk_gpio_set_output_low(GPIO_7);
    if (decoder) AACFreeDecoder(decoder);
    decoder = NULL;
    AACSetMemType(decoder_memory);
    release_audio();
}

bool video_speaker_open(int volume)
{
    if (volume < 0 || volume > 100 || !acquire_audio()) return false;
    mode = PLAYBACK;
    decoder_memory = AACGetMemType();
    enable_amp = volume != 0;
    /* GPIO7 powers both the amplifier and the boost converter. Keep it off
     * through DAC startup, and never let an asynchronous PA timer control it. */
    if (gpio_dev_unmap(GPIO_7) != BK_OK || bk_gpio_enable_output(GPIO_7) != BK_OK ||
        bk_gpio_set_output_low(GPIO_7) != BK_OK || AACSetMemType(AAC_MEM_TYPE_PSRAM) != 0)
        goto fail;

    /* AACDecode takes no output capacity. Allow for stereo/SBR before we
     * can validate the decoded format, even though we only play mono LC. */
    pcm = psram_malloc(2 * AAC_MAX_NCHANS * AAC_MAX_NSAMPS * sizeof(*pcm));
    decoder = AACInitDecoder();
    AACFrameInfo info = {.nChans = 1, .sampRateCore = SAMPLE_RATE, .profile = AAC_PROFILE_LC};
    if (!pcm || !decoder || AACSetRawBlockParams(decoder, 0, &info) != ERR_AAC_NONE) goto fail;

    onboard_speaker_stream_cfg_t cfg = DEFAULT_ONBOARD_SPEAKER_STREAM_CONFIG();
    cfg.chl_num = 1; /* SDK maps mono to AUD_DAC_CHL_L. */
    cfg.work_mode = AUD_DAC_WORK_MODE_DIFFEN;
    cfg.sample_rate = SAMPLE_RATE;
    cfg.clk_src = AUD_CLK_XTAL;
    cfg.dig_gain = (volume * 63 + 50) / 100;
    cfg.frame_size = DMA_BYTES;
    cfg.pa_ctrl_en = false;
    cfg.task_stack = 2048;
    device = onboard_speaker_stream_init(&cfg);
    if (start_stream()) return true;
fail:
    video_speaker_close();
    return false;
}

bool video_speaker_write(uint8_t *aac, unsigned bytes)
{
    if (mode != PLAYBACK) return false;
    if (!aac || !bytes || bytes > VIDEO_AAC_BYTES ||
        audio_element_get_state(device) != AEL_STATE_RUNNING) goto fail;
    int left = (int)bytes;
    if (AACDecode(decoder, &aac, &left, pcm) != ERR_AAC_NONE || left) goto fail;
    AACFrameInfo info;
    AACGetLastFrameInfo(decoder, &info);
    if (info.profile != AAC_PROFILE_LC || info.nChans != 1 || info.bitsPerSample != 16 ||
        info.sampRateOut != SAMPLE_RATE || info.outputSamps != FRAME_SAMPLES) goto fail;

    /* The DAC consumes the ring in DMA_BYTES chunks, pacing even mute. */
    if (audio_port_write(port, (char *)pcm, PCM_BYTES, BK_MS_TO_TICKS(IO_TIMEOUT_MS)) != PCM_BYTES)
        goto fail;
    if (enable_amp) {
        if (bk_gpio_set_output_high(GPIO_7) != BK_OK) goto fail;
        enable_amp = false;
    }
    return true;
fail:
    video_speaker_close();
    return false;
}
