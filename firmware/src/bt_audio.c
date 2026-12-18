#include "bt_audio.h"

#include <stdlib.h>
#include <string.h>

#include "audio_out.h"
#include "bt_work.h"
#include "esp_a2dp_api.h"
#include "esp_avrc_api.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_check.h"
#include "esp_gap_bt_api.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hfp.h"
#include "nvs.h"
#include "ui.h"
#include "wm8960.h"

static const char *TAG = "bt";

#define META_MASK (ESP_AVRC_MD_ATTR_TITLE | ESP_AVRC_MD_ATTR_ARTIST | ESP_AVRC_MD_ATTR_ALBUM | \
                   ESP_AVRC_MD_ATTR_PLAYING_TIME)
#define RECONNECT_DELAY_MS 3000
#define PLAY_STATUS_MS     1000  // GetPlayStatus: l'iPhone non manda PLAY_POS_CHANGED
#define VOLUME_DEFAULT     100

static struct {
    bt_track_t t;
    uint8_t peer[6];
    bool avrc_ct_connected;
    esp_avrc_rn_evt_cap_mask_t peer_rn_cap;
    uint8_t volume;
    uint8_t tl;
    bool verbose;
    bool vol_ntf;        // il telefono aspetta la notifica di cambio volume
    bool vol_capable;    // il telefono ha registrato almeno una volta la notifica del volume
    bool allow_discover;
    bool pair_mode;        // accoppiamento chiesto: visibile anche con un telefono collegato
    int hold_key;        // tasto tenuto premuto: niente rilascio automatico (-1 = nessuno)
    int64_t discover_until_ms;  // fine della finestra di visibilità
    int32_t pair_pin;    // -1 = nessun accoppiamento in corso
    uint8_t pair_bda[6];
    bool pair_wait;      // CFM_REQ non ancora risposto (modo manuale)
    bool pair_manual;
    bool pin_off;        // senza codice (Just Works): niente confronto numerico
    int64_t pair_until_ms;  // il codice resta sul quadro fino a qui
    bool parked;         // chiave tolta: telefono staccato e non connettibile (vedi bt_audio_park)
    bool reconnecting;   // reconnect_task in corso
} s;

static SemaphoreHandle_t s_lock;
#define LOCK()   xSemaphoreTakeRecursive(s_lock, portMAX_DELAY)
#define UNLOCK() xSemaphoreGiveRecursive(s_lock)

#define PAIR_SHOW_MS   30000  // il codice resta sul quadro al massimo 30 s
#define PAIR_DONE_MS   3000   // ...e 3 s dopo la fine dell'accoppiamento
#define RECONNECT_TRY_MS 12000

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

// ---------------------------------------------------------------- telefoni salvati (NVS)
// "lru": i mac dei telefoni, dal più recente. Con "last" delle versioni precedenti si parte da lì.

#define LRU_MAX (BT_MAX_PHONES + 3)

static int lru_load(uint8_t list[LRU_MAX][6])
{
    nvs_handle_t h;
    if (nvs_open("bt", NVS_READONLY, &h) != ESP_OK) {
        return 0;
    }
    size_t len = LRU_MAX * 6;
    int n = 0;
    if (nvs_get_blob(h, "lru", list, &len) == ESP_OK) {
        n = (int)(len / 6);
    } else {
        len = 6;
        n = nvs_get_blob(h, "last", list[0], &len) == ESP_OK && len == 6;
    }
    nvs_close(h);
    return n;
}

static void lru_save(uint8_t list[LRU_MAX][6], int n)
{
    nvs_handle_t h;
    if (nvs_open("bt", NVS_READWRITE, &h) == ESP_OK) {
        if (n > 0) {
            nvs_set_blob(h, "lru", list, (size_t)n * 6);
        } else {
            nvs_erase_key(h, "lru");
        }
        nvs_erase_key(h, "last");
        nvs_commit(h);
        nvs_close(h);
    }
}

static int lru_find(uint8_t list[LRU_MAX][6], int n, const uint8_t addr[6])
{
    for (int i = 0; i < n; i++) {
        if (!memcmp(list[i], addr, 6)) {
            return i;
        }
    }
    return -1;
}

// addr in cima (add) o fuori dalla lista
static void lru_update(const uint8_t addr[6], bool add)
{
    uint8_t list[LRU_MAX][6];
    int n = lru_load(list);
    int i = lru_find(list, n, addr);
    if (i >= 0) {
        memmove(list[i], list[i + 1], (size_t)(n - i - 1) * 6);
        n--;
    }
    if (add) {
        memmove(list[1], list[0], (size_t)(n < LRU_MAX ? n : LRU_MAX - 1) * 6);
        memcpy(list[0], addr, 6);
        n = n < LRU_MAX ? n + 1 : LRU_MAX;
    }
    lru_save(list, n);
}

