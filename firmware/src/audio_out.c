// Da dummyEarPods/fw-bt (deddy2101). Aggiunti per il cruscotto: tono di prova, muto, livelli di picco.
#include "audio_out.h"

#include "aec.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"
#include "freertos/task.h"
#include "pins.h"

static const char *TAG = "audio";

#define DEFAULT_RATE   44100
#define RING_BYTES     (24 * 1024)  // ~136 ms a 44.1 kHz stereo 16 bit
#define PREFETCH_BYTES (6 * 1024)   // ~34 ms: soglia per (ri)partire dopo uno svuotamento
#define PREFETCH_CALL  (1024)       // in chiamata: 16 ms a 16 kHz, 32 ms a 8 kHz
#define CHUNK_BYTES    (240 * 4)    // un descrittore DMA = 240 frame stereo
#define FRAME_BYTES    4

static i2s_chan_handle_t s_tx;
static i2s_chan_handle_t s_rx;  // ADCDAT del codec (microfono), stessa porta in full duplex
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

// Registrazione di prova del microfono: canale sinistro, decimato di s_decim, in mu-law (G.711)
#define MIC_DECIM_MIN 5
#define MIC_DECIM_MAX 10
static volatile int s_decim = MIC_DECIM_MIN;  // 5 = 8,8 kHz; 10 = 4,4 kHz se la RAM non basta
static volatile uint16_t s_mic_peak;
static uint8_t *s_rec_buf;
static size_t s_rec_cap;               // byte allocati
static volatile size_t s_rec_len;      // campioni registrati
static volatile bool s_recording;
static volatile size_t s_play_pos;     // in campioni registrati
static volatile bool s_rec_playing;
static volatile uint16_t s_rec_peak;   // picco della registrazione (per il guadagno in riproduzione)
static volatile int32_t s_play_gain;   // Q8

// Chiamata (hfp.c): il microfono va in una FIFO mono letta dallo stack Bluetooth
#define CALL_FIFO 1024                 // campioni (64 ms a 16 kHz)
#define CALL_FIFO_MAX_FILL 960         // oltre, si scarta: la latenza non deve crescere
static int16_t s_call_fifo[CALL_FIFO];
static volatile uint32_t s_call_wr, s_call_rd;
static volatile bool s_call_mode;
static volatile uint32_t s_call_drop, s_call_short;
static int phase;                      // 0..s_decim-1 dentro il campione in riproduzione

// Cancellazione dell'eco in chiamata (aec.h): creata dal task di ingresso all'inizio della
// chiamata, il task di uscita ci scrive il riferimento. I due task stanno sul core 1 e l'uscita ha
// priorità più alta: quando l'ingresso libera la struttura l'uscita non è a metà di una scrittura.
static aec_t *volatile s_aec;
static volatile bool s_aec_on = true;
static aec_cfg_t s_aec_cfg = AEC_CFG_DEFAULT;
static volatile uint32_t s_aec_us_max, s_aec_us_sum, s_aec_blocks;  // tempo di calcolo per blocco
static volatile bool s_aec_nomem;
static volatile uint32_t s_call_clip;          // campioni del microfono saturati in chiamata
static volatile uint16_t s_call_mic_peak, s_call_ref_peak;  // picchi dall'ultima lettura

static uint8_t ulaw_enc(int s)
{
    const int bias = 0x84, clip = 32635;
    int sign = 0;
    if (s < 0) {
        sign = 0x80;
        s = -s;
    }
    if (s > clip) s = clip;
    s += bias;
    int exp = 7;
    for (int m = 0x4000; (s & m) == 0 && exp > 0; m >>= 1) {
        exp--;
    }
    int mant = (s >> (exp + 3)) & 0x0F;
    return (uint8_t)~(sign | (exp << 4) | mant);
}

static int ulaw_dec(uint8_t u)
{
    u = ~u;
    int exp = (u >> 4) & 7, mant = u & 0x0F;
    int x = (((mant << 3) + 0x84) << exp) - 0x84;
    return (u & 0x80) ? -x : x;
}

