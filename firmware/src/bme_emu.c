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
#include "nvs.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hfp.h"
#include "ui.h"

#define SCHED_LEN   32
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

// Stato della rete dall'ultimo 0E094000 (vedi BME_STATUS_ACTIVE)
static bool s_net_active = true;
// Chiave dall'ultimo 0E094000 (byte 2, BME_STATUS_KEY) e radio accesa da 0A114005 (byte 4,
// BME_RADIO_OFF_MASK): -1 = non ancora visti
static int s_key_on = -1;
static int s_radio_on = -1;
static int64_t s_radio_last_ms;  // ultimo 0A114005 ricevuto

// La radio è accesa e parla sul bus. A chiave tolta il body dice "rete in spegnimento" (1A) e noi
// taciamo, ma se la radio è accesa la rete resta comunque sveglia per lei: senza il nostro canale
// audio direbbe "No media available". Il frame recente evita di tenere sveglia la rete noi quando
// la radio smette di trasmettere.
#define RADIO_ALIVE_MS 3000
static bool radio_alive(int64_t now)
{
    return s_radio_on == 1 && s_radio_last_ms && now - s_radio_last_ms < RADIO_ALIVE_MS;
}
static bool s_paused_by_us;    // la musica l'abbiamo messa in pausa noi (radio spenta o altra sorgente)
static bool s_parked;          // telefono staccato e scheda non connettibile
static int64_t s_park_at;      // quando staccare il telefono (0 = niente da fare)
static int64_t s_resume_until; // dopo la riconnessione: play appena il telefono è collegato, fino a qui

#define PARK_DELAY_MS   1500   // la pausa AVRCP (radio spenta) fa in tempo a partire prima di staccare
#define RESUME_MS       40000  // la riconnessione prova più telefoni da 12 s l'uno

// Chiave tolta E radio spenta: il telefono si stacca (la pausa l'ha già mandata on_radio_audio
// allo spegnimento della radio), così l'iPhone salva dove è parcheggiata l'auto, e la scheda resta
// non connettibile. Con la radio accesa a chiave tolta il Bluetooth funziona normalmente.
// Chiave inserita o radio riaccesa: riconnessione e, se l'avevamo fermata noi e la radio è sul
// Blue&Me, la musica riparte.
static void park_eval(void)
{
    bool want = s_key_on == 0 && s_radio_on == 0;
    if (want) {
        if (!s_parked && !s_park_at) {
            ui_printf("[emu] chiave tolta e radio spenta: tra poco si stacca il telefono\n");
            s_park_at = now_ms() + PARK_DELAY_MS;
            s_resume_until = 0;
        }
        return;
    }
    s_park_at = 0;
    if (s_parked) {
        s_parked = false;
        ui_printf("[emu] %s: riconnessione\n", s_key_on == 1 ? "chiave inserita" : "radio accesa");
        bt_audio_park(false);
        s_resume_until = s_paused_by_us ? now_ms() + RESUME_MS : 0;
        s_paused_by_us = false;
    }
}

// Nel ciclo del task: stacco rimandato (mai durante una chiamata o Siri) e play alla riconnessione
static void key_poll(int64_t now)
{
    if (s_park_at && now >= s_park_at) {
        hfp_state_t h;
        hfp_get(&h);
        if (h.call == HFP_CALL_IDLE && !h.vr) {
            s_park_at = 0;
            s_parked = true;
            bt_audio_park(true);
        }
    }
    if (s_resume_until) {
        bt_track_t t;
        bt_audio_get(&t);
        if (now > s_resume_until) {
            s_resume_until = 0;
        } else if (t.connected && t.avrc && s_st.radio_bm == 1) {
            s_resume_until = 0;
            if (t.play != BT_PLAY_PLAYING) {
                ui_printf("[emu] telefono di nuovo collegato -> play\n");
                bt_audio_cmd(BT_CMD_PLAY);
            }
        }
    }
}