static bool last_peer_get(uint8_t addr[6])
{
    uint8_t list[LRU_MAX][6];
    if (lru_load(list) == 0) {
        return false;
    }
    memcpy(addr, list[0], 6);
    return true;
}

// Al massimo BT_MAX_PHONES accoppiati: si tolgono prima quelli che non sono nella lista, poi i
// meno recenti. Mai il telefono collegato.
static void enforce_limit(void)
{
    int n = esp_bt_gap_get_bond_device_num();
    if (n <= BT_MAX_PHONES) {
        return;
    }
    esp_bd_addr_t *bonds = malloc(sizeof(esp_bd_addr_t) * n);
    if (!bonds || esp_bt_gap_get_bond_device_list(&n, bonds) != ESP_OK) {
        free(bonds);
        return;
    }
    uint8_t list[LRU_MAX][6];
    int ln = lru_load(list);
    while (n > BT_MAX_PHONES) {
        int victim = -1, worst = -1;
        for (int i = 0; i < n; i++) {
            if (s.t.connected && !memcmp(bonds[i], s.peer, 6)) {
                continue;
            }
            int rank = lru_find(list, ln, bonds[i]);
            rank = rank < 0 ? LRU_MAX : rank;  // non in lista = il più vecchio
            if (rank > worst) {
                worst = rank;
                victim = i;
            }
        }
        if (victim < 0) {
            break;
        }
        uint8_t *v = bonds[victim];
        ui_printf("[bt] troppi telefoni: cancello %02X:%02X:%02X:%02X:%02X:%02X\n", v[0], v[1], v[2], v[3], v[4], v[5]);
        esp_bt_gap_remove_bond_device(v);
        int li = lru_find(list, ln, v);
        if (li >= 0) {
            memmove(list[li], list[li + 1], (size_t)(ln - li - 1) * 6);
            ln--;
        }
        memmove(bonds[victim], bonds[victim + 1], (size_t)(n - victim - 1) * sizeof(esp_bd_addr_t));
        n--;
    }
    lru_save(list, ln);
    free(bonds);
}

// ---------------------------------------------------------------- dispatch dei callback

// I callback arrivano nel contesto dello stack: si copia il parametro e si elabora in un task
// nostro, dove si possono chiamare le API senza bloccare Bluedroid.
typedef void (*work_fn_t)(uint16_t event, void *param);
typedef struct {
    work_fn_t fn;
    uint16_t event;
    void *param;
    bool meta;  // param è un esp_avrc_ct_cb_param_t con attr_text da copiare in profondità
} work_t;

static QueueHandle_t s_work_q;

static void work_post(work_fn_t fn, uint16_t event, const void *param, size_t size, bool meta)
{
    work_t w = {.fn = fn, .event = event, .meta = meta};
    if (param && size) {
        w.param = malloc(size);
        if (!w.param) {
            return;
        }
        memcpy(w.param, param, size);
        if (meta) {
            esp_avrc_ct_cb_param_t *p = w.param;
            uint8_t *text = p->meta_rsp.attr_text;
            p->meta_rsp.attr_text = NULL;
            if (text) {
                p->meta_rsp.attr_text = malloc(p->meta_rsp.attr_length + 1);
                if (p->meta_rsp.attr_text) {
                    memcpy(p->meta_rsp.attr_text, text, p->meta_rsp.attr_length);
                    p->meta_rsp.attr_text[p->meta_rsp.attr_length] = 0;
                }
            }
        }
    }
    if (xQueueSend(s_work_q, &w, 0) != pdTRUE) {
        if (meta && w.param) {
            free(((esp_avrc_ct_cb_param_t *)w.param)->meta_rsp.attr_text);
        }
        free(w.param);
    }
}

void bt_work_post(bt_work_fn_t fn, uint16_t event, const void *param, size_t size)
{
    work_post(fn, event, param, size, false);
}

static void work_task(void *arg)
{
    work_t w;
    for (;;) {
        if (xQueueReceive(s_work_q, &w, portMAX_DELAY) == pdTRUE) {
            w.fn(w.event, w.param);
            if (w.meta && w.param) {
                free(((esp_avrc_ct_cb_param_t *)w.param)->meta_rsp.attr_text);
            }
            free(w.param);
        }
    }
}

static void fmt_time(char *buf, size_t size, uint32_t ms)
{
    if (ms == BT_POS_UNKNOWN) {
        snprintf(buf, size, "--:--");
    } else {
        snprintf(buf, size, "%lu:%02lu", (unsigned long)(ms / 60000), (unsigned long)(ms / 1000 % 60));
    }
}

static const char *play_name(uint8_t p)
{
    switch (p) {
    case BT_PLAY_STOPPED: return "stop";
    case BT_PLAY_PLAYING: return "play";
    case BT_PLAY_PAUSED:  return "pausa";
    case BT_PLAY_FWD_SEEK: return ">>";
    case BT_PLAY_REV_SEEK: return "<<";
    default:              return "?";
    }
}

