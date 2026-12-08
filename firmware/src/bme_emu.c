#include "bme_emu.h"

#include <stdio.h>
#include <string.h>

#include "bme_ids.h"
#include "bme_text.h"
#include "bt_audio.h"
#include "can_bus.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hfp.h"
#include "ui.h"

#define SCHED_LEN   24
#define EVENT_QUEUE 32

typedef struct {
    bool used;
    int64_t due_ms;
    twai_message_t m;
} sched_t;

static QueueHandle_t s_q;
static SemaphoreHandle_t s_lock;  // protegge s_sched
static sched_t s_sched[SCHED_LEN];
static volatile emu_mode_t s_mode;
static volatile int64_t s_last_rx_ms;
static bme_emu_stats_t s_st;

static const char *EMU_TAG = "emu";
// Auto-sleep: quando il CAN risulta attivo si memorizza il momento; si conta il bus fermo dal
// più recente tra questo e l'ultimo frame ricevuto, così al banco (nessun traffico) il timer
// parte comunque dall'avvio del CAN.
static int64_t s_can_up_ms;
static bool s_can_was_up;

// PROXI
static int64_t s_proxi_pending_until;  // 0 = nessuna richiesta in attesa

// Testo
static char s_text_key[3 * BT_META_MAX + 3];
static int64_t s_text_last_ms;
// Testo impostato dalla console ("emu title", "emu folder"): protetto da s_text_mux
static portMUX_TYPE s_text_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_ovr;  // true = artista/titolo dalla console al posto di quelli del Bluetooth
static char s_ovr_artist[BT_META_MAX + 1], s_ovr_title[BT_META_MAX + 1];
static char s_folder[BT_META_MAX + 1];  // "" = nessuna cartella
static volatile int s_ch_ovr = -1;     // canale audio forzato dalla console ("emu ch"), -1 = automatico

// Tasti
static uint16_t s_buttons_prev;
static int64_t s_button_last_ms[16];

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static bool is_ours(const twai_message_t *m, uint32_t id)
{
    return m->identifier == id && m->extd == BME_EXTENDED_ID;
}

static bool is_other_proxi(const twai_message_t *m)
{
    return m->extd == BME_EXTENDED_ID && (m->identifier & BME_PROXI_OTHERS_MASK) == BME_PROXI_OTHERS_MATCH &&
           m->identifier != BME_ID_BODY_PROXI && m->identifier != BME_ID_PROXI;
}

static bool transmitting(void)
{
    return s_mode == EMU_ON && !settings()->listen_only && can_bus_running();
}

static bool bus_awake(void)
{
    return can_bus_running() && s_last_rx_ms && now_ms() - s_last_rx_ms < BME_BUS_SLEEP_MS;
}

static twai_message_t frame(uint32_t id, const uint8_t *data, uint8_t len)
{
    twai_message_t m = {0};
    m.identifier = id;
    m.extd = BME_EXTENDED_ID;
    m.data_length_code = len;
    if (len) {
        memcpy(m.data, data, len);
    }
    return m;
}

static void print_frame(const char *tag, const twai_message_t *m)
{
    char line[48];
    int n = snprintf(line, sizeof(line), m->extd ? "%08lX#" : "%03lX#", (unsigned long)m->identifier);
    for (int i = 0; i < m->data_length_code && n < (int)sizeof(line) - 3; i++) {
        n += snprintf(line + n, sizeof(line) - n, "%02X", m->data[i]);
    }
    ui_printf("[emu] %s %s\n", tag, line);
}

// ---------------------------------------------------------------- trasmissione

static void tx_now(const twai_message_t *m)
{
    if (s_mode == EMU_OFF) {
        return;
    }
    if (!transmitting()) {
        print_frame("prova", m);  // EMU_DRY, oppure EMU_ON ma CAN in listen-only
        return;
    }
    esp_err_t err = can_bus_send(m);
    if (err == ESP_OK) {
        s_st.tx_ok++;
        if (settings()->emu_log) {
            print_frame("tx", m);
        }
    } else {
        if (s_st.tx_fail++ % 100 == 0) {
            ui_printf("[emu] invio fallito (%s), errori finora %lu\n", esp_err_to_name(err),
                      (unsigned long)s_st.tx_fail);
        }
    }
}

