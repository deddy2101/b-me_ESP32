#include "can_bus.h"

#include <string.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "pins.h"

static const char *TAG = "can";

#define RX_QUEUE_LEN 256

// s_lock protegge install/uninstall del driver rispetto a transmit e status. Il task di ricezione
// non lo prende (avrebbe la priorità più alta e affamerebbe la console): si sincronizza con
// s_running/s_rx_idle.
static SemaphoreHandle_t s_lock;
static volatile bool s_running;
static volatile bool s_rx_idle = true;
static volatile bool s_mute_cb;   // durante l'autobaud i frame non vanno ai consumatori
static can_rx_cb_t s_cb;
static can_rx_cb_t s_tap;      // secondo consumatore (emulatore Blue&Me), indipendente dalla console
static bus_id_t s_bus;
static uint32_t s_bitrate;
static bool s_listen_only;
static volatile uint32_t s_rx_frames;
static volatile bool s_capture;            // self-test: il prossimo frame ricevuto va in s_captured
static twai_message_t s_captured;

static const uint32_t s_rates[] = {50000, 125000, 500000, 100000, 250000, 83333, 33333, 800000, 1000000};

// ---------------------------------------------------------------- timing

bool can_bus_timing(uint32_t bitrate, twai_timing_config_t *t)
{
    switch (bitrate) {
    case 1000000: *t = (twai_timing_config_t)TWAI_TIMING_CONFIG_1MBITS(); return true;
    case 800000:  *t = (twai_timing_config_t)TWAI_TIMING_CONFIG_800KBITS(); return true;
    case 500000:  *t = (twai_timing_config_t)TWAI_TIMING_CONFIG_500KBITS(); return true;
    case 250000:  *t = (twai_timing_config_t)TWAI_TIMING_CONFIG_250KBITS(); return true;
    case 125000:  *t = (twai_timing_config_t)TWAI_TIMING_CONFIG_125KBITS(); return true;
    case 100000:  *t = (twai_timing_config_t)TWAI_TIMING_CONFIG_100KBITS(); return true;
    case 50000:   *t = (twai_timing_config_t)TWAI_TIMING_CONFIG_50KBITS(); return true;
    case 83333:   // 1 MHz / 12 tq, campionamento al 75%
        *t = (twai_timing_config_t){.clk_src = TWAI_CLK_SRC_DEFAULT, .quanta_resolution_hz = 1000000,
                                    .tseg_1 = 8, .tseg_2 = 3, .sjw = 2, .triple_sampling = false};
        return true;
    case 33333:   // 500 kHz / 15 tq, campionamento al 73%
        *t = (twai_timing_config_t){.clk_src = TWAI_CLK_SRC_DEFAULT, .quanta_resolution_hz = 500000,
                                    .tseg_1 = 10, .tseg_2 = 4, .sjw = 3, .triple_sampling = false};
        return true;
    default:
        return false;
    }
}

bool can_bus_bitrate_supported(uint32_t bitrate)
{
    twai_timing_config_t t;
    return can_bus_timing(bitrate, &t);
}

const uint32_t *can_bus_bitrates(size_t *n)
{
    *n = sizeof(s_rates) / sizeof(s_rates[0]);
    return s_rates;
}

const char *can_bus_name(bus_id_t bus)
{
    return bus == BUS_B ? "B-CAN" : "C-CAN";
}

// ---------------------------------------------------------------- transceiver

static void set_out(int pin, int level)
{
    if (pin >= 0) {
        gpio_set_level(pin, level);
    }
}

// TJA1055 (datasheet NXP rev.5, tabella 5): STB_N=1 EN=1 normale; STB_N=0 EN=0 standby.
// NON esiste un modo "solo ricezione": STB_N=1 EN=0 è il power-on standby e su RXD esce il
// flag di wake-up, non il bus. Il silenzio in listen-only lo garantisce il TWAI, che tiene TXD
// recessivo (più R5 di pull-up sullo schema).
// Ordine dei cambi: salendo prima STB_N poi EN, scendendo prima EN poi STB_N, così non si passa
// mai da "go-to-sleep" (STB_N=0 EN=1), che spegnerebbe l'INH.
static volatile bool s_tja_active;
static volatile bool s_asleep;  // go-to-sleep dato da noi, CAN fermo