static void print_pos(void)
{
    if (!s.verbose) {
        return;
    }
    char a[12], b[12];
    fmt_time(a, sizeof(a), s.t.pos_ms);
    fmt_time(b, sizeof(b), s.t.duration_ms);
    ui_printf("[bt] %s %s / %s\n", play_name(s.t.play), a, b);
}

// ---------------------------------------------------------------- GAP

static bool discoverable_now(void)
{
    // pair_mode: chiesto dall'utente (freccia avanti tenuta), visibile anche con un telefono collegato
    return (!s.t.connected || s.pair_mode) && s.allow_discover && now_ms() < s.discover_until_ms;
}

static void apply_scan_mode(void)
{
    static int last = -1;
    bool disc = discoverable_now();
    if (disc != last) {
        if (last >= 0) {
            ui_printf("[bt] %s\n", disc ? "visibile per l'accoppiamento" : "non più visibile (solo telefoni accoppiati)");
        }
        last = disc;
    }
    // Parcheggiata: non connettibile, così il telefono non si ricollega da solo e salva la
    // posizione dell'auto (salvo un accoppiamento chiesto apposta)
    bool conn = disc || !s.parked;
    esp_bt_gap_set_scan_mode(conn ? ESP_BT_CONNECTABLE : ESP_BT_NON_CONNECTABLE,
                             disc ? ESP_BT_GENERAL_DISCOVERABLE : ESP_BT_NON_DISCOVERABLE);
}

static void pair_start(const uint8_t bda[6], uint32_t pin, bool wait)
{
    LOCK();
    memcpy(s.pair_bda, bda, 6);
    s.pair_pin = (int32_t)(pin % 1000000);
    s.pair_wait = wait;
    s.pair_until_ms = now_ms() + PAIR_SHOW_MS;
    UNLOCK();
    ui_printf("[bt] accoppiamento: codice %06lu%s\n", (unsigned long)(pin % 1000000),
              wait ? " (bt pin ok / bt pin no per confermare)" : ", conferma sul telefono");
}

static void gap_work(uint16_t event, void *param)
{
    esp_bt_gap_cb_param_t *p = param;
    switch (event) {
    case ESP_BT_GAP_CFM_REQ_EVT:
        pair_start(p->cfm_req.bda, p->cfm_req.num_val, s.pair_manual);
        break;
    case ESP_BT_GAP_KEY_NOTIF_EVT:
        pair_start(p->key_notif.bda, p->key_notif.passkey, false);
        break;
    case ESP_BT_GAP_AUTH_CMPL_EVT:
        LOCK();
        s.pair_wait = false;
        if (s.pair_pin >= 0) {
            s.pair_until_ms = now_ms() + PAIR_DONE_MS;
        }
        UNLOCK();
        if (p->auth_cmpl.stat == ESP_BT_STATUS_SUCCESS) {
            uint8_t list[LRU_MAX][6];
            int n = lru_load(list);
            bool is_new = lru_find(list, n, p->auth_cmpl.bda) < 0;
            ui_printf("[bt] accoppiato con '%s'%s\n", p->auth_cmpl.device_name, is_new ? " (nuovo)" : "");
            if (is_new || s.pair_mode) {
                // telefono nuovo, o accoppiamento chiesto dall'utente (anche lo stesso telefono
                // riaccoppiato): fatto, la scheda torna invisibile
                LOCK();
                s.t.paired_seq++;
                strlcpy(s.t.paired_name, (const char *)p->auth_cmpl.device_name, sizeof(s.t.paired_name));
                s.pair_mode = false;
                s.discover_until_ms = 0;
                apply_scan_mode();
                UNLOCK();
            }
            lru_update(p->auth_cmpl.bda, true);
            enforce_limit();
        } else {
            ui_printf("[bt] autenticazione fallita: %d\n", p->auth_cmpl.stat);
        }
        break;
    case ESP_BT_GAP_READ_REMOTE_NAME_EVT:
        if (p->read_rmt_name.stat == ESP_BT_STATUS_SUCCESS) {
            LOCK();
            strlcpy(s.t.peer_name, (const char *)p->read_rmt_name.rmt_name, sizeof(s.t.peer_name));
            UNLOCK();
            ui_printf("[bt] telefono: %s\n", p->read_rmt_name.rmt_name);
        }
        break;
    default:
        break;
    }
}

static void gap_cb(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param)
{
    switch (event) {
    case ESP_BT_GAP_CFM_REQ_EVT:
        // Confronto numerico: il codice va sul quadro; in automatico si accetta subito e
        // l'utente conferma sul telefono dopo averlo confrontato
        if (!s.pair_manual) {
            esp_bt_gap_ssp_confirm_reply(param->cfm_req.bda, true);
        }
        work_post(gap_work, event, param, sizeof(*param), false);
        break;
    case ESP_BT_GAP_KEY_NOTIF_EVT:
    case ESP_BT_GAP_AUTH_CMPL_EVT:
    case ESP_BT_GAP_READ_REMOTE_NAME_EVT:
        work_post(gap_work, event, param, sizeof(*param), false);
        break;
    default:
        break;
    }
}

