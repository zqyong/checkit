// SPDX-License-Identifier: Apache-2.0
/* Voice path: app-owned ES8311 (AEC reference on) -> esp_capture AEC source ->
 * esp_webrtc (Opus) <-> Agora duplex WHIP; downlink -> av_render -> ES8311.
 * Adapted from esp-webrtc-solution/solutions/agora_demo (media_sys.c, webrtc.c).
 * Single owner: all mutable state is in s_voice; app_voice_start/stop must be
 * called from one task (the session task). The event handler only writes `state`. */
#include "app_voice.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "agora_signaling.h"
#include "av_render.h"
#include "av_render_default.h"
#include "bsp/esp_mosaico.h"
#include "driver/i2s_std.h"
#include "esp_audio_dec_default.h"
#include "esp_audio_enc_default.h"
#include "esp_capture.h"
#include "esp_capture_defaults.h"
#include "esp_check.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_log.h"
#include "esp_peer_default.h"
#include "esp_timer.h"
#include "esp_webrtc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "media_lib_adapter.h"
#include "media_lib_os.h"

static const char *TAG = "app_voice";

enum {
    VOICE_SAMPLE_RATE = 16000,
    VOICE_UPLINK_CHANNELS = 1,
    VOICE_PLAYBACK_CHANNELS = 2,     /* Stereo frames keep the DAC reference aligned for AEC. */
    VOICE_BITS = 16,
    VOICE_MIC_GAIN_DB = 32,
    VOICE_DEFAULT_VOLUME = 70,
    PLAYOUT_THRESHOLD_MS = 100,
    RENDER_FIFO_BYTES = 16 * 1024,
    RAW_FIFO_BYTES = 4 * 1024,
    JITTER_CACHE_MS = 200,
    JITTER_RESEND_MS = 20,
};
#define CONNECT_TIMEOUT_US (30LL * 1000 * 1000)
/* ES8311 ADC left = microphone, right = internal DAC reference (REG44 = 0x58). */
#define AEC_MIC_LAYOUT "MR"

static struct {
    i2s_chan_handle_t tx;
    i2s_chan_handle_t rx;
    esp_codec_dev_handle_t speaker;
    esp_codec_dev_handle_t mic;
    esp_capture_audio_src_if_t *audio_src;
    esp_capture_handle_t capture;
    av_render_handle_t player;
    esp_webrtc_handle_t webrtc;
    char *whip_url;     /* Owned copies; signaling may read them after start returns. */
    char *bearer;
    app_voice_state_cb_t cb;
    void *cb_ctx;
    _Atomic int state;
    int64_t connect_started_us;
} s_voice;

static void set_state(app_voice_state_t state)
{
    atomic_store(&s_voice.state, state);
    if (s_voice.cb) {
        s_voice.cb(state, s_voice.cb_ctx);
    }
}

static esp_err_t init_i2s(const audio_codec_data_if_t **data_if)
{
    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan.auto_clear = true;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan, &s_voice.tx, &s_voice.rx), TAG, "i2s channels");
    i2s_std_config_t std = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(VOICE_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(VOICE_BITS, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = BSP_AUDIO_I2S_MCLK,
            .bclk = BSP_AUDIO_I2S_SCLK,
            .ws = BSP_AUDIO_I2S_LRCLK,
            .dout = BSP_AUDIO_I2S_SDOUT,
            .din = BSP_AUDIO_I2S_DSIN,
        },
    };
    std.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_voice.tx, &std), TAG, "i2s tx");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_voice.rx, &std), TAG, "i2s rx");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_voice.tx), TAG, "i2s tx enable");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_voice.rx), TAG, "i2s rx enable");
    audio_codec_i2s_cfg_t cfg = {.port = I2S_NUM_0, .tx_handle = s_voice.tx, .rx_handle = s_voice.rx};
    *data_if = audio_codec_new_i2s_data(&cfg);
    return *data_if ? ESP_OK : ESP_ERR_NO_MEM;
}

