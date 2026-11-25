// Da dummyEarPods/fw-bt (deddy2101). Aggiunti per il cruscotto: tono di prova, muto, livelli di picco.
#include "audio_out.h"

#include <math.h>
#include <string.h>

#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"
#include "freertos/task.h"
#include "pins.h"

static const char *TAG = "audio";

#define DEFAULT_RATE   44100
#define RING_BYTES     (24 * 1024)  // ~136 ms a 44.1 kHz stereo 16 bit
#define PREFETCH_BYTES (6 * 1024)   // ~34 ms: soglia per (ri)partire dopo uno svuotamento
#define CHUNK_BYTES    (240 * 4)    // un descrittore DMA = 240 frame stereo
#define FRAME_BYTES    4

static i2s_chan_handle_t s_tx;
static RingbufHandle_t s_ring;
static volatile uint32_t s_rate = DEFAULT_RATE;
static volatile bool s_reconfig;
static volatile bool s_flush;
static volatile uint8_t s_volume = 127;
static volatile bool s_apply_volume;
static audio_out_stats_t s_stats;
static volatile bool s_playing;
static volatile bool s_mute;
static volatile uint32_t s_tone_hz;
static volatile int s_tone_db = -12;
static volatile uint8_t s_tone_ch = 3;
static volatile uint16_t s_peak_l, s_peak_r;

static void measure(const int16_t *samples, size_t n)
{
    uint16_t l = s_peak_l, r = s_peak_r;
    for (size_t i = 0; i + 1 < n; i += 2) {
        int a = samples[i] < 0 ? -samples[i] : samples[i];
        int b = samples[i + 1] < 0 ? -samples[i + 1] : samples[i + 1];
        if (a > l) l = a > 32767 ? 32767 : a;
        if (b > r) r = b > 32767 ? 32767 : b;
    }
    s_peak_l = l;
    s_peak_r = r;
}

// Riempie un blocco col tono di prova (seno a fase continua)
static void fill_tone(int16_t *out, size_t frames)
{
    static float phase;
    float amp = 32767.0f * powf(10.0f, (float)s_tone_db / 20.0f);
    float step = 2.0f * (float)M_PI * (float)s_tone_hz / (float)s_rate;
    uint8_t ch = s_tone_ch;
    for (size_t i = 0; i < frames; i++) {
        int16_t v = (int16_t)(amp * sinf(phase));
        out[2 * i] = (ch & 1) ? v : 0;
        out[2 * i + 1] = (ch & 2) ? v : 0;
        phase += step;
        if (phase > 2.0f * (float)M_PI) {
            phase -= 2.0f * (float)M_PI;
        }
    }
}

static void apply_gain(int16_t *samples, size_t n)
{
    // Curva quadratica: 127 -> 1.0, 64 -> ~0.25
    uint32_t v = s_volume;
    int32_t gain = (int32_t)((v * v * 32768u) / (127u * 127u));
    for (size_t i = 0; i < n; i++) {
        samples[i] = (int16_t)(((int32_t)samples[i] * gain) >> 15);
    }
}

static void reconfigure_clock(void)
{
    uint32_t rate = s_rate;
    ESP_ERROR_CHECK(i2s_channel_disable(s_tx));
    i2s_std_clk_config_t clk = I2S_STD_CLK_DEFAULT_CONFIG(rate);
    ESP_ERROR_CHECK(i2s_channel_reconfig_std_clock(s_tx, &clk));
    ESP_ERROR_CHECK(i2s_channel_enable(s_tx));
    ESP_LOGI(TAG, "I2S a %lu Hz", (unsigned long)rate);
}

static void drain_ring(void)
{
    for (;;) {
        size_t n = 0;
        void *p = xRingbufferReceiveUpTo(s_ring, &n, 0, RING_BYTES);
        if (!p) {
            return;
        }
        vRingbufferReturnItem(s_ring, p);
    }
}