static void schedule(const twai_message_t *m, int64_t due_ms)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < SCHED_LEN; i++) {
        if (!s_sched[i].used) {
            s_sched[i] = (sched_t){.used = true, .due_ms = due_ms, .m = *m};
            xSemaphoreGive(s_lock);
            return;
        }
    }
    xSemaphoreGive(s_lock);
    ui_printf("[emu] coda di invio piena, frame %08lX scartato\n", (unsigned long)m->identifier);
}

// Manda i frame scaduti, in ordine di scadenza. Ritorna la prossima scadenza (INT64_MAX = nessuna).
static int64_t flush_due(int64_t now)
{
    for (;;) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        int best = -1;
        int64_t next = INT64_MAX;
        for (int i = 0; i < SCHED_LEN; i++) {
            if (s_sched[i].used && s_sched[i].due_ms < next) {
                next = s_sched[i].due_ms;
                best = i;
            }
        }
        if (best < 0 || next > now) {
            xSemaphoreGive(s_lock);
            return next;
        }
        twai_message_t m = s_sched[best].m;
        s_sched[best].used = false;
        xSemaphoreGive(s_lock);
        tx_now(&m);
    }
}

static void clear_schedule(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memset(s_sched, 0, sizeof(s_sched));
    xSemaphoreGive(s_lock);
}

// ---------------------------------------------------------------- frame ricevuti

static void on_status(const twai_message_t *m)
{
    s_st.status_req++;
    uint8_t d[BME_STATUS_LEN] = {0x00, BME_STATUS_DEFAULT};
    if (m->data_length_code >= 2) {
        d[0] = m->data[0];
        d[1] = m->data[1];
    }
    twai_message_t r = frame(BME_ID_STATUS, d, BME_STATUS_LEN);
    tx_now(&r);
    s_st.status_replies++;
}

static void send_proxi(void)
{
    twai_message_t r = frame(BME_ID_PROXI, s_st.proxi, BME_PROXI_LEN);
    tx_now(&r);
    s_st.proxi_replies++;
}

static void on_proxi_request(void)
{
    s_st.proxi_req++;
    if (s_st.proxi_known) {
        send_proxi();
        s_proxi_pending_until = 0;
    } else {
        s_proxi_pending_until = now_ms() + BME_PROXI_WAIT_MS;
    }
}

static void on_other_proxi(const twai_message_t *m)
{
    if (m->data_length_code != BME_PROXI_LEN) {
        return;
    }
    if (!s_st.proxi_known || memcmp(s_st.proxi, m->data, BME_PROXI_LEN)) {
        memcpy(s_st.proxi, m->data, BME_PROXI_LEN);
        s_st.proxi_known = true;
        ui_printf("[emu] PROXI imparato da %08lX: %02X%02X%02X%02X%02X%02X\n", (unsigned long)m->identifier,
                  m->data[0], m->data[1], m->data[2], m->data[3], m->data[4], m->data[5]);
    }
    if (s_proxi_pending_until && now_ms() <= s_proxi_pending_until) {
        send_proxi();
    }
    s_proxi_pending_until = 0;
}

static const char *button_name(uint16_t bit)
{
    switch (bit) {
    case BME_BTN_VOL_UP:  return "VOL+";
    case BME_BTN_VOL_DN:  return "VOL-";
    case BME_BTN_MUTE:    return "MUTE";
    case BME_BTN_UP:      return "SU";
    case BME_BTN_DOWN:    return "GIU";
    case BME_BTN_SOURCE:  return "SRC";
    case BME_BTN_MENU:    return "MENU";
    case BME_BTN_WINDOWS: return "WINDOWS";
    default:              return NULL;
    }
}