static esp_codec_dev_handle_t new_es8311(const audio_codec_data_if_t *data_if, esp_codec_dev_type_t type,
        int16_t pa_pin)
{
    audio_codec_i2c_cfg_t i2c = {
        .addr = BSP_AUDIO_CODEC_I2C_ADDR,
        .bus_handle = bsp_i2c_get_handle(),
    };
    const audio_codec_ctrl_if_t *ctrl = audio_codec_new_i2c_ctrl(&i2c);
    const audio_codec_gpio_if_t *gpio = audio_codec_new_gpio();
    if (!ctrl || !gpio) {
        return NULL;
    }
    /* Both handles drive the same chip; whichever opens last writes REG44, so
     * enable the reference on both to keep the AEC loopback on. */
    es8311_codec_cfg_t cfg = {
        .ctrl_if = ctrl,
        .gpio_if = gpio,
        .sys_cfg = {.is_master = false, .no_mclk = false},
        .dac_cfg = {.ref_enable = true, .ref_dac_ch = -1, .real_adc_data_ch = -1},
        .pa_cfg = {
            .pa_pin = pa_pin,
            .pa_active_low = false,
            .hw_gain = {.pa_voltage = 5.0f, .codec_dac_voltage = 3.3f},
        },
    };
    const audio_codec_if_t *codec = es8311_codec_new(&cfg);
    if (!codec) {
        return NULL;
    }
    esp_codec_dev_cfg_t dev = {.dev_type = type, .codec_if = codec, .data_if = data_if};
    return esp_codec_dev_new(&dev);
}

static esp_err_t init_codec(void)
{
    ESP_RETURN_ON_ERROR(bsp_i2c_init(), TAG, "i2c");
    ESP_RETURN_ON_ERROR(bsp_power_set_vcc_3v3(true), TAG, "vcc 3v3");
    ESP_RETURN_ON_ERROR(bsp_power_set_codec_3v3(true), TAG, "codec 3v3");
    vTaskDelay(pdMS_TO_TICKS(10));
    const audio_codec_data_if_t *data_if = NULL;
    ESP_RETURN_ON_ERROR(init_i2s(&data_if), TAG, "i2s");
    s_voice.speaker = new_es8311(data_if, ESP_CODEC_DEV_TYPE_OUT, BSP_AUDIO_PA_CTRL);
    s_voice.mic = new_es8311(data_if, ESP_CODEC_DEV_TYPE_IN, GPIO_NUM_NC);
    ESP_RETURN_ON_FALSE(s_voice.speaker && s_voice.mic, ESP_FAIL, TAG, "es8311 devices");
    esp_codec_dev_set_in_gain(s_voice.mic, VOICE_MIC_GAIN_DB);
    esp_codec_dev_set_out_vol(s_voice.speaker, VOICE_DEFAULT_VOLUME);
    return ESP_OK;
}

static esp_err_t init_media(void)
{
    esp_audio_enc_register_default();
    esp_audio_dec_register_default();

    esp_capture_audio_aec_src_cfg_t src = {
        .record_handle = s_voice.mic,
        .mic_layout = AEC_MIC_LAYOUT,
        .channel = 2,
        .channel_mask = 0x3,
    };
    ESP_LOGI(TAG, "init: aec source");
    s_voice.audio_src = esp_capture_new_audio_aec_src(&src);
    ESP_RETURN_ON_FALSE(s_voice.audio_src, ESP_ERR_NO_MEM, TAG, "aec source");
    esp_capture_cfg_t capture = {
        .sync_mode = ESP_CAPTURE_SYNC_MODE_NONE,
        .audio_src = s_voice.audio_src,
    };
    ESP_RETURN_ON_FALSE(esp_capture_open(&capture, &s_voice.capture) == ESP_CAPTURE_ERR_OK && s_voice.capture,
                        ESP_FAIL, TAG, "capture open");

    ESP_LOGI(TAG, "init: capture open, renderer");
    i2s_render_cfg_t render = {.play_handle = s_voice.speaker};
    audio_render_handle_t audio_render = av_render_alloc_i2s_render(&render);
    ESP_RETURN_ON_FALSE(audio_render, ESP_ERR_NO_MEM, TAG, "i2s render");
    av_render_cfg_t player = {
        .audio_render = audio_render,
        .audio_raw_fifo_size = RAW_FIFO_BYTES,
        .audio_render_fifo_size = RENDER_FIFO_BYTES,
        .allow_drop_data = false,
    };
    ESP_LOGI(TAG, "init: player");
    s_voice.player = av_render_open(&player);
    ESP_RETURN_ON_FALSE(s_voice.player, ESP_ERR_NO_MEM, TAG, "player");
    av_render_audio_frame_info_t info = {
        .sample_rate = VOICE_SAMPLE_RATE,
        .channel = VOICE_PLAYBACK_CHANNELS,
        .bits_per_sample = VOICE_BITS,
    };
    av_render_set_fixed_frame_info(s_voice.player, &info);
    const uint32_t threshold = PLAYOUT_THRESHOLD_MS * VOICE_SAMPLE_RATE * VOICE_PLAYBACK_CHANNELS *
                               (VOICE_BITS / 8) / 1000;
    ESP_RETURN_ON_FALSE(av_render_set_audio_threshold(s_voice.player, threshold) == 0, ESP_FAIL, TAG,
                        "playout threshold");
    return ESP_OK;
}

