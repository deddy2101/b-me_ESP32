#include "api.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "audio_out.h"
#include "hfp.h"
#include "bme_emu.h"
#include "bt_audio.h"
#include "can_bus.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "monitor.h"
#include "pins.h"
#include "settings.h"
#include "ui.h"
#include "wm8960.h"

#define API_BUF        2048
#define PERIOD_DEFAULT 250
#define PERIOD_MIN     50
#define IDS_PER_LINE   12

static volatile bool s_on;
static volatile uint32_t s_period = PERIOD_DEFAULT;
static SemaphoreHandle_t s_lock;  // un solo buffer per tutte le righe
static char s_buf[API_BUF];
static size_t s_len;

// ---------------------------------------------------------------- costruzione del JSON

static void put(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static void put(const char *fmt, ...)
{
    if (s_len >= API_BUF - 1) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s_buf + s_len, API_BUF - s_len, fmt, ap);
    va_end(ap);
    if (n > 0) {
        s_len += (size_t)n;
        if (s_len > API_BUF - 1) {
            s_len = API_BUF - 1;
        }
    }
}

// Stringa JSON: virgolette e controlli escapati, UTF-8 passato così com'è
static void put_str(const char *key, const char *v)
{
    put("\"%s\":\"", key);
    for (const unsigned char *p = (const unsigned char *)v; *p && s_len < API_BUF - 8; p++) {
        if (*p == '"' || *p == '\\') {
            s_buf[s_len++] = '\\';
            s_buf[s_len++] = (char)*p;
        } else if (*p < 0x20) {
            s_len += (size_t)snprintf(s_buf + s_len, API_BUF - s_len, "\\u%04x", *p);
        } else {
            s_buf[s_len++] = (char)*p;
        }
    }
    put("\",");
}

static void put_bool(const char *key, bool v)
{
    put("\"%s\":%s,", key, v ? "true" : "false");
}

static void put_int(const char *key, long v)
{
    put("\"%s\":%ld,", key, v);
}

static void put_uint(const char *key, unsigned long v)
{
    put("\"%s\":%lu,", key, v);
}

// Chiude un oggetto togliendo la virgola finale
static void close_obj(void)
{
    if (s_len && s_buf[s_len - 1] == ',') {
        s_len--;
    }
    put("}");
}

static void begin(const char *type)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_len = 0;
    put("@{\"t\":\"%s\",", type);
}

static void end(void)
{
    close_obj();
    put("\n");
    if (s_buf[s_len - 1] != '\n') {  // troncata: meglio niente che JSON rotto
        s_len = 0;
    }
    if (s_len && !ui_quiet()) {
        ui_raw(s_buf, s_len);
    }
    xSemaphoreGive(s_lock);
}

// ---------------------------------------------------------------- nomi

static const char *twai_state_name(twai_state_t st)
{
    switch (st) {
    case TWAI_STATE_RUNNING:    return "running";
    case TWAI_STATE_BUS_OFF:    return "bus-off";
    case TWAI_STATE_RECOVERING: return "recovering";
    default:                    return "stopped";
    }
}

static const char *log_name(uint8_t m)
{
    return m == LOG_ALL ? "all" : m == LOG_CHANGES ? "changes" : "off";
}

static const char *emu_name(uint8_t m)
{
    return m == EMU_ON ? "on" : m == EMU_DRY ? "dry" : "off";
}

static const char *reset_name(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:  return "accensione";
    case ESP_RST_EXT:      return "pin EN";
    case ESP_RST_SW:       return "software";
    case ESP_RST_PANIC:    return "panic";
    case ESP_RST_INT_WDT:  return "watchdog interrupt";
    case ESP_RST_TASK_WDT: return "watchdog task";
    case ESP_RST_WDT:      return "watchdog";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_DEEPSLEEP: return "deep sleep";
    default:               return "altro";
    }
}

// ---------------------------------------------------------------- righe

void api_send_hello(void)
{
    const esp_app_desc_t *app = esp_app_get_description();
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_BT);
    char macs[18];
    snprintf(macs, sizeof(macs), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    begin("hello");
    put_str("fw", app->version);
    put_str("idf", app->idf_ver);
    put_str("built", app->date);
    put_int("chip_rev", chip.revision);
    put_int("cores", chip.cores);
    put_str("bt_mac", macs);
    put_str("reset", reset_name(esp_reset_reason()));
    put_uint("period", s_period);
    put("\"pins\":{");
    put_int("bcan_tx", PIN_BCAN_TX);
    put_int("bcan_rx", PIN_BCAN_RX);
    put_int("bcan_en", PIN_BCAN_EN);
    put_int("bcan_stb", PIN_BCAN_STB);
    put_int("bcan_err", PIN_BCAN_ERR);
    put_int("ccan_tx", PIN_CCAN_TX);
    put_int("ccan_rx", PIN_CCAN_RX);
    put_int("i2s_bck", PIN_I2S_BCK);
    put_int("i2s_ws", PIN_I2S_WS);
    put_int("i2s_dout", PIN_I2S_DOUT);
    put_int("i2s_din", PIN_I2S_DIN);
    put_int("i2c_sda", PIN_I2C_SDA);
    put_int("i2c_scl", PIN_I2C_SCL);
    put_int("led", PIN_STATUS_LED);
    close_obj();
    put(",\"bitrates\":[");
    size_t n = 0;
    const uint32_t *br = can_bus_bitrates(&n);
    for (size_t i = 0; i < n; i++) {
        put(i ? ",%lu" : "%lu", (unsigned long)br[i]);
    }
    put("],");
    end();
}