// ---------------------------------------------------------------- A2DP

static uint32_t sbc_rate(uint8_t samp_freq)
{
    switch (samp_freq) {
    case ESP_A2D_SBC_CIE_SF_16K: return 16000;
    case ESP_A2D_SBC_CIE_SF_32K: return 32000;
    case ESP_A2D_SBC_CIE_SF_44K: return 44100;
    case ESP_A2D_SBC_CIE_SF_48K: return 48000;
    default:                     return 0;
    }
}

// Solo i dati del brano: lo stato di riproduzione resta (al cambio brano il telefono continua a
// suonare e non rimanda PLAY_STATUS_CHANGE)
static void reset_track(void)
{
    s.t.title[0] = s.t.artist[0] = s.t.album[0] = 0;
    s.t.duration_ms = BT_POS_UNKNOWN;
    s.t.pos_ms = BT_POS_UNKNOWN;
}

// All'accensione e alla chiave inserita: i telefoni salvati, dal più recente, finché uno risponde
static void reconnect_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS((uint32_t)(uintptr_t)arg));
    uint8_t list[LRU_MAX][6];
    int n = lru_load(list);
    for (int i = 0; i < n && i < BT_MAX_PHONES && !s.t.connected && !s.parked; i++) {
        ui_printf("[bt] riconnessione a %02X:%02X:%02X:%02X:%02X:%02X (%d/%d)\n", list[i][0], list[i][1],
                  list[i][2], list[i][3], list[i][4], list[i][5], i + 1, n);
        if (esp_a2d_sink_connect(list[i]) != ESP_OK) {
            continue;
        }
        for (int t = 0; t < RECONNECT_TRY_MS / 500 && !s.t.connected; t++) {
            vTaskDelay(pdMS_TO_TICKS(500));
        }
    }
    s.reconnecting = false;
    vTaskDelete(NULL);
}

static void reconnect_start(uint32_t delay_ms)
{
    LOCK();
    bool go = !s.reconnecting && !s.t.connected && !s.parked;
    if (go) {
        s.reconnecting = true;
    }
    UNLOCK();
    if (go && xTaskCreatePinnedToCore(reconnect_task, "bt_reconn", 3072, (void *)(uintptr_t)delay_ms, 4, NULL, 0) !=
                  pdPASS) {
        s.reconnecting = false;
    }
}

static void a2d_work(uint16_t event, void *param)
{
    esp_a2d_cb_param_t *p = param;
    switch (event) {
    case ESP_A2D_PROF_STATE_EVT:
        if (p->a2d_prof_stat.init_state == ESP_A2D_INIT_SUCCESS) {
            reconnect_start(RECONNECT_DELAY_MS);
        }
        break;

    case ESP_A2D_CONNECTION_STATE_EVT:
        LOCK();
        if (p->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTED) {
            memcpy(s.peer, p->conn_stat.remote_bda, 6);
            s.t.connected = true;
            s.t.peer_name[0] = 0;
            lru_update(s.peer, true);
            reset_track();
            apply_scan_mode();
            esp_bt_gap_read_remote_name(s.peer);
            hfp_connect(s.peer);  // di solito lo apre il telefono; se no lo chiediamo noi
            ui_printf("[bt] connesso a %02X:%02X:%02X:%02X:%02X:%02X\n", s.peer[0], s.peer[1], s.peer[2], s.peer[3],
                      s.peer[4], s.peer[5]);
        } else if (p->conn_stat.state == ESP_A2D_CONNECTION_STATE_DISCONNECTED) {
            bool was = s.t.connected;
            s.t.connected = false;
            s.vol_ntf = s.vol_capable = false;
            s.hold_key = -1;
            s.t.play = BT_PLAY_STOPPED;
            s.t.streaming = false;
            reset_track();
            audio_out_flush();
            apply_scan_mode();
            if (was) {
                ui_printf("[bt] disconnesso\n");
            }
        }
        UNLOCK();
        break;

    case ESP_A2D_AUDIO_STATE_EVT:
        LOCK();
        s.t.streaming = p->audio_stat.state == ESP_A2D_AUDIO_STATE_STARTED;
        if (s.t.streaming && s.t.play == BT_PLAY_STOPPED) {
            // AVRCP non ha ancora detto niente (la notifica arriva solo ai cambi): se l'audio
            // parte, il telefono sta suonando
            s.t.play = BT_PLAY_PLAYING;
        }
        if (!s.t.streaming) {
            audio_out_flush();
        }
        UNLOCK();
        ui_printf("[bt] audio %s\n", s.t.streaming ? "avviato" : "fermo");
        break;

    case ESP_A2D_AUDIO_CFG_EVT: {
        uint32_t rate = sbc_rate(p->audio_cfg.mcc.cie.sbc_info.samp_freq);
        ui_printf("[bt] SBC %lu Hz\n", (unsigned long)rate);
        if (rate && !hfp_audio_active()) {  // in chiamata la frequenza è quella della voce
            audio_out_set_rate(rate);
            if (wm8960_present()) {
                wm8960_set_rate(rate);
            }
            LOCK();
            s.t.sample_rate = rate;
            UNLOCK();
        }
        break;
    }
    default:
        break;
    }
}