static void writer_task(void *arg)
{
    static uint8_t silence[CHUNK_BYTES];
    static int16_t tone[CHUNK_BYTES / 2];
    bool playing = false;
    size_t written;

    for (;;) {
        s_playing = playing;
        if (s_tone_hz) {
            // Tono: la musica in arrivo si scarta, il DMA scandisce il tempo
            drain_ring();
            playing = false;
            fill_tone(tone, CHUNK_BYTES / FRAME_BYTES);
            if (s_mute) {
                memset(tone, 0, sizeof(tone));
            }
            measure(tone, CHUNK_BYTES / 2);
            i2s_channel_write(s_tx, tone, CHUNK_BYTES, &written, portMAX_DELAY);
            continue;
        }
        if (s_reconfig) {
            s_reconfig = false;
            reconfigure_clock();
            drain_ring();
            playing = false;
        }
        if (s_flush) {
            s_flush = false;
            drain_ring();
            playing = false;
        }

        size_t buffered = RING_BYTES - xRingbufferGetCurFreeSize(s_ring);
        if (!playing && buffered >= PREFETCH_BYTES) {
            playing = true;
        }

        if (playing) {
            size_t n = 0;
            uint8_t *data = xRingbufferReceiveUpTo(s_ring, &n, 0, CHUNK_BYTES);
            if (data && n >= FRAME_BYTES) {
                n &= ~(size_t)(FRAME_BYTES - 1);  // mai spezzare un frame
                if (s_apply_volume) {
                    apply_gain((int16_t *)data, n / 2);
                }
                if (s_mute) {
                    memset(data, 0, n);
                }
                measure((const int16_t *)data, n / 2);
                i2s_channel_write(s_tx, data, n, &written, portMAX_DELAY);
                vRingbufferReturnItem(s_ring, data);
                continue;
            }
            if (data) {
                vRingbufferReturnItem(s_ring, data);
            }
            // buffer vuoto durante la riproduzione
            s_stats.underruns++;
            playing = false;
        }
        // Silenzio: il write blocca sul DMA, quindi scandisce il tempo
        i2s_channel_write(s_tx, silence, sizeof(silence), &written, portMAX_DELAY);
    }
}

esp_err_t audio_out_init(void)
{
    s_ring = xRingbufferCreate(RING_BYTES, RINGBUF_TYPE_BYTEBUF);
    if (!s_ring) {
        return ESP_ERR_NO_MEM;
    }

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 8;
    chan_cfg.dma_frame_num = 240;
    chan_cfg.auto_clear = true;  // se il task ritarda, il DMA manda zeri invece di ripetere dati
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, &s_tx, NULL), TAG, "new_channel");

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(DEFAULT_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = PIN_I2S_BCK,
            .ws = PIN_I2S_WS,
            .dout = PIN_I2S_DOUT,
            .din = I2S_GPIO_UNUSED,
        },
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_tx, &std_cfg), TAG, "init_std");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_tx), TAG, "enable");

    // Core 1: lo stack BT sta sul core 0
    xTaskCreatePinnedToCore(writer_task, "audio_out", 4096, NULL, configMAX_PRIORITIES - 3, NULL, 1);
    ESP_LOGI(TAG, "I2S master BCK=%d WS=%d DOUT=%d, %d Hz", PIN_I2S_BCK, PIN_I2S_WS, PIN_I2S_DOUT, DEFAULT_RATE);
    return ESP_OK;
}

void audio_out_push(const uint8_t *pcm, uint32_t len)
{
    if (!s_ring) {
        return;
    }
    s_stats.pushed_bytes += len;
    // Tutto o niente: mezzo pacchetto produrrebbe uno scatto peggiore di uno scarto netto
    if (xRingbufferSend(s_ring, pcm, len, 0) != pdTRUE) {
        s_stats.overruns++;
    }
}

void audio_out_set_rate(uint32_t rate)
{
    if (rate == 0 || rate == s_rate) {
        return;
    }
    s_rate = rate;
    s_reconfig = true;
}

uint32_t audio_out_get_rate(void)
{
    return s_rate;
}

void audio_out_set_volume(uint8_t volume)
{
    s_volume = volume > 127 ? 127 : volume;
}

void audio_out_set_apply_volume(bool on)
{
    s_apply_volume = on;
}

void audio_out_flush(void)
{
    s_flush = true;
}

void audio_out_get_stats(audio_out_stats_t *s)
{
    *s = s_stats;
    s->buffer_size = RING_BYTES;
    s->buffered = s_ring ? RING_BYTES - xRingbufferGetCurFreeSize(s_ring) : 0;
    s->playing = s_playing;
}

void audio_out_set_tone(uint32_t hz, int dbfs, uint8_t channels)
{
    if (dbfs > 0) dbfs = 0;
    if (dbfs < -90) dbfs = -90;
    if (hz > s_rate / 2) hz = s_rate / 2;
    s_tone_db = dbfs;
    s_tone_ch = channels & 3;
    s_tone_hz = hz;
}

void audio_out_get_tone(uint32_t *hz, int *dbfs, uint8_t *channels)
{
    *hz = s_tone_hz;
    *dbfs = s_tone_db;
    *channels = s_tone_ch;
}

void audio_out_set_mute(bool on)
{
    s_mute = on;
}

bool audio_out_get_mute(void)
{
    return s_mute;
}

bool audio_out_get_apply_volume(void)
{
    return s_apply_volume;
}

uint8_t audio_out_get_volume(void)
{
    return s_volume;
}

void audio_out_take_peaks(uint16_t *left, uint16_t *right)
{
    *left = s_peak_l;
    *right = s_peak_r;
    s_peak_l = s_peak_r = 0;
}