void api_send_state(void)
{
    // Tutto raccolto prima di prendere il buffer: le get_* hanno i loro lock
    static bt_track_t t;
    bt_audio_get(&t);
    audio_out_stats_t au;
    audio_out_get_stats(&au);
    uint16_t pl, pr;
    audio_out_take_peaks(&pl, &pr);
    uint16_t mic_pk = audio_in_take_peak();
    audio_in_state_t ai;
    audio_in_get(&ai);
    uint32_t tone_hz;
    int tone_db;
    uint8_t tone_ch;
    audio_out_get_tone(&tone_hz, &tone_db, &tone_ch);
    wm8960_state_t cd;
    wm8960_get_state(&cd);
    can_stats_t cs;
    can_bus_get_stats(&cs);
    hfp_state_t hf;
    hfp_get(&hf);
    bme_emu_stats_t em;
    bme_emu_get_stats(&em);
    settings_t *c = settings();
    uint32_t fid = 0, fmask = 0;
    bool filt = monitor_get_filter(&fid, &fmask);

    begin("st");
    put_uint("up", (unsigned long)(esp_timer_get_time() / 1000));
    put_uint("heap", (unsigned long)esp_get_free_heap_size());
    put_uint("heap_min", (unsigned long)esp_get_minimum_free_heap_size());

    put("\"bt\":{");
    put_bool("conn", t.connected);
    put_bool("strm", t.streaming);
    put_bool("avrc", t.avrc);
    put_str("peer", t.peer_name);
    put("\"mac\":\"%02X:%02X:%02X:%02X:%02X:%02X\",", t.peer_mac[0], t.peer_mac[1], t.peer_mac[2], t.peer_mac[3],
        t.peer_mac[4], t.peer_mac[5]);
    put_int("play", t.play);
    put_str("title", t.title);
    put_str("artist", t.artist);
    put_str("album", t.album);
    put_int("dur", t.duration_ms == BT_POS_UNKNOWN ? -1 : (long)t.duration_ms);
    put_int("pos", t.pos_ms == BT_POS_UNKNOWN ? -1 : (long)t.pos_ms);
    put_uint("rate", t.sample_rate);
    put_int("vol", t.volume);
    put_bool("vol_sync", t.vol_sync);
    put_bool("disc", t.discoverable);
    put_int("bonded", t.bonded);
    put_int("pin", t.pair_pin);
    put_bool("pin_wait", t.pair_wait);
    close_obj();

    put(",\"hf\":{");
    put_bool("conn", hf.connected);
    put_int("call", hf.call);
    put_int("sco", hf.sco);
    put_str("num", hf.number);
    put_bool("held", hf.held);
    put_bool("wait", hf.waiting);
    put_int("sig", hf.signal);
    put_int("batt", hf.battery);
    put_int("vol", hf.spk_vol);
    put_bool("inband", hf.inband);
    put_bool("vr", hf.vr);
    put_uint("rx", hf.rx_bytes);
    put_uint("tx", hf.tx_bytes);
    put_uint("mic_short", hf.mic_short);
    put_uint("mic_drop", hf.mic_drop);
    put_int("boost", hf.mic_boost);
    put_int("pga", hf.mic_pga);
    close_obj();

    put(",\"au\":{");
    put_uint("rate", audio_out_get_rate());
    put_uint("pushed", au.pushed_bytes);
    put_uint("over", au.overruns);
    put_uint("under", au.underruns);
    put_uint("buf", au.buffered);
    put_uint("buf_size", au.buffer_size);
    put_bool("playing", au.playing);
    put_int("peak_l", pl);
    put_int("peak_r", pr);
    put_uint("tone", tone_hz);
    put_int("tone_db", tone_db);
    put_int("tone_ch", tone_ch);
    put_bool("mute", audio_out_get_mute());
    put_bool("swvol", audio_out_get_apply_volume());
    put_int("mic_peak", mic_pk);
    put_bool("rec", ai.recording);
    put_bool("rec_play", ai.playing);
    put_uint("rec_len", ai.len);
    put_uint("rec_cap", ai.cap);
    put_uint("rec_rate", ai.rate);
    close_obj();

    put(",\"cd\":{");
    put_bool("ok", cd.present);
    put_uint("rate", cd.rate);
    put_int("line", cd.line_db);
    put_bool("line_on", cd.line_on);
    put_bool("spk", cd.speaker);
    put_int("spk_db", cd.speaker_db);
    put_int("dc", cd.spk_dc);
    put_int("ac", cd.spk_ac);
    put_int("dac", cd.dac_db);
    put_bool("dac_mute", cd.dac_mute);
    put_bool("mic", cd.mic);
    put_int("boost", cd.mic_boost_db);
    put_int("pga", cd.mic_pga_db);
    put_uint("i2c_err", cd.i2c_errors);
    close_obj();

    put(",\"can\":{");
    put_bool("run", cs.running);
    put_str("bus", c->bus == BUS_B ? "b" : "c");
    put_uint("br", c->bitrate);
    put_bool("lo", c->listen_only);
    put_uint("rx", cs.rx_frames);
    put_uint("miss", cs.rx_missed);
    put_uint("ovr", cs.rx_overrun);
    put_uint("berr", cs.bus_errors);
    put_uint("txf", cs.tx_failed);
    put_uint("tec", cs.tec);
    put_uint("rec", cs.rec);
    put_str("state", cs.running ? twai_state_name(cs.state) : "stopped");
    put_int("err_n", cs.err_n);
    put_bool("tja", cs.tja_active);
    put_str("log", log_name(c->log_mode));
    if (filt) {
        put("\"filter\":[%lu,%lu],", (unsigned long)fid, (unsigned long)fmask);
    } else {
        put("\"filter\":null,");
    }
    put_bool("autostart", c->can_autostart);
    put_bool("slcan_tx", c->slcan_tx);
    close_obj();

    put(",\"emu\":{");
    put_str("mode", emu_name(em.mode));
    put_bool("tx", em.transmitting);
    put_bool("awake", em.bus_awake);
    put_uint("tx_ok", em.tx_ok);
    put_uint("tx_fail", em.tx_fail);
    put_uint("st_req", em.status_req);
    put_uint("st_rep", em.status_replies);
    put_uint("px_req", em.proxi_req);
    put_uint("px_rep", em.proxi_replies);
    if (em.proxi_known) {
        put("\"proxi\":\"%02X%02X%02X%02X%02X%02X\",", em.proxi[0], em.proxi[1], em.proxi[2], em.proxi[3], em.proxi[4],
            em.proxi[5]);
    } else {
        put("\"proxi\":null,");
    }
    put_int("radio", em.radio_bm);
    put_uint("buttons", em.last_buttons);
    put_bool("log", c->emu_log);
    close_obj();
    put(",");
    end();
}