static void a2d_cb(esp_a2d_cb_event_t event, esp_a2d_cb_param_t *param)
{
    work_post(a2d_work, event, param, sizeof(*param), false);
}

static void a2d_data_cb(const uint8_t *data, uint32_t len)
{
    if (hfp_audio_active()) {
        return;  // in chiamata il buffer porta la voce, a un'altra frequenza
    }
    audio_out_push(data, len);
}

// ---------------------------------------------------------------- AVRCP controller

static uint8_t next_tl(void)
{
    uint8_t tl = s.tl;
    s.tl = (s.tl + 1) % (ESP_AVRC_TRANS_LABEL_MAX + 1);
    return tl;
}

static void register_rn(uint8_t event_id, uint32_t param)
{
    if (esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, &s.peer_rn_cap, event_id)) {
        esp_avrc_ct_send_register_notification_cmd(next_tl(), event_id, param);
    }
}

static void request_metadata(void)
{
    esp_avrc_ct_send_metadata_cmd(next_tl(), META_MASK);
}

static void meta_attr(const esp_avrc_ct_cb_param_t *p)
{
    if (!p->meta_rsp.attr_text) {
        return;
    }
    const char *text = (const char *)p->meta_rsp.attr_text;
    switch (p->meta_rsp.attr_id) {
    case ESP_AVRC_MD_ATTR_TITLE:
        strlcpy(s.t.title, text, sizeof(s.t.title));
        if (s.verbose) ui_printf("[bt] titolo:  %s\n", text);
        break;
    case ESP_AVRC_MD_ATTR_ARTIST:
        strlcpy(s.t.artist, text, sizeof(s.t.artist));
        if (s.verbose) ui_printf("[bt] artista: %s\n", text);
        break;
    case ESP_AVRC_MD_ATTR_ALBUM:
        strlcpy(s.t.album, text, sizeof(s.t.album));
        if (s.verbose) ui_printf("[bt] album:   %s\n", text);
        break;
    case ESP_AVRC_MD_ATTR_PLAYING_TIME:
        s.t.duration_ms = text[0] ? (uint32_t)atol(text) : BT_POS_UNKNOWN;
        break;
    default:
        break;
    }
}

static void avrc_ct_work(uint16_t event, void *param)
{
    esp_avrc_ct_cb_param_t *p = param;
    LOCK();
    switch (event) {
    case ESP_AVRC_CT_CONNECTION_STATE_EVT:
        s.avrc_ct_connected = p->conn_stat.connected;
        if (p->conn_stat.connected) {
            esp_avrc_ct_send_get_rn_capabilities_cmd(next_tl());
        } else {
            s.peer_rn_cap.bits = 0;
        }
        break;

    case ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT:
        s.peer_rn_cap.bits = p->get_rn_caps_rsp.evt_set.bits;
        if (s.verbose) ui_printf("[bt] notifiche AVRCP del telefono: %04X\n", s.peer_rn_cap.bits);
        register_rn(ESP_AVRC_RN_TRACK_CHANGE, 0);
        register_rn(ESP_AVRC_RN_PLAY_STATUS_CHANGE, 0);
        register_rn(ESP_AVRC_RN_PLAY_POS_CHANGED, 1);  // ogni secondo
        request_metadata();
        break;

    case ESP_AVRC_CT_METADATA_RSP_EVT:
        meta_attr(p);
        break;

    case ESP_AVRC_CT_PLAY_STATUS_RSP_EVT: {
        uint32_t len = p->play_status_rsp.song_length;
        uint32_t pos = p->play_status_rsp.song_position;
        if (len && len != BT_POS_UNKNOWN) {
            s.t.duration_ms = len;
        }
        s.t.pos_ms = pos;  // 0xFFFFFFFF = non disponibile, come BT_POS_UNKNOWN
        if (p->play_status_rsp.play_status != ESP_AVRC_PLAYBACK_ERROR) {
            s.t.play = p->play_status_rsp.play_status;
        }
        break;
    }

    case ESP_AVRC_CT_CHANGE_NOTIFY_EVT:
        // Le notifiche sono one-shot: vanno registrate di nuovo a ogni evento
        switch (p->change_ntf.event_id) {
        case ESP_AVRC_RN_TRACK_CHANGE:
            reset_track();
            s.t.pos_ms = 0;
            if (s.verbose) ui_printf("[bt] --- brano nuovo\n");
            request_metadata();
            register_rn(ESP_AVRC_RN_TRACK_CHANGE, 0);
            break;
        case ESP_AVRC_RN_PLAY_STATUS_CHANGE:
            s.t.play = p->change_ntf.event_parameter.playback;
            print_pos();
            register_rn(ESP_AVRC_RN_PLAY_STATUS_CHANGE, 0);
            break;
        case ESP_AVRC_RN_PLAY_POS_CHANGED:
            s.t.pos_ms = p->change_ntf.event_parameter.play_pos;
            print_pos();
            register_rn(ESP_AVRC_RN_PLAY_POS_CHANGED, 1);
            break;
        default:
            break;
        }
        break;

    case ESP_AVRC_CT_PASSTHROUGH_RSP_EVT:
        // Pressione accettata: ora il rilascio (salvo i tasti tenuti premuti)
        if (p->psth_rsp.key_state == ESP_AVRC_PT_CMD_STATE_PRESSED && p->psth_rsp.key_code != s.hold_key) {
            esp_avrc_ct_send_passthrough_cmd(next_tl(), p->psth_rsp.key_code, ESP_AVRC_PT_CMD_STATE_RELEASED);
        }
        break;
    default:
        break;
    }
    UNLOCK();
}