/* Core/priority/stack placement for the media threads, as in agora_demo/main.c. */
static void thread_scheduler(const char *name, media_lib_thread_cfg_t *cfg)
{
    if (strcmp(name, "aenc_0") == 0) {            /* Opus encoder */
        cfg->stack_size = 40 * 1024;
        cfg->priority = 10;
        cfg->core_id = 1;
    } else if (strcmp(name, "AUD_SRC") == 0) {    /* AEC capture */
        cfg->stack_size = 40 * 1024;
        cfg->priority = 15;
    } else if (strcmp(name, "Adec") == 0) {       /* Opus decoder */
        cfg->stack_size = 40 * 1024;
        cfg->priority = 15;
        cfg->core_id = 0;
    } else if (strcmp(name, "pc_task") == 0) {    /* WebRTC peer connection */
        cfg->stack_size = 25 * 1024;
        cfg->priority = 18;
        cfg->core_id = 1;
    }
}

static void capture_scheduler(const char *name, esp_capture_thread_schedule_cfg_t *cfg)
{
    media_lib_thread_cfg_t thread_cfg = {
        .stack_size = cfg->stack_size,
        .priority = cfg->priority,
        .core_id = cfg->core_id,
    };
    cfg->stack_in_ext = true;   /* Large capture stacks go to PSRAM. */
    thread_scheduler(name, &thread_cfg);
    cfg->stack_size = thread_cfg.stack_size;
    cfg->priority = thread_cfg.priority;
    cfg->core_id = thread_cfg.core_id;
}

esp_err_t app_voice_init(app_voice_state_cb_t cb, void *ctx)
{
    ESP_RETURN_ON_FALSE(!s_voice.capture, ESP_ERR_INVALID_STATE, TAG, "already initialized");
    s_voice.cb = cb;
    s_voice.cb_ctx = ctx;
    atomic_store(&s_voice.state, APP_VOICE_IDLE);
    /* Espressif media libraries allocate and spawn threads through media_lib_sal;
     * without its default adapter every allocation fails ("No memory for codec node"). */
    ESP_RETURN_ON_FALSE(media_lib_add_default_adapter() == 0, ESP_FAIL, TAG, "media adapter");
    esp_capture_set_thread_scheduler(capture_scheduler);
    media_lib_thread_set_schedule_cb(thread_scheduler);
    ESP_LOGI(TAG, "init: codec");
    ESP_RETURN_ON_ERROR(init_codec(), TAG, "codec");
    ESP_LOGI(TAG, "init: media");
    ESP_RETURN_ON_ERROR(init_media(), TAG, "media");
    ESP_LOGI(TAG, "Voice ready: %d Hz, AEC layout %s, %d ms playout", VOICE_SAMPLE_RATE, AEC_MIC_LAYOUT,
             PLAYOUT_THRESHOLD_MS);
    return ESP_OK;
}

static int on_webrtc_event(esp_webrtc_event_t *event, void *ctx)
{
    (void)ctx;
    switch (event->type) {
    case ESP_WEBRTC_EVENT_CONNECTING:
        ESP_LOGI(TAG, "WebRTC connecting");
        break;
    case ESP_WEBRTC_EVENT_CONNECTED:
        s_voice.connect_started_us = 0;
        ESP_LOGI(TAG, "WebRTC connected; Opus uplink and downlink enabled");
        set_state(APP_VOICE_CONNECTED);
        break;
    case ESP_WEBRTC_EVENT_CONNECT_FAILED:
        ESP_LOGE(TAG, "WebRTC connection failed");
        set_state(APP_VOICE_FAILED);
        break;
    case ESP_WEBRTC_EVENT_DISCONNECTED:
        ESP_LOGW(TAG, "WebRTC disconnected");
        set_state(APP_VOICE_FAILED);
        break;
    default:
        break;
    }
    return 0;
}