static void on_status(const twai_message_t *m)
{
    s_st.status_req++;
    if (m->data_length_code >= 2) {
        bool active = (m->data[1] & BME_STATUS_ACTIVE) != 0;
        if (active != s_net_active) {
            ui_printf("[emu] rete %s (stato body %02X)\n", active ? "attiva" : "in spegnimento: si tace", m->data[1]);
        }
        s_net_active = active;
    }
    if (m->data_length_code >= 3) {
        int key = (m->data[2] & BME_STATUS_KEY) != 0;
        if (key != s_key_on) {
            ui_printf("[emu] chiave %s\n", key ? "inserita" : "tolta");
            s_key_on = key;
            park_eval();
        }
    }
    uint8_t d[BME_STATUS_LEN] = {0x00, BME_STATUS_DEFAULT};
    if (m->data_length_code >= 2) {
        d[0] = m->data[0];
        d[1] = m->data[1];
    }
    // Senza chiave non teniamo sveglia la rete, salvo una chiamata o Siri in corso
    if (m->data_length_code >= 3 && !(m->data[2] & BME_STATUS_KEY) && (m->data[1] & BME_STATUS_ACTIVE)) {
        hfp_state_t h;
        hfp_get(&h);
        if (h.call == HFP_CALL_IDLE && !h.vr) {
            d[1] = BME_STATUS_SLEEP_OK;
        }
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

// I 6 byte PROXI restano in NVS: dopo un riavvio si risponde già alla prima richiesta del body,
// senza aspettare che li mandi un altro nodo (a chiave su MAR il body vuole tutti i nodi configurati)
static void proxi_save(void)
{
    nvs_handle_t h;
    if (nvs_open("bme", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "proxi", s_st.proxi, BME_PROXI_LEN);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void proxi_load(void)
{
    nvs_handle_t h;
    if (nvs_open("bme", NVS_READONLY, &h) == ESP_OK) {
        size_t len = BME_PROXI_LEN;
        if (nvs_get_blob(h, "proxi", s_st.proxi, &len) == ESP_OK && len == BME_PROXI_LEN) {
            s_st.proxi_known = true;
        }
        nvs_close(h);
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
        proxi_save();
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

// ---------------------------------------------------------------- viste della radio
typedef enum { VIEW_TIME, VIEW_ARTIST, VIEW_FOLDER, VIEW_N } view_t;
static uint8_t s_view = VIEW_TIME;
static bool s_text_special;  // menu, chiamata, accoppiamento: riga 2 con l'etichetta (cartella)
static const char *const s_view_names[VIEW_N] = {"VISTA TEMPO", "VISTA ARTISTA", "VISTA CARTELLA"};

static void view_load(void)
{
    nvs_handle_t h;
    if (nvs_open("bme", NVS_READONLY, &h) == ESP_OK) {
        uint8_t v;
        if (nvs_get_u8(h, "view", &v) == ESP_OK && v < VIEW_N) {
            s_view = v;
        }
        nvs_close(h);
    }
}

static void view_next(void)
{
    s_view = (uint8_t)((s_view + 1) % VIEW_N);
    nvs_handle_t h;
    if (nvs_open("bme", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "view", s_view);
        nvs_commit(h);
        nvs_close(h);
    }
}

// ---------------------------------------------------------------- frecce della radio e menu
static uint16_t s_key;           // tasto premuto ora (BME_KEY_*), 0 = nessuno
static int64_t s_key_start_ms;
static bool s_key_fired;         // l'azione lunga è già partita
static int64_t s_pair_until_ms;  // "ACCOPPIA" sul quadro fino a qui

typedef enum { MI_PAIR, MI_REDIAL, MI_SIRI, MI_AUDIO, MI_INFO, MI_FORGET, MI_EXIT, MI_N } menu_item_t;
static bool s_forget_armed;      // CANCELLA TEL: prima destra chiede conferma, la seconda cancella
static bool s_menu;              // menu aperto
static int s_menu_idx;
static int64_t s_menu_last_ms;   // ultimo tasto nel menu
static char s_menu_msg[32];      // risposta di una voce (es. INFO), mostrata per BME_MENU_MSG_MS
static int64_t s_menu_msg_until;
static char s_menu_artist[32];   // seconda riga sulla radio insieme a s_menu_msg
static char s_menu_sent[34];     // ultimo testo del menu mandato al quadro: si rimanda solo se cambia

// Testo del menu sul quadro, solo se diverso dall'ultimo (rimandarlo lo fa lampeggiare)
static void menu_panel(const char *txt, bool item, int64_t at)
{
    char key[sizeof(s_menu_sent)];
    snprintf(key, sizeof(key), "%c%s", item ? 'm' : 't', txt);
    if (!strcmp(key, s_menu_sent)) {
        return;
    }
    strlcpy(s_menu_sent, key, sizeof(s_menu_sent));
    bme_frame8_t f[2];
    if (bme_text_panel(txt, item, f, 2) == 2) {
        for (int i = 0; i < 2; i++) {
            twai_message_t pm = frame(BME_ID_TEXT, f[i].data, 8);
            schedule(&pm, at + (int64_t)i * BME_TEXT_GAP_MS);
        }
    }
}

static bool menu_item_ok(int i)
{
    hfp_state_t h;
    hfp_get(&h);
    switch (i) {
    case MI_AUDIO: return h.call != HFP_CALL_IDLE;
    case MI_REDIAL:
    case MI_SIRI: return h.connected && h.call == HFP_CALL_IDLE;
    default: return true;
    }
}

static const char *menu_label(int i)
{
    switch (i) {
    case MI_PAIR: return "ACCOPPIA";
    case MI_REDIAL: return "RICHIAMA";
    case MI_SIRI: return "SIRI";
    case MI_AUDIO: return hfp_audio_active() ? "AUDIO TELEFONO" : "AUDIO AUTO";
    case MI_INFO: return "INFO";
    case MI_FORGET: return s_forget_armed ? "SICURO? DESTRA" : "CANCELLA TEL";
    default: return "ESCI";
    }
}

// Testo del menu ora (voce o risposta), NULL se chiuso
static const char *menu_text(int64_t now, bool *is_item)
{
    if (s_menu_msg_until && now < s_menu_msg_until) {
        *is_item = false;
        return s_menu_msg;
    }
    s_menu_msg_until = 0;
    if (s_menu && now - s_menu_last_ms > BME_MENU_TIMEOUT_MS) {
        s_menu = false;
        s_forget_armed = false;
        ui_printf("[emu] menu chiuso (tempo scaduto)\n");
    }
    *is_item = true;
    return s_menu ? menu_label(s_menu_idx) : NULL;
}

static void menu_show(void)
{
    bool item;
    int64_t now = now_ms();
    const char *txt = menu_text(now, &item);
    if (txt) {
        menu_panel(txt, item, now);
    }
}

static void menu_move(int dir)
{
    s_forget_armed = false;
    for (int n = 0; n < MI_N; n++) {
        s_menu_idx = (s_menu_idx + dir + MI_N) % MI_N;
        if (menu_item_ok(s_menu_idx)) {
            break;
        }
    }
}

static void menu_msg(const char *txt)
{
    s_menu_artist[0] = 0;
    strlcpy(s_menu_msg, txt, sizeof(s_menu_msg));
    s_menu_msg_until = now_ms() + BME_MENU_MSG_MS;
}

static void menu_select(void)
{
    hfp_state_t h;
    hfp_get(&h);
    const char *label = menu_label(s_menu_idx);
    if (s_menu_idx == MI_FORGET && !s_forget_armed) {
        s_forget_armed = true;  // il menu resta aperto: seconda destra = cancella, sinistra = esce
        ui_printf("[emu] menu: CANCELLA TEL, conferma con destra\n");
        menu_show();
        return;
    }
    s_menu = false;
    switch (s_menu_idx) {
    case MI_FORGET:
        s_forget_armed = false;
        bt_audio_forget_all();
        menu_msg("CANCELLATI");
        break;
    case MI_PAIR:
        bt_audio_pair_mode();
        s_pair_until_ms = now_ms() + BT_DISCOVER_WINDOW_S * 1000LL;
        break;
    case MI_REDIAL:
        menu_msg(hfp_dial(NULL) == ESP_OK ? "RICHIAMO" : "ERRORE");
        break;
    case MI_SIRI:
        menu_msg(hfp_voice(true) == ESP_OK ? "SIRI" : "ERRORE");
        break;
    case MI_AUDIO:
        hfp_audio(!hfp_audio_active());
        break;
    case MI_INFO: {
        bt_track_t t;
        bt_audio_get(&t);
        char msg[32];
        if (!t.connected && !h.connected) {
            strlcpy(msg, "NESSUN TEL", sizeof(msg));
        } else if (h.battery >= 0) {
            snprintf(msg, sizeof(msg), "BATT %d SEGN %d", h.battery % 10, (h.signal < 0 ? 0 : h.signal) % 10);
        } else {
            strlcpy(msg, "TEL COLLEGATO", sizeof(msg));
        }
        menu_msg(msg);
        break;
    }
    default:
        break;
    }
    ui_printf("[emu] menu: %s\n", label);
}

static void key_press(uint16_t key)
{
    hfp_state_t h;
    hfp_get(&h);
    bool usable = s_st.radio_bm == 1 || h.call != HFP_CALL_IDLE;  // il menu solo sulla nostra sorgente
    if (key == BME_KEY_UP || key == BME_KEY_DOWN) {
        if (!s_menu) {
            if (!usable) {
                return;
            }
            if (key == BME_KEY_DOWN) {
                if (h.call == HFP_CALL_IDLE) {
                    view_next();
                    menu_msg(s_view_names[s_view]);
                    ui_printf("[emu] radio: %s\n", s_view_names[s_view]);
                }
                return;
            }
            s_menu = true;
            s_menu_idx = MI_N - 1;
            menu_move(1);  // prima voce valida
            s_menu_msg_until = 0;
            ui_printf("[emu] menu aperto\n");
        } else {
            menu_move(key == BME_KEY_UP ? -1 : 1);
        }
        s_menu_last_ms = now_ms();
        ui_printf("[emu] menu: > %s\n", menu_label(s_menu_idx));
        menu_show();
    }
}

static void key_release(uint16_t key, int64_t held_ms)
{
    if (s_menu) {
        s_menu_last_ms = now_ms();
        if (key == BME_KEY_NEXT) {
            menu_select();
        } else if (key == BME_KEY_PREV) {
            s_menu = false;
            s_forget_armed = false;
            ui_printf("[emu] menu chiuso\n");
        }
        return;
    }
    if (key != BME_KEY_NEXT && key != BME_KEY_PREV) {
        return;
    }
    bt_track_t t;
    bt_audio_get(&t);
    hfp_state_t h;
    hfp_get(&h);
    const char *action = NULL;
    if (h.call != HFP_CALL_IDLE) {
        // in chiamata le frecce non comandano la musica
    } else if (!t.connected || s_st.radio_bm != 1) {
        // la musica si comanda solo con la radio sulla nostra sorgente
    } else if (key == BME_KEY_NEXT) {
        bt_audio_cmd(BT_CMD_NEXT);
        action = "brano successivo";
    } else if (held_ms >= BME_KEY_LONG_MS) {
        bt_audio_cmd(BT_CMD_PLAY_PAUSE);
        action = "play/pausa";
    } else {
        bt_audio_cmd(BT_CMD_PREV);
        action = "brano precedente";
    }
    ui_printf("[emu] radio: freccia %s (%lld ms)%s%s\n", key == BME_KEY_NEXT ? "destra" : "sinistra",
              (long long)held_ms, action ? " -> " : "", action ? action : "");
}

static void key_check_long(int64_t now)
{
    if (s_key == BME_KEY_NEXT && !s_menu && !s_key_fired && now - s_key_start_ms >= BME_KEY_PAIR_MS) {
        s_key_fired = true;
        bt_audio_pair_mode();
        s_pair_until_ms = now + BT_DISCOVER_WINDOW_S * 1000LL;
        ui_printf("[emu] radio: freccia destra tenuta -> accoppiamento, visibile per %d s\n", BT_DISCOVER_WINDOW_S);
    }
}

static void on_radio_keys(const twai_message_t *m)
{
    if (m->data_length_code < 2) {
        return;
    }
    uint16_t code = (uint16_t)(m->data[0] << 8 | m->data[1]);
    static const uint16_t order[] = {BME_KEY_UP, BME_KEY_DOWN, BME_KEY_PREV, BME_KEY_NEXT};
    uint16_t key = 0;
    for (size_t i = 0; i < sizeof(order) / sizeof(order[0]); i++) {
        if (code & order[i]) {
            key = order[i];
            break;
        }
    }
    int64_t now = now_ms();
    if (key == s_key) {
        key_check_long(now);
        return;
    }
    if (s_key && !s_key_fired) {
        key_release(s_key, now - s_key_start_ms);  // al rilascio: breve o lungo
    }
    s_key = key;
    s_key_start_ms = now;
    s_key_fired = false;
    if (key) {
        key_press(key);
    }
}

static void on_radio_audio(const twai_message_t *m)
{
    if (m->data_length_code <= BME_RADIO_BM_BYTE) {
        return;
    }
    int bm = (m->data[BME_RADIO_BM_BYTE] & BME_RADIO_BM_MASK) == BME_RADIO_BM_MASK;
    s_radio_last_ms = now_ms();
    if (m->data_length_code > BME_RADIO_STATE_BYTE) {
        static int last_state = -1;
        uint8_t st = m->data[BME_RADIO_STATE_BYTE];
        if (st != last_state) {  // per verificare l'ipotesi della radio spenta (vedi bme_ids.h)
            ui_printf("[emu] radio: byte 4 %02X (byte 0 %02X)\n", st, m->data[0]);
            last_state = st;
        }
        int on = !(st & BME_RADIO_OFF_MASK);
        if (!on) {
            bm = 0;  // radio spenta: come un'altra sorgente
        }
        // In chiamata la radio passa il nostro canale e mette anche lei il bit (0A con byte 0 A4,
        // prova del 2026-12-18): lo stato acceso/spento vale solo fuori dalle chiamate
        hfp_state_t h;
        hfp_get(&h);
        if (on != s_radio_on && h.call == HFP_CALL_IDLE && !h.vr) {
            s_radio_on = on;
            park_eval();
        }
    }
    if (bm == s_st.radio_bm) {
        return;
    }
    s_st.radio_bm = bm;
    s_text_key[0] = 0;  // testo da capo: nella vista TEMPO non si ripete da solo
    bt_track_t t;
    bt_audio_get(&t);
    ui_printf("[emu] radio: sorgente %s%s\n", bm ? "Blue&Me" : "altra",
              t.connected ? (bm ? " -> play" : " -> pausa") : "");
    if (t.connected) {
        if (!bm && t.play == BT_PLAY_PLAYING) {
            s_paused_by_us = true;  // alla chiave inserita si riprende anche se l'ha fermata la radio
        }
        bt_audio_cmd(bm ? BT_CMD_PLAY : BT_CMD_PAUSE);
    }
}

// ---------------------------------------------------------------- diagnosi (UDS)

static struct {
    uint8_t buf[160];
    size_t len, got;  // lunghezza attesa e ricevuta del messaggio multi-frame in corso
} s_diag;

static void diag_send(const uint8_t *data, size_t len)  // solo single frame (len <= 7)
{
    uint8_t d[8] = {(uint8_t)len};
    memcpy(&d[1], data, len);
    twai_message_t m = frame(BME_ID_DIAG_RESP, d, (uint8_t)(len + 1));
    tx_now(&m);
}

static void diag_negative(uint8_t sid, uint8_t nrc)
{
    const uint8_t r[3] = {0x7F, sid, nrc};
    diag_send(r, 3);
}

static void diag_request(const uint8_t *q, size_t len)
{
    if (!len) {
        return;
    }
    uint8_t sid = q[0];
    ui_printf("[emu] diagnosi: servizio %02X%s%02X%02X, %u byte\n", sid, len > 2 ? " " : "", len > 1 ? q[1] : 0,
              len > 2 ? q[2] : 0, (unsigned)len);
    switch (sid) {
    case 0x10: {  // apertura sessione
        static const uint8_t tail[4] = BME_DIAG_SESSION_RESP;
        uint8_t r[6] = {0x50, len > 1 ? q[1] : 0x01};
        memcpy(&r[2], tail, 4);
        diag_send(r, 6);
        break;
    }
    case 0x3E:  // tester present
        if (len > 1 && (q[1] & 0x80)) {
            break;  // risposta soppressa
        }
        diag_send((const uint8_t[]){0x7E, 0x00}, 2);
        break;
    case 0x2E:  // scrittura: accettiamo solo il blocco PROXI
        if (len >= 3 && ((q[1] << 8) | q[2]) == BME_DIAG_DID_PROXI) {
            ui_printf("[emu] diagnosi: blocco PROXI scritto (%u byte)\n", (unsigned)(len - 3));
            diag_send((const uint8_t[]){0x6E, q[1], q[2]}, 3);
        } else {
            diag_negative(sid, 0x31);
        }
        break;
    case 0x22:  // letture: come il quadro, "request out of range"
        diag_negative(sid, 0x31);
        break;
    default:
        diag_negative(sid, 0x11);  // servizio non supportato
        break;
    }
}

// ISO-TP lato ricevente: single frame, oppure first frame + flow control + consecutive frame
static void on_diag(const twai_message_t *m)
{
    const uint8_t *d = m->data;
    uint8_t n = m->data_length_code;
    if (!n) {
        return;
    }
    switch (d[0] >> 4) {
    case 0:  // single frame
        diag_request(&d[1], (d[0] & 0x0F) < n ? (d[0] & 0x0F) : n - 1);
        break;
    case 1: {  // first frame
        size_t total = ((size_t)(d[0] & 0x0F) << 8) | d[1];
        if (n < 8 || total > sizeof(s_diag.buf)) {
            s_diag.len = 0;
            break;
        }
        s_diag.len = total;
        memcpy(s_diag.buf, &d[2], 6);
        s_diag.got = 6;
        const uint8_t fc[3] = {0x30, 0x00, 0x00};  // continua, senza blocchi né pause
        twai_message_t r = frame(BME_ID_DIAG_RESP, fc, 3);
        tx_now(&r);
        break;
    }
    case 2:  // consecutive frame
        if (!s_diag.len) {
            break;
        }
        for (int i = 1; i < n && s_diag.got < s_diag.len; i++) {
            s_diag.buf[s_diag.got++] = d[i];
        }
        if (s_diag.got >= s_diag.len) {
            diag_request(s_diag.buf, s_diag.len);
            s_diag.len = 0;
        }
        break;
    default:
        break;
    }
}

static void handle(const twai_message_t *m)
{
    if (is_ours(m, BME_ID_DIAG_REQ)) {
        on_diag(m);
    } else if (is_ours(m, BME_ID_BODY_STATUS)) {
        on_status(m);
    } else if (is_ours(m, BME_ID_BODY_PROXI)) {
        on_proxi_request();
    } else if (is_ours(m, BME_ID_BUTTONS)) {
        on_buttons(m);
    } else if (is_ours(m, BME_ID_RADIO_AUDIO)) {
        on_radio_audio(m);
    } else if (is_ours(m, BME_ID_RADIO_KEYS)) {
        on_radio_keys(m);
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
        is_ours(m, BME_ID_DIAG_REQ) || is_ours(m, BME_ID_RADIO_KEYS) ||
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

// Scorrimento del titolo sulla radio (BME_RADIO_COLS caratteri per riga)
static size_t s_scroll_pos;
static int s_scroll_hold;

// Artista senza le aggiunte dell'iPhone ("Natasha Bedingfield • Video Available")
static void clean_artist(const char *in, char *out, size_t outsize)
{
    strlcpy(out, in, outsize);
    char *dot = strstr(out, "\xE2\x80\xA2");  // •
    if (dot) {
        *dot = 0;
    }
}

// Riga 1 della radio: "TITOLO - ARTISTA", che scorre se non ci sta. Chiamata ogni BME_SCROLL_MS:
// con lo scorrimento ogni chiamata manda il testo spostato di un carattere, altrimenti lo ripete
// solo quando cambia o ogni BME_TEXT_REPEAT_MS.
static int64_t s_text_pause_until;  // "emu raw": il testo normale tace per 10 s


static void schedule_text(const bt_track_t *t, const char *folder, int64_t at)
{
    if (now_ms() < s_text_pause_until) {
        return;
    }
    bool have_track = t->connected && (t->title[0] || t->artist[0]);
    if (!have_track) {
        s_text_key[0] = 0;
        static const uint8_t idle[8] = BME_TEXT_IDLE;
        twai_message_t m = frame(BME_ID_TEXT, idle, 8);
        schedule(&m, at);
        return;
    }
    char artist[BT_META_MAX + 1], ti[64], ar[64], line[2 * 64 + 4];
    clean_artist(t->artist, artist, sizeof(artist));
    bme_text_normalize(t->title, 60, ti, sizeof(ti));
    bme_text_normalize(artist, 60, ar, sizeof(ar));
    view_t view = s_text_special ? VIEW_FOLDER : (view_t)s_view;
    if (view == VIEW_ARTIST && ti[0]) {
        strlcpy(line, ti, sizeof(line));  // l'artista va in riga 2
        folder = "";
    } else if (view == VIEW_TIME) {
        // serve una cartella non vuota (come nella prova riuscita): con quella vuota la radio
        // torna a "FOLDER:" dopo un attimo. Non si vede.
        snprintf(line, sizeof(line), "%s%s%s", ti, ti[0] && ar[0] ? " - " : "", ar);
        folder = BME_TEXT_TIME_FOLDER;
    } else {
        snprintf(line, sizeof(line), "%s%s%s", ti, ti[0] && ar[0] ? " - " : "", ar);
    }
    char key[sizeof(s_text_key)];
    snprintf(key, sizeof(key), "%d%s\x1f%s", view, folder, line);
    int64_t now = now_ms();
    bool changed = strcmp(key, s_text_key) != 0;
    // Vista TEMPO: la radio passa dal "FOLDER:" al tempo solo se il testo resta fermo per qualche
    // secondo, quindi niente scorrimento né ripetizioni: si manda solo al cambio
    bool scroll = view != VIEW_TIME && strlen(line) > BME_RADIO_COLS;
    if (!changed && (view == VIEW_TIME || (!scroll && now - s_text_last_ms < BME_TEXT_REPEAT_MS))) {
        return;
    }
    strlcpy(s_text_key, key, sizeof(s_text_key));
    s_text_last_ms = now;
    if (changed) {
        s_scroll_pos = 0;
        s_scroll_hold = BME_SCROLL_PAUSE;
        ui_printf("[emu] testo: %s%s%s\n", folder, folder[0] ? " | " : "", line);
    } else if (scroll) {
        if (s_scroll_hold > 0) {
            s_scroll_hold--;
        } else if (++s_scroll_pos >= strlen(line) + 3) {
            s_scroll_pos = 0;
            s_scroll_hold = BME_SCROLL_PAUSE;
        }
    }
    char win[BME_RADIO_COLS + 1];
    bme_text_scroll(line, s_scroll_pos, BME_RADIO_COLS, win, sizeof(win));
    bme_frame8_t f[BME_TEXT_MAX_FRAMES];
    size_t n = bme_text_music_window_x(folder, artist, win, view == VIEW_TIME ? BME_TEXT_EXTRA : NULL, f,
                                       BME_TEXT_MAX_FRAMES);
    for (size_t i = 0; i < n; i++) {
        twai_message_t m = frame(BME_ID_TEXT, f[i].data, 8);
        schedule(&m, at + (int64_t)i * BME_TEXT_GAP_MS);
    }
}

// Quadro: "TITOLO - ARTISTA" per un giro di scorrimento quando cambia il brano (o si passa alla
// nostra sorgente), poi il frame vuoto che restituisce il display al computer di bordo.
static char s_panel_key[2 * 64 + 4];
static size_t s_panel_pos;
static int s_panel_hold;
static bool s_panel_shown, s_panel_done;
static char s_panel_sent[BME_PANEL_COLS + 1];  // finestra ora sul quadro
static int64_t s_panel_done_ms;
static uint8_t s_panel_repeat_s = BME_PANEL_REPEAT_S;

static void panel_repeat_load(void)
{
    nvs_handle_t h;
    if (nvs_open("bme", NVS_READONLY, &h) == ESP_OK) {
        uint8_t v;
        if (nvs_get_u8(h, "panelrep", &v) == ESP_OK) {
            s_panel_repeat_s = v;
        }
        nvs_close(h);
    }
}

void bme_emu_set_panel_repeat(int seconds)
{
    s_panel_repeat_s = (uint8_t)(seconds < 0 ? 0 : seconds > 255 ? 255 : seconds);
    nvs_handle_t h;
    if (nvs_open("bme", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "panelrep", s_panel_repeat_s);
        nvs_commit(h);
        nvs_close(h);
    }
}

int bme_emu_get_panel_repeat(void)
{
    return s_panel_repeat_s;
}

static void make_line(const bt_track_t *t, char *line, size_t size)
{
    char artist[BT_META_MAX + 1], ti[64], ar[64];
    clean_artist(t->artist, artist, sizeof(artist));
    bme_text_normalize(t->title, 60, ti, sizeof(ti));
    bme_text_normalize(artist, 60, ar, sizeof(ar));
    snprintf(line, size, "%s%s%s", ti, ti[0] && ar[0] ? " - " : "", ar);
}

static void schedule_panel(const bt_track_t *t, bool want, int64_t at)
{
    char line[sizeof(s_panel_key)];
    line[0] = 0;
    if (want && t->connected) {
        make_line(t, line, sizeof(line));
    }
    if (!line[0]) {
        if (s_panel_shown) {
            static const uint8_t zero[8] = {0};
            twai_message_t m = frame(BME_ID_TEXT, zero, 8);
            schedule(&m, at);
            s_panel_shown = false;
        }
        s_panel_key[0] = 0;
        return;
    }
    if (strcmp(line, s_panel_key)) {
        strlcpy(s_panel_key, line, sizeof(s_panel_key));
        s_panel_pos = 0;
        s_panel_hold = BME_SCROLL_PAUSE;
        s_panel_done = false;
    } else if (s_panel_done) {
        if (!s_panel_repeat_s || now_ms() - s_panel_done_ms < (int64_t)s_panel_repeat_s * 1000) {
            return;
        }
        s_panel_pos = 0;  // di nuovo da capo, dopo "MP play"
        s_panel_hold = BME_SCROLL_PAUSE;
        s_panel_done = false;
    } else if (s_panel_hold > 0) {
        s_panel_hold--;
    } else if (strlen(line) <= BME_PANEL_COLS || ++s_panel_pos >= strlen(line) + 3) {
        // giro finito: si toglie il testo dal quadro
        static const uint8_t zero[8] = {0};
        twai_message_t m = frame(BME_ID_TEXT, zero, 8);
        schedule(&m, at);
        s_panel_shown = false;
        s_panel_done = true;
        s_panel_done_ms = now_ms();
        return;
    }
    char win[BME_PANEL_COLS + 1];
    bme_text_scroll(line, s_panel_pos, BME_PANEL_COLS, win, sizeof(win));
    if (s_panel_shown && !strcmp(win, s_panel_sent)) {
        return;  // uguale a quello sul quadro: rimandarlo lo fa lampeggiare
    }
    strlcpy(s_panel_sent, win, sizeof(s_panel_sent));
    bme_frame8_t f[2];
    if (bme_text_panel_window(win, f, 2) != 2) {
        return;
    }
    for (int i = 0; i < 2; i++) {
        twai_message_t m = frame(BME_ID_TEXT, f[i].data, 8);
        schedule(&m, at + (int64_t)i * BME_TEXT_GAP_MS);
    }
    s_panel_shown = true;
}

static void periodic(int64_t now)
{
    static bool radio_only;
    bool alive = !s_net_active && radio_alive(now);
    if (alive != radio_only) {
        radio_only = alive;
        if (alive) ui_printf("[emu] rete in spegnimento ma radio accesa: si continua a trasmettere\n");
    }
    if (!bus_awake() || !(s_net_active || alive)) {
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
        strlcpy(folder, "BT", sizeof(folder));
        strlcpy(t.artist, t.pair_wait ? "PREMI OK" : "CONFERMA TEL", sizeof(t.artist));
        snprintf(t.title, sizeof(t.title), "PIN %06ld", (long)t.pair_pin);
    }
    // Telefono nuovo accoppiato: finita la finestra, "ACCOPPIATO" e il nome del telefono
    static uint32_t paired_seen;
    if (t.paired_seq != paired_seen) {
        if (paired_seen || t.paired_seq) {
            s_pair_until_ms = 0;
            menu_msg("ACCOPPIATO");
            strlcpy(s_menu_artist, t.paired_name, sizeof(s_menu_artist));
            ui_printf("[emu] accoppiato: %s\n", t.paired_name);
        }
        paired_seen = t.paired_seq;
    }
    // Menu della scheda (frecce della radio): la voce al posto del brano
    bool menu_item;
    const char *menu = menu_text(now, &menu_item);
    if (menu) {
        t.connected = true;
        t.pos_ms = BT_POS_UNKNOWN;
        strlcpy(folder, "MENU", sizeof(folder));  // dopo "FOLDER:" la radio ha 4 caratteri
        strlcpy(t.title, menu, sizeof(t.title));
        strlcpy(t.artist, menu_item ? "" : s_menu_artist, sizeof(t.artist));
    }
    // Accoppiamento chiesto con la freccia destra tenuta: il nome da cercare sul telefono
    if (t.pair_pin < 0 && now < s_pair_until_ms) {
        t.connected = true;
        t.pos_ms = BT_POS_UNKNOWN;
        strlcpy(folder, "BT", sizeof(folder));
        strlcpy(t.title, "ACCOPPIA", sizeof(t.title));
        strlcpy(t.artist, "DEDDAS PANDA", sizeof(t.artist));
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
        strlcpy(folder, "TEL", sizeof(folder));
        strlcpy(t.artist, voice ? "SIRI" : what[h.call < 5 ? h.call : 0], sizeof(t.artist));
        strlcpy(t.title, voice ? "" : h.name[0] ? h.name : h.number[0] ? h.number : "NUMERO PRIVATO", sizeof(t.title));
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

    s_text_special = menu || call || voice || t.pair_pin >= 0 || now < s_pair_until_ms;
    schedule_text(&t, folder, now + 400);
    schedule_text(&t, folder, now + 400 + BME_SCROLL_MS);
    bool panel = s_st.radio_bm == 1 || call || voice || t.pair_pin >= 0 || now < s_pair_until_ms;
    static bool menu_was;
    if (menu) {
        // il menu sul quadro col formato "menu" (frecce): il quadro lo tiene fisso, si manda al cambio
        menu_panel(menu, menu_item, now + 600);
        s_panel_shown = true;
        s_panel_key[0] = 0;  // all'uscita il brano riparte da capo (o si toglie)
    } else {
        if (menu_was) {
            s_panel_done = false;
            s_menu_sent[0] = 0;
            s_panel_sent[0] = 0;  // sul quadro c'era il menu
        }
        schedule_panel(&t, panel, now + 600);
        schedule_panel(&t, panel, now + 600 + BME_SCROLL_MS);
    }
    menu_was = menu != NULL;
}

// ---------------------------------------------------------------- auto-sleep

// Se abilitato (settings.sleep_auto_s > 0) e il bus tace da abbastanza tempo, manda il TJA1055 in
// go-to-sleep: INH si apre e il buck si spegne (vedi can_bus_sleep). Mai durante una chiamata, così
// non si taglia il vivavoce. Funziona anche con l'emulatore spento. Esce dallo sleep da solo al
// primo frame sul bus (lo risveglia il transceiver).
static void maybe_auto_sleep(int64_t now)
{
    // Risveglio con l'ESP32 ancora alimentato (USB): senza riavvio il CAN resterebbe fermo
    if (!can_bus_running() && can_bus_wake_pending()) {
        ESP_LOGI(EMU_TAG, "risveglio dal bus: riparte il CAN");
        settings_t *c = settings();
        can_bus_start(c->bus, c->bitrate, c->listen_only);
        s_last_rx_ms = now;  // il bus si è appena svegliato: niente sleep subito
    }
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
        key_check_long(now);
        key_poll(now);
        maybe_auto_sleep(now);
    }
}

// ---------------------------------------------------------------- API

void bme_emu_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_q = xQueueCreate(EVENT_QUEUE, sizeof(twai_message_t));
    s_st.radio_bm = -1;
    proxi_load();
    panel_repeat_load();
    view_load();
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

bool bme_emu_raw_text(uint8_t type, const char *spec)
{
    bme_frame8_t f[16];
    size_t n = bme_text_raw_stream(spec, type, f, 16);
    if (!n) {
        return false;
    }
    s_text_pause_until = now_ms() + 10000;
    s_text_key[0] = 0;  // dopo la pausa il testo normale riparte da capo
    for (size_t i = 0; i < n; i++) {
        if (i) {
            vTaskDelay(pdMS_TO_TICKS(BME_TEXT_GAP_MS));
        }
        twai_message_t m = frame(BME_ID_TEXT, f[i].data, 8);
        tx_now(&m);
        ui_printf("[emu] raw %02X%02X%02X%02X%02X%02X%02X%02X\n", f[i].data[0], f[i].data[1], f[i].data[2],
                  f[i].data[3], f[i].data[4], f[i].data[5], f[i].data[6], f[i].data[7]);
    }
    return true;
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