static void on_buttons(const twai_message_t *m)
{
    if (m->data_length_code < 2) {
        return;
    }
    uint16_t pressed = (uint16_t)(m->data[0] << 8 | m->data[1]);
    uint16_t rising = pressed & ~s_buttons_prev;
    s_buttons_prev = pressed;
    s_st.last_buttons = pressed;
    int64_t now = now_ms();
    for (int b = 0; b < 16; b++) {
        uint16_t bit = 1u << b;
        if (!(rising & bit) || now - s_button_last_ms[b] < BME_BTN_DEBOUNCE_MS) {
            continue;
        }
        s_button_last_ms[b] = now;
        const char *name = button_name(bit);
        bt_track_t t;
        bt_audio_get(&t);
        // I tasti comandano il telefono solo se la radio è sulla sorgente Blue&Me (o se non lo sappiamo)
        bool ours = t.connected && s_st.radio_bm != 0;
        const char *action = NULL;
        hfp_state_t h;
        hfp_get(&h);
        // Telefono: valgono con qualunque sorgente della radio (la chiamata la interrompe)
        if (h.call == HFP_CALL_INCOMING && (bit == BME_BTN_SOURCE || bit == BME_BTN_WINDOWS)) {
            hfp_answer();
            action = "risposta";
        } else if (h.call != HFP_CALL_IDLE && bit == BME_BTN_MUTE) {
            hfp_hangup();
            action = h.call == HFP_CALL_INCOMING ? "chiamata rifiutata" : "chiamata chiusa";
        } else if (h.connected && h.call == HFP_CALL_IDLE && bit == BME_BTN_WINDOWS) {
            hfp_voice(!h.vr);
            action = h.vr ? "assistente vocale chiuso" : "assistente vocale";
        } else if (h.call != HFP_CALL_IDLE) {
            // in chiamata gli altri tasti non comandano la musica
        } else if (t.pair_wait && (bit == BME_BTN_SOURCE || bit == BME_BTN_MUTE)) {
            // accoppiamento in modo manuale: SOURCE/OK conferma, MUTE/ESC rifiuta
            bool ok = bit == BME_BTN_SOURCE;
            bt_audio_pair_reply(ok);
            action = ok ? "accoppiamento confermato" : "accoppiamento rifiutato";
        } else if (ours && bit == BME_BTN_UP) {
            bt_audio_cmd(BT_CMD_NEXT);
            action = "brano successivo";
        } else if (ours && bit == BME_BTN_DOWN) {
            bt_audio_cmd(BT_CMD_PREV);
            action = "brano precedente";
        } else if (ours && bit == BME_BTN_MUTE) {
            bt_audio_cmd(BT_CMD_PLAY_PAUSE);
            action = "play/pausa";
        }
        if (name) {
            ui_printf("[emu] tasto %s%s%s\n", name, action ? " -> " : "", action ? action : "");
        } else {
            ui_printf("[emu] tasto sconosciuto, bit %04X\n", bit);
        }
    }
}

static void on_radio_audio(const twai_message_t *m)
{
    if (m->data_length_code <= BME_RADIO_BM_BYTE) {
        return;
    }
    int bm = (m->data[BME_RADIO_BM_BYTE] & BME_RADIO_BM_MASK) != 0;
    if (bm == s_st.radio_bm) {
        return;
    }
    s_st.radio_bm = bm;
    bt_track_t t;
    bt_audio_get(&t);
    ui_printf("[emu] radio: sorgente %s%s\n", bm ? "Blue&Me" : "altra",
              t.connected ? (bm ? " -> play" : " -> pausa") : "");
    if (t.connected) {
        bt_audio_cmd(bm ? BT_CMD_PLAY : BT_CMD_PAUSE);
    }
}

static void handle(const twai_message_t *m)
{
    if (is_ours(m, BME_ID_BODY_STATUS)) {
        on_status(m);
    } else if (is_ours(m, BME_ID_BODY_PROXI)) {
        on_proxi_request();
    } else if (is_ours(m, BME_ID_BUTTONS)) {
        on_buttons(m);
    } else if (is_ours(m, BME_ID_RADIO_AUDIO)) {
        on_radio_audio(m);
    } else if (is_other_proxi(m)) {
        on_other_proxi(m);
    }
}

// Nel task di ricezione CAN: solo filtro e coda
static void tap(const twai_message_t *m, int64_t ts_us)
{
    if (s_mode == EMU_OFF) {
        return;
    }
    s_last_rx_ms = ts_us / 1000;
    if (is_ours(m, BME_ID_BODY_STATUS) || is_ours(m, BME_ID_BODY_PROXI) || is_ours(m, BME_ID_BUTTONS) ||
        is_ours(m, BME_ID_RADIO_AUDIO) || is_other_proxi(m)) {
        xQueueSendToBack(s_q, m, 0);
    }
}