// Chiede posizione e stato al telefono ogni secondo finché AVRCP è collegato
static void play_status_task(void *arg)
{
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(PLAY_STATUS_MS));
        LOCK();
        if (s.t.connected && s.avrc_ct_connected) {
            esp_avrc_ct_send_get_play_status_cmd(next_tl());
        }
        // fine della finestra di visibilità e del codice sul quadro
        static bool was_disc;
        bool disc = discoverable_now();
        if (disc != was_disc) {
            was_disc = disc;
            apply_scan_mode();
        }
        if (s.pair_pin >= 0 && now_ms() > s.pair_until_ms) {
            if (s.pair_wait) {
                esp_bt_gap_ssp_confirm_reply(s.pair_bda, false);
                ui_printf("[bt] accoppiamento non confermato: rifiutato\n");
            }
            s.pair_pin = -1;
            s.pair_wait = false;
        }
        UNLOCK();
    }
}

static void avrc_ct_cb(esp_avrc_ct_cb_event_t event, esp_avrc_ct_cb_param_t *param)
{
    work_post(avrc_ct_work, event, param, sizeof(*param), event == ESP_AVRC_CT_METADATA_RSP_EVT);
}

// ---------------------------------------------------------------- AVRCP target (volume assoluto)

static void avrc_tg_work(uint16_t event, void *param)
{
    esp_avrc_tg_cb_param_t *p = param;
    LOCK();
    switch (event) {
    case ESP_AVRC_TG_SET_ABSOLUTE_VOLUME_CMD_EVT:
        s.volume = p->set_abs_vol.volume;
        audio_out_set_volume(s.volume);
        break;
    case ESP_AVRC_TG_REGISTER_NOTIFICATION_EVT:
        if (p->reg_ntf.event_id == ESP_AVRC_RN_VOLUME_CHANGE) {
            s.vol_ntf = true;
            s.vol_capable = true;
            esp_avrc_rn_param_t rn = {.volume = s.volume};
            esp_avrc_tg_send_rn_rsp(ESP_AVRC_RN_VOLUME_CHANGE, ESP_AVRC_RN_RSP_INTERIM, &rn);
        }
        break;
    default:
        break;
    }
    UNLOCK();
}

static void avrc_tg_cb(esp_avrc_tg_cb_event_t event, esp_avrc_tg_cb_param_t *param)
{
    switch (event) {
    case ESP_AVRC_TG_SET_ABSOLUTE_VOLUME_CMD_EVT:
    case ESP_AVRC_TG_REGISTER_NOTIFICATION_EVT:
        work_post(avrc_tg_work, event, param, sizeof(*param), false);
        break;
    default:
        break;
    }
}

// ---------------------------------------------------------------- API

void bt_audio_get(bt_track_t *out)
{
    LOCK();
    *out = s.t;
    memcpy(out->peer_mac, s.peer, 6);
    out->avrc = s.avrc_ct_connected;
    out->volume = s.volume;
    out->vol_sync = s.vol_capable;
    out->discoverable = discoverable_now();
    out->pair_pin = s.pair_pin;
    out->pair_wait = s.pair_wait;
    UNLOCK();
    out->bonded = esp_bt_gap_get_bond_device_num();
}

static uint8_t cmd_key(bt_cmd_t cmd)
{
    switch (cmd) {
    case BT_CMD_PLAY:     return ESP_AVRC_PT_CMD_PLAY;
    case BT_CMD_PAUSE:    return ESP_AVRC_PT_CMD_PAUSE;
    case BT_CMD_NEXT:     return ESP_AVRC_PT_CMD_FORWARD;
    case BT_CMD_STOP:     return ESP_AVRC_PT_CMD_STOP;
    case BT_CMD_VOL_UP:   return ESP_AVRC_PT_CMD_VOL_UP;
    case BT_CMD_VOL_DOWN: return ESP_AVRC_PT_CMD_VOL_DOWN;
    case BT_CMD_FFWD:     return ESP_AVRC_PT_CMD_FAST_FORWARD;
    case BT_CMD_REWIND:   return ESP_AVRC_PT_CMD_REWIND;
    default:              return ESP_AVRC_PT_CMD_BACKWARD;
    }
}