static void tja1055_mode(bool active)
{
    s_tja_active = active;
    if (active) {
        set_out(PIN_BCAN_STB, 1);
        set_out(PIN_BCAN_EN, 1);
    } else {
        set_out(PIN_BCAN_EN, 0);
        set_out(PIN_BCAN_STB, 0);
    }
}

static void idle_tx_pins(void)
{
    // TXD a 1 = recessivo: il transceiver non usato non deve mai trasmettere
    const int pins[] = {PIN_BCAN_TX, PIN_CCAN_TX};
    for (size_t i = 0; i < 2; i++) {
        if (pins[i] >= 0) {
            gpio_reset_pin(pins[i]);
            gpio_set_direction(pins[i], GPIO_MODE_OUTPUT);
            gpio_set_level(pins[i], 1);
        }
    }
}

// ---------------------------------------------------------------- task di ricezione

static void rx_task(void *arg)
{
    bool led = false;
    int64_t last_check = 0;
    for (;;) {
        if (!s_running) {
            s_rx_idle = true;
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        // Handshake con stop_locked(): prima ci si dichiara occupati, poi si ricontrolla
        s_rx_idle = false;
        if (!s_running) {
            continue;
        }
        twai_message_t m;
        esp_err_t err = twai_receive(&m, pdMS_TO_TICKS(20));
        int64_t now = esp_timer_get_time();
        // In modo normale un bus-off (es. bitrate sbagliato) blocca il controller: si recupera
        if (!s_listen_only && now - last_check > 500000) {
            last_check = now;
            twai_status_info_t st;
            if (twai_get_status_info(&st) == ESP_OK) {
                if (st.state == TWAI_STATE_BUS_OFF) {
                    ESP_LOGW(TAG, "bus-off: recupero");
                    twai_initiate_recovery();
                } else if (st.state == TWAI_STATE_STOPPED) {
                    twai_start();
                }
            }
        }
        if (err != ESP_OK) {
            continue;
        }
        s_rx_frames++;
        if (s_capture) {
            s_captured = m;
            s_capture = false;
        }
        led = !led;
        set_out(PIN_STATUS_LED, led);
        if (!s_mute_cb) {
            can_rx_cb_t tap = s_tap, cb = s_cb;
            if (tap) {
                tap(&m, now);
            }
            if (cb) {
                cb(&m, now);
            }
        }
    }
}

// ---------------------------------------------------------------- start/stop

static esp_err_t start_mode_locked(bus_id_t bus, uint32_t bitrate, twai_mode_t mode)
{
    bool listen_only = mode == TWAI_MODE_LISTEN_ONLY;
    twai_timing_config_t t;
    if (!can_bus_timing(bitrate, &t)) {
        return ESP_ERR_INVALID_ARG;
    }
    int tx = bus == BUS_B ? PIN_BCAN_TX : PIN_CCAN_TX;
    int rx = bus == BUS_B ? PIN_BCAN_RX : PIN_CCAN_RX;
    if (tx < 0 || rx < 0) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    idle_tx_pins();
    tja1055_mode(bus == BUS_B);

    twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT(tx, rx, mode);
    g.rx_queue_len = RX_QUEUE_LEN;
    g.tx_queue_len = listen_only ? 0 : 16;
    g.alerts_enabled = TWAI_ALERT_NONE;
    g.intr_flags = ESP_INTR_FLAG_IRAM;
    twai_filter_config_t f = TWAI_FILTER_CONFIG_ACCEPT_ALL();

    esp_err_t err = twai_driver_install(&g, &t, &f);
    if (err != ESP_OK) {
        return err;
    }
    err = twai_start();
    if (err != ESP_OK) {
        twai_driver_uninstall();
        return err;
    }
    s_bus = bus;
    s_bitrate = bitrate;
    s_listen_only = listen_only;
    s_rx_frames = 0;
    s_running = true;
    return ESP_OK;
}

static esp_err_t start_locked(bus_id_t bus, uint32_t bitrate, bool listen_only)
{
    return start_mode_locked(bus, bitrate, listen_only ? TWAI_MODE_LISTEN_ONLY : TWAI_MODE_NORMAL);
}

static void stop_locked(void)
{
    if (!s_running) {
        return;
    }
    s_running = false;
    while (!s_rx_idle) {  // al massimo un twai_receive (20 ms)
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    twai_stop();
    twai_driver_uninstall();
    idle_tx_pins();
    tja1055_mode(false);  // standby
}

esp_err_t can_bus_start(bus_id_t bus, uint32_t bitrate, bool listen_only)
{
    s_asleep = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    stop_locked();
    esp_err_t err = start_locked(bus, bitrate, listen_only);
    xSemaphoreGive(s_lock);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "%s %lu bit/s %s", can_bus_name(bus), (unsigned long)bitrate,
                 listen_only ? "listen-only" : "NORMALE (trasmette ACK)");
    } else {
        ESP_LOGE(TAG, "avvio fallito: %s", esp_err_to_name(err));
    }
    return err;
}