// ---------------------------------------------------------------- frame periodici

static uint8_t dec2(uint32_t v)  // 0..99 scritto in decimale nel byte (34 -> 0x34)
{
    if (v > 99) v = 99;
    return (uint8_t)((v / 10) << 4 | (v % 10));
}

static void schedule_text(const bt_track_t *t, const char *folder, int64_t at)
{
    bool have_track = t->connected && (t->title[0] || t->artist[0]);
    if (!have_track) {
        s_text_key[0] = 0;
        static const uint8_t idle[8] = BME_TEXT_IDLE;
        twai_message_t m = frame(BME_ID_TEXT, idle, 8);
        schedule(&m, at);
        return;
    }
    char key[sizeof(s_text_key)];
    snprintf(key, sizeof(key), "%s\x1f%s\x1f%s", folder, t->artist, t->title);
    int64_t now = now_ms();
    if (!strcmp(key, s_text_key) && now - s_text_last_ms < BME_TEXT_REPEAT_MS) {
        return;
    }
    bool changed = strcmp(key, s_text_key) != 0;
    strlcpy(s_text_key, key, sizeof(s_text_key));
    s_text_last_ms = now;
    bme_frame8_t f[BME_TEXT_MAX_FRAMES];
    size_t n = bme_text_music(folder, t->artist, t->title, f, BME_TEXT_MAX_FRAMES);
    if (changed) {
        char fo[16], a[16], ti[20];
        bme_text_normalize(folder, 14, fo, sizeof(fo));
        bme_text_normalize(t->artist, 14, a, sizeof(a));
        bme_text_normalize(t->title, 18, ti, sizeof(ti));
        ui_printf("[emu] testo: %s%s%s / %s (%u frame)\n", fo, fo[0] ? " | " : "", a, ti, (unsigned)n);
    }
    for (size_t i = 0; i < n; i++) {
        twai_message_t m = frame(BME_ID_TEXT, f[i].data, 8);
        schedule(&m, at + (int64_t)i * BME_TEXT_GAP_MS);
    }
}