// Riempie un blocco con la registrazione (interpolazione lineare, mono su entrambi i canali)
static void fill_playback(int16_t *out, size_t frames)
{
    size_t len = s_rec_len;
    size_t pos = s_play_pos;
    int32_t gain = s_play_gain;
    int decim = s_decim;
    for (size_t i = 0; i < frames; i++) {
        int32_t v = 0;
        if (pos < len) {
            int a = ulaw_dec(s_rec_buf[pos]);
            int b = pos + 1 < len ? ulaw_dec(s_rec_buf[pos + 1]) : a;
            v = a + (b - a) * phase / decim;
            v = (v * gain) >> 8;
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            if (++phase == decim) {
                phase = 0;
                pos++;
            }
        }
        out[2 * i] = out[2 * i + 1] = (int16_t)v;
    }
    s_play_pos = pos;
    if (pos >= len) {
        phase = 0;
        s_rec_playing = false;
        // Riascolto finito: la RAM torna al Bluetooth (il task di lettura non la usa: non sta registrando)
        uint8_t *b = s_rec_buf;
        s_rec_buf = NULL;
        s_rec_cap = 0;
        s_rec_len = 0;
        free(b);
    }
}

static void reader_task(void *arg)
{
    static int16_t in[CHUNK_BYTES / 2];
    int32_t acc = 0;
    int nacc = 0;
    for (;;) {
        size_t got = 0;
        if (i2s_channel_read(s_rx, in, sizeof(in), &got, pdMS_TO_TICKS(100)) != ESP_OK || got == 0) {
            vTaskDelay(pdMS_TO_TICKS(10));  // canale fermo (cambio di frequenza)
            continue;
        }
        size_t n = got / 2;
        uint16_t pk = s_mic_peak;
        bool rec = s_recording;
        int decim = s_decim;
        if (!rec) {
            nacc = 0;
            acc = 0;
        }
        bool call = s_call_mode;
        aec_t *aec = s_aec;
        if (call && !aec && s_aec_on && !s_aec_nomem) {
            aec_cfg_t cfg = s_aec_cfg;
            aec = aec_create((int)s_rate, &cfg);
            if (aec) {
                s_aec_us_max = s_aec_us_sum = s_aec_blocks = 0;
                s_aec = aec;
                ESP_LOGI(TAG, "antieco a %lu Hz: %u byte, heap libero %lu", (unsigned long)s_rate,
                         (unsigned)aec_mem_bytes((int)s_rate, &cfg), (unsigned long)esp_get_free_heap_size());
            } else {
                s_aec_nomem = true;  // niente RAM: per questa chiamata si va senza
                ESP_LOGW(TAG, "antieco: RAM insufficiente (%u byte, heap libero %lu)",
                         (unsigned)aec_mem_bytes((int)s_rate, &cfg), (unsigned long)esp_get_free_heap_size());
            }
        } else if (aec && (!call || !s_aec_on)) {
            s_aec = NULL;
            aec_destroy(aec);
            aec = NULL;
        }
        if (!call) {
            s_aec_nomem = false;
        }
        static int16_t mono[CHUNK_BYTES / 4];
        size_t nm = 0;
        for (size_t i = 0; i + 1 < n; i += 2) {
            int v = in[i];  // sinistro (DATSEL=01 lo mette su entrambi gli slot)
            int a = v < 0 ? -v : v;
            if (a > pk) pk = a > 32767 ? 32767 : a;
            if (call) {
                mono[nm++] = (int16_t)v;
                if (a >= 32000) s_call_clip++;
                if (a > s_call_mic_peak) s_call_mic_peak = a > 32767 ? 32767 : a;
            }
            if (!rec) {
                continue;
            }
            acc += v;
            if (++nacc == decim) {
                int s = acc / decim;
                acc = 0;
                nacc = 0;
                int as = s < 0 ? -s : s;
                if (as > s_rec_peak) s_rec_peak = as;
                size_t len = s_rec_len;
                if (len < s_rec_cap) {
                    s_rec_buf[len] = ulaw_enc(s);
                    s_rec_len = len + 1;
                } else {
                    s_recording = rec = false;
                }
            }
        }
        s_mic_peak = pk;
        if (call && nm) {
            if (aec) {
                int64_t t0 = esp_timer_get_time();
                aec_process(aec, mono, nm);
                uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
                if (us > s_aec_us_max) s_aec_us_max = us;
                s_aec_us_sum += us;
                s_aec_blocks++;
            }
            for (size_t i = 0; i < nm; i++) {
                uint32_t wr = s_call_wr;
                if (wr - s_call_rd < CALL_FIFO_MAX_FILL) {
                    s_call_fifo[wr % CALL_FIFO] = mono[i];
                    s_call_wr = wr + 1;
                } else {
                    s_call_drop++;
                }
            }
        }
    }
}