void can_bus_stop(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    stop_locked();
    xSemaphoreGive(s_lock);
}

// Go-to-sleep del TJA1055 (STB_N=0 EN=1 per almeno 50 us, td(sleep)): INH si apre e il buck
// si spegne. Si esce dallo sleep con un frame sul bus o rimettendo STB_N alto (start).
void can_bus_sleep(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    stop_locked();
    s_tja_active = false;
    s_asleep = true;
    set_out(PIN_BCAN_STB, 0);
    set_out(PIN_BCAN_EN, 1);
    xSemaphoreGive(s_lock);
}

// In sleep il TJA1055 segnala il risveglio dal bus portando bassi RXD ed ERR_N (e rialza INH).
// Se l'ESP32 resta alimentato (USB) non si riavvia: il CAN va fatto ripartire da qui.
bool can_bus_wake_pending(void)
{
    if (!s_asleep) {
        return false;
    }
    return (PIN_BCAN_ERR >= 0 && gpio_get_level(PIN_BCAN_ERR) == 0) ||
           (PIN_BCAN_RX >= 0 && gpio_get_level(PIN_BCAN_RX) == 0);
}

bool can_bus_running(void)
{
    return s_running;
}

esp_err_t can_bus_send(const twai_message_t *m)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err;
    if (!s_running) {
        err = ESP_ERR_INVALID_STATE;
    } else if (s_listen_only) {
        err = ESP_ERR_NOT_ALLOWED;
    } else {
        err = twai_transmit(m, pdMS_TO_TICKS(50));
    }
    xSemaphoreGive(s_lock);
    return err;
}

void can_bus_get_stats(can_stats_t *st)
{
    memset(st, 0, sizeof(*st));
    xSemaphoreTake(s_lock, portMAX_DELAY);
    st->running = s_running;
    st->bus = s_bus;
    st->bitrate = s_bitrate;
    st->listen_only = s_listen_only;
    st->rx_frames = s_rx_frames;
    st->state = TWAI_STATE_STOPPED;
    if (s_running) {
        twai_status_info_t i;
        if (twai_get_status_info(&i) == ESP_OK) {
            st->rx_missed = i.rx_missed_count;
            st->rx_overrun = i.rx_overrun_count;
            st->bus_errors = i.bus_error_count;
            st->tx_failed = i.tx_failed_count;
            st->tec = i.tx_error_counter;
            st->rec = i.rx_error_counter;
            st->state = i.state;
        }
    }
    xSemaphoreGive(s_lock);
    st->err_n = PIN_BCAN_ERR >= 0 ? gpio_get_level(PIN_BCAN_ERR) : -1;
    st->tja_active = s_tja_active;
}

// ---------------------------------------------------------------- self-test