static void periodic(int64_t now)
{
    if (!bus_awake()) {
        s_text_key[0] = 0;  // al risveglio il testo riparte subito
        return;
    }
    static bt_track_t t;
    bt_audio_get(&t);
    static char folder[BT_META_MAX + 1];
    taskENTER_CRITICAL(&s_text_mux);
    bool ovr = s_ovr;
    if (ovr) {
        t.pos_ms = BT_POS_UNKNOWN;  // la posizione del telefono non vale per il brano fisso
        t.connected = true;  // con un testo fisso la sorgente resta "media" anche senza telefono
        memcpy(t.artist, s_ovr_artist, sizeof(t.artist));
        memcpy(t.title, s_ovr_title, sizeof(t.title));
    }
    memcpy(folder, s_folder, sizeof(folder));
    taskEXIT_CRITICAL(&s_text_mux);
    // Accoppiamento in corso: il codice al posto del brano (come il Blue&Me, che lo mostrava sul quadro)
    if (t.pair_pin >= 0) {
        t.connected = true;
        t.pos_ms = BT_POS_UNKNOWN;
        strlcpy(folder, "BLUETOOTH", sizeof(folder));
        strlcpy(t.artist, t.pair_wait ? "PREMI OK" : "CONFERMA TEL", sizeof(t.artist));
        snprintf(t.title, sizeof(t.title), "PIN %06ld", (long)t.pair_pin);
    }
    // Chiamata o assistente vocale: stato e numero al posto del brano, durata nel tempo del brano
    hfp_state_t h;
    hfp_get(&h);
    static int64_t call_start_ms;
    bool call = h.call != HFP_CALL_IDLE;
    bool voice = !call && h.vr && h.sco != HFP_SCO_OFF;
    if (h.call == HFP_CALL_ACTIVE) {
        if (!call_start_ms) {
            call_start_ms = now;
        }
    } else {
        call_start_ms = 0;
    }
    if (call || voice) {
        static const char *const what[] = {"", "IN ARRIVO", "CHIAMO", "CHIAMO", "IN CORSO"};
        t.connected = true;
        strlcpy(folder, "TELEFONO", sizeof(folder));
        strlcpy(t.artist, voice ? "SIRI" : what[h.call < 5 ? h.call : 0], sizeof(t.artist));
        strlcpy(t.title, voice ? "" : h.number[0] ? h.number : "NUMERO PRIVATO", sizeof(t.title));
        t.pos_ms = call_start_ms ? (uint32_t)(now - call_start_ms) : 0;
    }
    // "album" = l'album del brano dal telefono; "blank" = campo vuoto senza il codice di fine
    // (con la cartella vuota il quadro scrive "FOLDER")
    if (!strcmp(folder, "album")) {
        strlcpy(folder, t.album, sizeof(folder));
    } else if (!strcmp(folder, "blank")) {
        strlcpy(folder, " ", sizeof(folder));
    }

    // Stessa sequenza del Blue&Me del Doblò: canale audio, tempo, watchdog, poi il testo
    uint8_t ch[8] = {0};
    int ch_ovr = s_ch_ovr;
    if (ch_ovr >= 0) {
        ch[7] = (uint8_t)ch_ovr;
    } else if (call || voice) {
        // Canale telefono (o voce) bloccato: la radio lascia la sua sorgente e passa il nostro audio
        ch[7] = call ? BME_AUDIO_PHONE : BME_AUDIO_VOICE;
        ch[6] = BME_AUDIO_LOCKED;
    } else {
        ch[7] = t.connected ? BME_AUDIO_MEDIA : BME_AUDIO_MUTED;
    }
    twai_message_t m = frame(BME_ID_AUDIO_CH, ch, 8);
    schedule(&m, now);

    // Senza la posizione dal telefono (l'iPhone non la manda) il tempo lo contiamo noi, da quando
    // cambia il brano: un tempo fermo a 00:00 potrebbe far mostrare "pausa" alla radio.
    static uint32_t fake_s;
    static char fake_key[sizeof(t.artist) + sizeof(t.title)];
    char key[sizeof(fake_key)];
    snprintf(key, sizeof(key), "%s\x1f%s", t.artist, t.title);
    if (strcmp(key, fake_key)) {
        strlcpy(fake_key, key, sizeof(fake_key));
        fake_s = 0;
    } else {
        fake_s++;
    }
    uint32_t pos_s = !t.connected ? 0 : t.pos_ms != BT_POS_UNKNOWN ? t.pos_ms / 1000 : fake_s % 6000;
    static const uint8_t tail[6] = BME_TIME_TAIL;
    uint8_t tm[8] = {dec2(pos_s / 60), dec2(pos_s % 60)};
    memcpy(&tm[2], tail, 6);
    m = frame(BME_ID_TRACK_TIME, tm, 8);
    schedule(&m, now + 200);

    static const uint8_t wd1[8] = BME_WATCHDOG_1, wd2[8] = BME_WATCHDOG_2;
    m = frame(BME_ID_WATCHDOG, wd1, 8);
    schedule(&m, now + 250);
    m = frame(BME_ID_WATCHDOG, wd2, 8);
    schedule(&m, now + 250 + BME_WATCHDOG_GAP_MS);

    schedule_text(&t, folder, now + 400);
}

// ---------------------------------------------------------------- auto-sleep

// Se abilitato (settings.sleep_auto_s > 0) e il bus tace da abbastanza tempo, manda il TJA1055 in
// go-to-sleep: INH si apre e il buck si spegne (vedi can_bus_sleep). Mai durante una chiamata, così
// non si taglia il vivavoce. Funziona anche con l'emulatore spento. Esce dallo sleep da solo al
// primo frame sul bus (lo risveglia il transceiver).
static void maybe_auto_sleep(int64_t now)
{
    bool up = can_bus_running();
    if (up && !s_can_was_up) {
        s_can_up_ms = now;
    }
    s_can_was_up = up;

    uint16_t auto_s = settings()->sleep_auto_s;
    if (!auto_s || !up) {
        return;
    }
    hfp_state_t h;
    hfp_get(&h);
    if (h.call != HFP_CALL_IDLE) {
        return;  // chiamata in corso: non addormentare il bus
    }
    int64_t ref = s_last_rx_ms > s_can_up_ms ? s_last_rx_ms : s_can_up_ms;
    if (now - ref >= (int64_t)auto_s * 1000) {
        ESP_LOGI(EMU_TAG, "bus fermo da %us: go-to-sleep del TJA1055", (unsigned)auto_s);
        can_bus_sleep();
        s_can_was_up = false;
    }
}