esp_err_t bt_audio_cmd(bt_cmd_t cmd)
{
    LOCK();
    esp_err_t err = ESP_OK;
    if (!s.t.connected || !s.avrc_ct_connected) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        if (cmd == BT_CMD_PLAY_PAUSE) {
            cmd = s.t.play == BT_PLAY_PLAYING ? BT_CMD_PAUSE : BT_CMD_PLAY;
        }
        err = esp_avrc_ct_send_passthrough_cmd(next_tl(), cmd_key(cmd), ESP_AVRC_PT_CMD_STATE_PRESSED);
    }
    UNLOCK();
    return err;
}

void bt_audio_forget_all(void)
{
    int n = esp_bt_gap_get_bond_device_num();
    if (n > 0) {
        esp_bd_addr_t *list = malloc(sizeof(esp_bd_addr_t) * n);
        if (list && esp_bt_gap_get_bond_device_list(&n, list) == ESP_OK) {
            for (int i = 0; i < n; i++) {
                esp_bt_gap_remove_bond_device(list[i]);
            }
        }
        free(list);
    }
    lru_save(NULL, 0);
}

void bt_audio_set_pair_manual(bool manual)
{
    s.pair_manual = manual;
    nvs_handle_t h;
    if (nvs_open("bt", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "pairman", manual);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void apply_iocap(void)
{
    // Display + sì/no: confronto numerico col codice sul quadro; senza codice: Just Works
    esp_bt_io_cap_t iocap = s.pin_off ? ESP_BT_IO_CAP_NONE : ESP_BT_IO_CAP_IO;
    esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE, &iocap, sizeof(iocap));
}

void bt_audio_set_pin(bool on)
{
    s.pin_off = !on;
    apply_iocap();
    nvs_handle_t h;
    if (nvs_open("bt", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "pinoff", s.pin_off);
        nvs_commit(h);
        nvs_close(h);
    }
}

bool bt_audio_get_pin(void)
{
    return !s.pin_off;
}

bool bt_audio_get_pair_manual(void)
{
    return s.pair_manual;
}

esp_err_t bt_audio_pair_reply(bool accept)
{
    LOCK();
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (s.pair_wait) {
        err = esp_bt_gap_ssp_confirm_reply(s.pair_bda, accept);
        s.pair_wait = false;
        if (!accept) {
            s.pair_pin = -1;
        }
    }
    UNLOCK();
    return err;
}

int bt_audio_phones(uint8_t out[][6], int max)
{
    uint8_t list[LRU_MAX][6];
    int n = lru_load(list);
    n = n < max ? n : max;
    memcpy(out, list, (size_t)n * 6);
    return n;
}

esp_err_t bt_audio_hold(bt_cmd_t cmd, bool down)
{
    LOCK();
    esp_err_t err = ESP_OK;
    uint8_t key = cmd_key(cmd);
    if (!s.t.connected || !s.avrc_ct_connected) {
        err = ESP_ERR_INVALID_STATE;
    } else if (down) {
        s.hold_key = key;
        err = esp_avrc_ct_send_passthrough_cmd(next_tl(), key, ESP_AVRC_PT_CMD_STATE_PRESSED);
    } else {
        err = esp_avrc_ct_send_passthrough_cmd(next_tl(), key, ESP_AVRC_PT_CMD_STATE_RELEASED);
    }
    if (!down) {
        s.hold_key = -1;  // anche se l'invio è fallito: niente tasti incastrati
    }
    UNLOCK();
    return err;
}

void bt_audio_set_volume(uint8_t volume)
{
    if (volume > 127) {
        volume = 127;
    }
    LOCK();
    s.volume = volume;
    audio_out_set_volume(volume);
    if (s.vol_ntf) {
        // La notifica è one-shot: il telefono la registra di nuovo dopo averla ricevuta
        s.vol_ntf = false;
        esp_avrc_rn_param_t rn = {.volume = volume};
        esp_avrc_tg_send_rn_rsp(ESP_AVRC_RN_VOLUME_CHANGE, ESP_AVRC_RN_RSP_CHANGED, &rn);
    }
    UNLOCK();
}

esp_err_t bt_audio_disconnect(void)
{
    LOCK();
    esp_err_t err = s.t.connected ? esp_a2d_sink_disconnect(s.peer) : ESP_ERR_INVALID_STATE;
    UNLOCK();
    hfp_disconnect();
    return err;
}

void bt_audio_park(bool on)
{
    LOCK();
    bool changed = s.parked != on;
    s.parked = on;
    apply_scan_mode();
    UNLOCK();
    if (!changed) {
        return;
    }
    if (on) {
        ui_printf("[bt] chiave tolta: telefono staccato, non connettibile fino alla chiave\n");
        bt_audio_disconnect();
    } else {
        ui_printf("[bt] chiave inserita: riconnessione\n");
        reconnect_start(0);
    }
}

esp_err_t bt_audio_connect_last(void)
{
    uint8_t last[6];
    if (s.t.connected) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!last_peer_get(last)) {
        return ESP_ERR_NOT_FOUND;
    }
    return esp_a2d_sink_connect(last);
}