// Ogni campione verso l'I2S passa di qui: in chiamata diventa anche il riferimento dell'antieco
static void tx_write(const void *buf, size_t bytes)
{
    aec_t *aec = s_aec;
    if (aec) {
        aec_push_ref(aec, (const int16_t *)buf, bytes / FRAME_BYTES, 2);
    }
    if (s_call_mode) {
        const int16_t *x = buf;
        uint16_t pk = s_call_ref_peak;
        for (size_t i = 0; i < bytes / 2; i += 2) {
            int v = x[i] < 0 ? -x[i] : x[i];
            if (v > pk) pk = v > 32767 ? 32767 : v;
        }
        s_call_ref_peak = pk;
    }
    size_t written;
    i2s_channel_write(s_tx, buf, bytes, &written, portMAX_DELAY);
}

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
    ESP_ERROR_CHECK(i2s_channel_disable(s_rx));
    i2s_std_clk_config_t clk = I2S_STD_CLK_DEFAULT_CONFIG(rate);
    ESP_ERROR_CHECK(i2s_channel_reconfig_std_clock(s_tx, &clk));
    ESP_ERROR_CHECK(i2s_channel_reconfig_std_clock(s_rx, &clk));
    ESP_ERROR_CHECK(i2s_channel_enable(s_rx));
    ESP_ERROR_CHECK(i2s_channel_enable(s_tx));
    aec_t *aec = s_aec;
    if (aec) {
        aec_resync(aec);  // il flusso è ripartito: lo scarto tra uscita e ingresso è cambiato
    }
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

    for (;;) {
        s_playing = playing;
        if (s_rec_playing) {
            // Registrazione del microfono: come il tono, ha la precedenza sulla musica
            drain_ring();
            playing = false;
            fill_playback(tone, CHUNK_BYTES / FRAME_BYTES);
            if (s_mute) {
                memset(tone, 0, sizeof(tone));
            }
            measure(tone, CHUNK_BYTES / 2);
            tx_write(tone, CHUNK_BYTES);
            continue;
        }
        if (s_tone_hz) {
            // Tono: la musica in arrivo si scarta, il DMA scandisce il tempo
            drain_ring();
            playing = false;
            fill_tone(tone, CHUNK_BYTES / FRAME_BYTES);
            if (s_mute) {
                memset(tone, 0, sizeof(tone));
            }
            measure(tone, CHUNK_BYTES / 2);
            tx_write(tone, CHUNK_BYTES);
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
        if (!playing && buffered >= (s_call_mode ? PREFETCH_CALL : PREFETCH_BYTES)) {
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
                tx_write(data, n);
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
        tx_write(silence, sizeof(silence));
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
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, &s_tx, &s_rx), TAG, "new_channel");

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(DEFAULT_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = PIN_I2S_BCK,
            .ws = PIN_I2S_WS,
            .dout = PIN_I2S_DOUT,
            .din = PIN_I2S_DIN,
        },
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_tx, &std_cfg), TAG, "init_std");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_rx, &std_cfg), TAG, "init_std rx");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_rx), TAG, "enable rx");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_tx), TAG, "enable");

    // Core 1: lo stack BT sta sul core 0
    xTaskCreatePinnedToCore(writer_task, "audio_out", 4096, NULL, configMAX_PRIORITIES - 3, NULL, 1);
    xTaskCreatePinnedToCore(reader_task, "audio_in", 3072, NULL, configMAX_PRIORITIES - 4, NULL, 1);
    ESP_LOGI(TAG, "I2S master BCK=%d WS=%d DOUT=%d DIN=%d, %d Hz", PIN_I2S_BCK, PIN_I2S_WS, PIN_I2S_DOUT, PIN_I2S_DIN,
             DEFAULT_RATE);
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

uint16_t audio_in_take_peak(void)
{
    uint16_t p = s_mic_peak;
    s_mic_peak = 0;
    return p;
}