// ---------------------------------------------------------------- task

static void emu_task(void *arg)
{
    int64_t next_period = now_ms() + BME_PERIOD_MS;
    for (;;) {
        int64_t now = now_ms();
        int64_t next_due = flush_due(now);
        int64_t wake = next_due < next_period ? next_due : next_period;
        TickType_t wait = wake > now ? pdMS_TO_TICKS(wake - now) : 0;
        if (s_mode == EMU_OFF) {
            wait = pdMS_TO_TICKS(1000);
        }
        twai_message_t m;
        if (xQueueReceive(s_q, &m, wait ? wait : 1) == pdTRUE) {
            if (s_mode != EMU_OFF) {
                handle(&m);
            }
        }
        now = now_ms();
        if (s_proxi_pending_until && now > s_proxi_pending_until) {
            s_proxi_pending_until = 0;  // nessun altro nodo ha risposto: alla prossima richiesta
        }
        if (now >= next_period) {
            next_period += BME_PERIOD_MS;
            if (next_period <= now) {
                next_period = now + BME_PERIOD_MS;
            }
            if (s_mode != EMU_OFF) {
                periodic(now);
            }
        }
        maybe_auto_sleep(now);
    }
}

// ---------------------------------------------------------------- API

void bme_emu_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_q = xQueueCreate(EVENT_QUEUE, sizeof(twai_message_t));
    s_st.radio_bm = -1;
    s_mode = (emu_mode_t)settings()->emu_mode;
    can_bus_set_tap(tap);
    xTaskCreatePinnedToCore(emu_task, "bme_emu", 4096, NULL, 8, NULL, 1);
}

void bme_emu_set_mode(emu_mode_t mode)
{
    s_mode = mode;
    if (mode == EMU_OFF) {
        clear_schedule();
        xQueueReset(s_q);
    }
    settings()->emu_mode = mode;
    settings_save();
}

void bme_emu_set_log(bool on)
{
    settings()->emu_log = on;
    settings_save();
}

void bme_emu_panel_text(const char *text, bool menu)
{
    bme_frame8_t f[2];
    if (bme_text_panel(text, menu, f, 2) != 2) {
        return;
    }
    for (int i = 0; i < 2; i++) {
        if (i) {
            vTaskDelay(pdMS_TO_TICKS(BME_TEXT_GAP_MS));
        }
        twai_message_t m = frame(BME_ID_TEXT, f[i].data, 8);
        tx_now(&m);
    }
}

void bme_emu_set_title(const char *artist, const char *title)
{
    taskENTER_CRITICAL(&s_text_mux);
    s_ovr = artist || title;
    strlcpy(s_ovr_artist, artist ? artist : "", sizeof(s_ovr_artist));
    strlcpy(s_ovr_title, title ? title : "", sizeof(s_ovr_title));
    taskEXIT_CRITICAL(&s_text_mux);
}

void bme_emu_set_channel(int ch)
{
    s_ch_ovr = ch;
}

void bme_emu_set_folder(const char *folder)
{
    taskENTER_CRITICAL(&s_text_mux);
    strlcpy(s_folder, folder ? folder : "", sizeof(s_folder));
    taskEXIT_CRITICAL(&s_text_mux);
}

void bme_emu_panel_clear(void)
{
    static const uint8_t zero[8] = {0};
    twai_message_t m = frame(BME_ID_TEXT, zero, 8);
    tx_now(&m);
}

void bme_emu_get_stats(bme_emu_stats_t *st)
{
    *st = s_st;
    st->mode = s_mode;
    st->transmitting = transmitting();
    st->bus_awake = bus_awake();
}