void api_send_regs(void)
{
    begin("regs");
    put("\"v\":[");
    for (int i = 0; i < WM8960_NREGS; i++) {
        put(i ? ",%u" : "%u", wm8960_reg_get((uint8_t)i));
    }
    put("],");
    end();
}

void api_send_ids(void)
{
    // Un pezzo alla volta: niente copia intera della tabella (10 KB) in RAM
    static monitor_id_t ids[IDS_PER_LINE];
    uint32_t full = 0;
    size_t n = 0;
    monitor_copy_ids(ids, 0, 0, &n, &full);
    int64_t now = esp_timer_get_time();
    size_t parts = n ? (n + IDS_PER_LINE - 1) / IDS_PER_LINE : 1;
    for (size_t part = 0; part < parts; part++) {
        begin("ids");
        put_uint("part", part);
        put_uint("parts", parts);
        put_uint("total", n);
        put_uint("full", full);
        // [id, ext, rtr, len, "dati", mask byte cambiati, conteggio, cambi, periodo ms, età ms]
        put("\"l\":[");
        size_t got = monitor_copy_ids(ids, part * IDS_PER_LINE, IDS_PER_LINE, NULL, NULL);
        for (size_t k = 0; k < got; k++) {
            size_t i = part * IDS_PER_LINE + k;
            monitor_id_t *e = &ids[k];
            char data[17] = "";
            for (int b = 0; b < e->len && b < 8; b++) {
                snprintf(data + 2 * b, 3, "%02X", e->data[b]);
            }
            uint32_t period = e->count > 1 ? (uint32_t)((e->last_us - e->first_us) / 1000 / (e->count - 1)) : 0;
            put("%s[%lu,%d,%d,%u,\"%s\",%u,%lu,%lu,%lu,%lu]", i == part * IDS_PER_LINE ? "" : ",",
                (unsigned long)e->id, e->ext, e->rtr, e->len, data, e->changed, (unsigned long)e->count,
                (unsigned long)e->changes, (unsigned long)period, (unsigned long)((now - e->last_us) / 1000));
        }
        put("],");
        end();
        vTaskDelay(1);  // lascia passare i frame del log
    }
}

// ---------------------------------------------------------------- task

static void api_task(void *arg)
{
    for (;;) {
        uint32_t period = s_period;
        if (s_on && !ui_quiet()) {
            api_send_state();
        }
        vTaskDelay(pdMS_TO_TICKS(period));
    }
}

void api_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    xTaskCreatePinnedToCore(api_task, "api", 4096, NULL, 4, NULL, 1);
}

void api_set(bool on, uint32_t period_ms)
{
    if (period_ms) {
        s_period = period_ms < PERIOD_MIN ? PERIOD_MIN : period_ms > 5000 ? 5000 : period_ms;
    }
    s_on = on;
}

bool api_active(void)
{
    return s_on;
}