esp_err_t audio_in_record(uint32_t ms)
{
    if (s_call_mode) {
        return ESP_ERR_INVALID_STATE;  // in chiamata il microfono è del telefono
    }
    s_recording = false;
    s_rec_playing = false;
    vTaskDelay(pdMS_TO_TICKS(30));  // il task di lettura finisce il blocco in corso
    free(s_rec_buf);
    s_rec_buf = NULL;
    s_rec_cap = 0;
    s_rec_len = 0;
    // Lascia almeno 16 KB liberi al Bluetooth; se non basta si dimezza la frequenza
    size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    size_t max = largest > 16 * 1024 ? largest - 16 * 1024 : 0;
    int decim = MIC_DECIM_MIN;
    size_t want = (size_t)((uint64_t)ms * (s_rate / decim) / 1000);
    if (want > max) {
        decim = MIC_DECIM_MAX;
        want = (size_t)((uint64_t)ms * (s_rate / decim) / 1000);
    }
    if (want > max) want = max;
    s_decim = decim;
    if (want < 1000) {
        return ESP_ERR_NO_MEM;
    }
    s_rec_buf = malloc(want);
    if (!s_rec_buf) {
        return ESP_ERR_NO_MEM;
    }
    s_rec_cap = want;
    s_rec_peak = 0;
    s_recording = true;
    return ESP_OK;
}

esp_err_t audio_in_play(void)
{
    s_recording = false;
    if (!s_rec_buf || s_rec_len == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    // Guadagno per portare il picco a -3 dBFS, al massimo 30 dB (x31,6)
    int32_t peak = s_rec_peak ? s_rec_peak : 1;
    int32_t gain = (int32_t)(23197LL * 256 / peak);
    if (gain > 31 * 256) gain = 31 * 256;
    if (gain < 256) gain = 256;
    s_play_gain = gain;
    s_play_pos = 0;
    phase = 0;
    s_rec_playing = true;
    return ESP_OK;
}

void audio_in_stop(void)
{
    s_recording = false;
    s_rec_playing = false;
}

void audio_in_get(audio_in_state_t *st)
{
    st->recording = s_recording;
    st->playing = s_rec_playing;
    st->rate = s_rate / s_decim;
    st->len = s_rec_len;
    st->cap = s_rec_cap;
    st->pos = s_play_pos;
    st->rec_peak = s_rec_peak;
    st->gain_x100 = (int)(s_play_gain * 100 / 256);
}

void audio_call_mode(bool on)
{
    s_call_clip = 0;
    s_call_rd = s_call_wr;
    s_call_drop = s_call_short = 0;
    s_call_mode = on;
}

size_t audio_call_mic_read(int16_t *dst, size_t samples)
{
    uint32_t rd = s_call_rd, wr = s_call_wr;
    size_t n = 0;
    while (n < samples && rd != wr) {
        dst[n++] = s_call_fifo[rd % CALL_FIFO];
        rd++;
    }
    s_call_rd = rd;
    if (n < samples) {
        s_call_short++;
        memset(dst + n, 0, (samples - n) * sizeof(int16_t));
    }
    return n;
}

void audio_call_stats(uint32_t *dropped, uint32_t *short_reads)
{
    *dropped = s_call_drop;
    *short_reads = s_call_short;
}

void audio_aec_set(bool on)
{
    s_aec_on = on;
}

void audio_aec_config(const aec_cfg_t *cfg)
{
    s_aec_cfg = *cfg;  // vale dalla prossima chiamata
}

void audio_aec_get(audio_aec_state_t *st)
{
    memset(st, 0, sizeof(*st));
    st->on = s_aec_on;
    st->cfg = s_aec_cfg;
    st->nomem = s_aec_nomem;
    aec_t *aec = s_aec;
    if (aec) {
        st->active = true;
        aec_get_stats(aec, &st->stats);
    }
    st->us_max = s_aec_us_max;
    st->us_avg = s_aec_blocks ? s_aec_us_sum / s_aec_blocks : 0;
    st->cfg_rate_khz = s_rate / 1000;
    st->mic_clip = s_call_clip;
    st->mic_peak = s_call_mic_peak;
    st->ref_peak = s_call_ref_peak;
    s_call_mic_peak = s_call_ref_peak = 0;
    st->block_us = (uint32_t)((uint64_t)(CHUNK_BYTES / FRAME_BYTES) * 1000000u / (s_rate ? s_rate : 1));
}

bool audio_aec_converged(void)
{
    aec_t *aec = s_aec;
    if (!aec) {
        return false;
    }
    aec_stats_t st;
    aec_get_stats(aec, &st);
    return st.locked && st.erle_db > 10.0f;
}