void bt_audio_pair_mode(void)
{
    LOCK();
    s.allow_discover = true;
    s.pair_mode = true;
    s.discover_until_ms = now_ms() + BT_DISCOVER_WINDOW_S * 1000LL;
    apply_scan_mode();
    UNLOCK();
}

void bt_audio_set_discoverable(bool on)
{
    LOCK();
    s.allow_discover = on;
    s.pair_mode = false;
    if (on) {
        s.discover_until_ms = now_ms() + BT_DISCOVER_WINDOW_S * 1000LL;
    }
    apply_scan_mode();
    UNLOCK();
}

void bt_audio_set_verbose(bool on)
{
    s.verbose = on;
}

esp_err_t bt_audio_init(const char *name)
{
    s_lock = xSemaphoreCreateRecursiveMutex();
    s_work_q = xQueueCreate(24, sizeof(work_t));
    s.volume = VOLUME_DEFAULT;
    s.verbose = true;
    s.allow_discover = true;
    s.discover_until_ms = BT_DISCOVER_WINDOW_S * 1000LL;
    s.hold_key = -1;
    s.pair_pin = -1;
    nvs_handle_t h;
    if (nvs_open("bt", NVS_READONLY, &h) == ESP_OK) {
        uint8_t v = 0;
        if (nvs_get_u8(h, "pairman", &v) == ESP_OK) {
            s.pair_manual = v;
        }
        if (nvs_get_u8(h, "pinoff", &v) == ESP_OK) {
            s.pin_off = v;
        }
        nvs_close(h);
    }
    reset_track();
    audio_out_set_volume(s.volume);
    audio_out_set_apply_volume(false);  // il volume lo fa la radio
    xTaskCreatePinnedToCore(work_task, "bt_work", 4096, NULL, 8, NULL, 0);
    xTaskCreatePinnedToCore(play_status_task, "bt_status", 2560, NULL, 4, NULL, 0);

    ESP_RETURN_ON_ERROR(esp_bt_controller_mem_release(ESP_BT_MODE_BLE), TAG, "mem release");
    esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_bt_controller_init(&bt_cfg), TAG, "controller init");
    ESP_RETURN_ON_ERROR(esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT), TAG, "controller enable");
    esp_bluedroid_config_t bd_cfg = BT_BLUEDROID_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_bluedroid_init_with_cfg(&bd_cfg), TAG, "bluedroid init");
    ESP_RETURN_ON_ERROR(esp_bluedroid_enable(), TAG, "bluedroid enable");

    esp_bt_gap_register_callback(gap_cb);
    esp_bt_gap_set_device_name(name);
    // Classe del dispositivo: Audio/Video, "Car audio" (minor 0x08), servizi Rendering + Audio + Telefonia
    esp_bt_cod_t cod = {.minor = 0x08, .major = ESP_BT_COD_MAJOR_DEV_AV,
                        .service = ESP_BT_COD_SRVC_RENDERING | ESP_BT_COD_SRVC_AUDIO | ESP_BT_COD_SRVC_TELEPHONY};
    esp_bt_gap_set_cod(cod, ESP_BT_SET_COD_ALL);
    apply_iocap();

    esp_avrc_ct_register_callback(avrc_ct_cb);
    ESP_RETURN_ON_ERROR(esp_avrc_ct_init(), TAG, "avrc ct");
    esp_avrc_tg_register_callback(avrc_tg_cb);
    ESP_RETURN_ON_ERROR(esp_avrc_tg_init(), TAG, "avrc tg");
    esp_avrc_rn_evt_cap_mask_t caps = {0};
    esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_SET, &caps, ESP_AVRC_RN_VOLUME_CHANGE);
    esp_avrc_tg_set_rn_evt_cap(&caps);

    esp_a2d_register_callback(a2d_cb);
    ESP_RETURN_ON_ERROR(esp_a2d_sink_init(), TAG, "a2dp sink");
    esp_a2d_sink_register_data_callback(a2d_data_cb);
    if (hfp_init() != ESP_OK) {
        ESP_LOGW(TAG, "vivavoce (HFP) non avviato: la musica funziona lo stesso");
    }

    apply_scan_mode();
    ESP_LOGI(TAG, "pronto: '%s', heap libero %lu", name, (unsigned long)esp_get_free_heap_size());
    return ESP_OK;
}