esp_err_t can_bus_selftest(bus_id_t bus, uint32_t bitrate, int count, can_selftest_t *r)
{
    memset(r, 0, sizeof(*r));
    int rx = bus == BUS_B ? PIN_BCAN_RX : PIN_CCAN_RX;
    s_mute_cb = true;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    stop_locked();
    // A controller fermo: livelli a riposo con il transceiver in modo normale
    tja1055_mode(bus == BUS_B);
    if (rx >= 0) {
        gpio_set_direction(rx, GPIO_MODE_INPUT);
    }
    vTaskDelay(pdMS_TO_TICKS(5));
    r->rxd_idle = rx >= 0 ? gpio_get_level(rx) : -1;
    r->err_n_idle = PIN_BCAN_ERR >= 0 ? gpio_get_level(PIN_BCAN_ERR) : -1;
    esp_err_t err = start_mode_locked(bus, bitrate, TWAI_MODE_NO_ACK);
    xSemaphoreGive(s_lock);
    if (err != ESP_OK) {
        s_mute_cb = false;
        return err;
    }
    for (int i = 0; i < count; i++) {
        twai_message_t m = {0};
        m.extd = 1;
        m.self = 1;  // auto-ricezione: il frame torna dal transceiver
        m.identifier = 0x1BEE0000u | (uint32_t)i;
        m.data_length_code = 8;
        const uint8_t pattern[8] = {0x55, 0xAA, 0x00, 0xFF, 0x0F, 0xF0, 0x33, (uint8_t)i};
        memcpy(m.data, pattern, 8);
        s_captured = (twai_message_t){0};
        s_capture = true;
        r->sent++;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        esp_err_t e = twai_transmit(&m, pdMS_TO_TICKS(100));
        xSemaphoreGive(s_lock);
        if (e == ESP_OK) {
            r->tx_ok++;
        }
        for (int w = 0; w < 50 && s_capture; w++) {
            vTaskDelay(pdMS_TO_TICKS(2));
        }
        if (!s_capture) {
            if (s_captured.identifier == m.identifier && s_captured.data_length_code == 8 &&
                !memcmp(s_captured.data, m.data, 8)) {
                r->rx_ok++;
            } else {
                r->rx_bad++;
            }
        }
        s_capture = false;
    }
    can_stats_t st;
    can_bus_get_stats(&st);
    r->bus_errors = st.bus_errors;
    r->tec = st.tec;
    r->state = st.state;
    r->err_n = st.err_n;
    can_bus_stop();
    s_mute_cb = false;
    return ESP_OK;
}

// ---------------------------------------------------------------- autobaud

uint32_t can_bus_autobaud(bus_id_t bus, uint32_t window_ms, can_probe_t *probes, size_t max, size_t *count)
{
    uint32_t best = 0, best_frames = 0;
    size_t n = 0;
    s_mute_cb = true;
    for (size_t i = 0; i < sizeof(s_rates) / sizeof(s_rates[0]) && n < max; i++) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        stop_locked();
        esp_err_t err = start_locked(bus, s_rates[i], true);
        xSemaphoreGive(s_lock);
        if (err != ESP_OK) {
            continue;
        }
        vTaskDelay(pdMS_TO_TICKS(window_ms));
        can_stats_t st;
        can_bus_get_stats(&st);
        probes[n++] = (can_probe_t){.bitrate = s_rates[i], .frames = st.rx_frames, .errors = st.bus_errors};
        // Bitrate giusto: frame validi e (quasi) nessun errore. Con quello sbagliato di solito
        // 0 frame e molti errori; un frame "valido" per caso è possibile ma raro.
        if (st.rx_frames > best_frames && st.bus_errors <= st.rx_frames / 20) {
            best = s_rates[i];
            best_frames = st.rx_frames;
        }
    }
    can_bus_stop();
    s_mute_cb = false;
    *count = n;
    return best;
}

// ---------------------------------------------------------------- init

void can_bus_set_rx_cb(can_rx_cb_t cb)
{
    s_cb = cb;
}

void can_bus_set_tap(can_rx_cb_t cb)
{
    s_tap = cb;
}

esp_err_t can_bus_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    const int outs[] = {PIN_BCAN_EN, PIN_BCAN_STB, PIN_STATUS_LED};
    for (size_t i = 0; i < 3; i++) {
        if (outs[i] >= 0) {
            gpio_reset_pin(outs[i]);
            gpio_set_direction(outs[i], GPIO_MODE_OUTPUT);
            gpio_set_level(outs[i], 0);
        }
    }
    if (PIN_BCAN_ERR >= 0) {
        gpio_reset_pin(PIN_BCAN_ERR);
        gpio_set_direction(PIN_BCAN_ERR, GPIO_MODE_INPUT);
    }
    idle_tx_pins();
    tja1055_mode(false);
    xTaskCreatePinnedToCore(rx_task, "can_rx", 4096, NULL, 12, NULL, 1);
    return ESP_OK;
}