esp_err_t app_voice_start(const char *whip_url, const char *bearer)
{
    ESP_RETURN_ON_FALSE(s_voice.capture, ESP_ERR_INVALID_STATE, TAG, "not initialized");
    ESP_RETURN_ON_FALSE(whip_url && whip_url[0] && bearer && bearer[0], ESP_ERR_INVALID_ARG, TAG, "url/token");
    app_voice_stop();
    s_voice.whip_url = strdup(whip_url);
    s_voice.bearer = strdup(bearer);
    if (!s_voice.whip_url || !s_voice.bearer) {
        app_voice_stop();
        return ESP_ERR_NO_MEM;
    }

    esp_peer_default_cfg_t peer = {
        .rtp_cfg = {.audio_recv_jitter = {.cache_timeout = JITTER_CACHE_MS, .resend_delay = JITTER_RESEND_MS}},
    };
    /* esp_webrtc_open copies this struct (not the strings); the owned copies outlive the session. */
    agora_signaling_cfg_t signaling = {.bearer_token = s_voice.bearer};
    esp_webrtc_cfg_t cfg = {
        .peer_cfg = {
            .audio_info = {
                .codec = ESP_PEER_AUDIO_CODEC_OPUS,
                .sample_rate = VOICE_SAMPLE_RATE,
                .channel = VOICE_UPLINK_CHANNELS,
            },
            .video_info = {.codec = ESP_PEER_VIDEO_CODEC_NONE},
            .audio_dir = ESP_PEER_MEDIA_DIR_SEND_RECV,
            .video_dir = ESP_PEER_MEDIA_DIR_NONE,
            .no_auto_reconnect = true,
            .extra_cfg = &peer,
            .extra_size = sizeof(peer),
        },
        .signaling_cfg = {
            .signal_url = s_voice.whip_url,
            .extra_cfg = &signaling,
            .extra_size = sizeof(signaling),
        },
        .peer_impl = esp_peer_get_default_impl(),
        .signaling_impl = agora_signaling_get_impl(),
    };
    int ret = esp_webrtc_open(&cfg, &s_voice.webrtc);
    ESP_RETURN_ON_FALSE(ret == ESP_PEER_ERR_NONE && s_voice.webrtc, ESP_FAIL, TAG, "webrtc open %d", ret);
    esp_webrtc_media_provider_t provider = {.capture = s_voice.capture, .player = s_voice.player};
    if (esp_webrtc_set_media_provider(s_voice.webrtc, &provider) != ESP_PEER_ERR_NONE ||
            esp_webrtc_set_event_handler(s_voice.webrtc, on_webrtc_event, NULL) != ESP_PEER_ERR_NONE) {
        app_voice_stop();
        return ESP_FAIL;
    }
    s_voice.connect_started_us = esp_timer_get_time();
    set_state(APP_VOICE_CONNECTING);
    ret = esp_webrtc_start(s_voice.webrtc);
    if (ret != ESP_PEER_ERR_NONE) {
        ESP_LOGE(TAG, "WHIP signaling start failed: %d", ret);
        app_voice_stop();
        set_state(APP_VOICE_FAILED);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t app_voice_stop(void)
{
    if (s_voice.webrtc) {
        esp_webrtc_handle_t handle = s_voice.webrtc;
        s_voice.webrtc = NULL;
        ESP_LOGI(TAG, "Closing WebRTC session");
        esp_webrtc_close(handle);
    }
    free(s_voice.whip_url);
    free(s_voice.bearer);
    s_voice.whip_url = NULL;
    s_voice.bearer = NULL;
    s_voice.connect_started_us = 0;
    if (atomic_load(&s_voice.state) != APP_VOICE_IDLE) {
        set_state(APP_VOICE_IDLE);
    }
    return ESP_OK;
}

app_voice_state_t app_voice_state(void)
{
    const int64_t started = s_voice.connect_started_us;
    if (atomic_load(&s_voice.state) == APP_VOICE_CONNECTING && started &&
            esp_timer_get_time() - started >= CONNECT_TIMEOUT_US) {
        ESP_LOGW(TAG, "WebRTC connect timed out");
        s_voice.connect_started_us = 0;
        set_state(APP_VOICE_FAILED);
    }
    return (app_voice_state_t)atomic_load(&s_voice.state);
}

void app_voice_query(void)
{
    if (s_voice.webrtc) {
        esp_webrtc_query(s_voice.webrtc);
    }
    if (s_voice.player) {
        av_render_query(s_voice.player);
    }
}

esp_err_t app_voice_set_volume(int volume)
{
    ESP_RETURN_ON_FALSE(s_voice.speaker, ESP_ERR_INVALID_STATE, TAG, "not initialized");
    volume = volume < 0 ? 0 : (volume > 100 ? 100 : volume);
    return esp_codec_dev_set_out_vol(s_voice.speaker, volume) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
}
