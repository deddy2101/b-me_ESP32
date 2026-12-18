// Vivavoce: HFP Hands-Free verso il telefono (vedi hfp.h).
// Stesso schema di bt_audio.c: i callback dello stack copiano il parametro e il lavoro (I2C del
// codec, cambio di frequenza) si fa nel task di lavoro. Solo i dati audio restano nel contesto
// dello stack: vanno e vengono dalle code di audio_out senza bloccare.
#include "hfp.h"

#include <stdlib.h>
#include <string.h>

#include "audio_out.h"
#include "bt_work.h"
#include "esp_check.h"
#include "esp_hf_client_api.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "pbap.h"
#include "freertos/FreeRTOS.h"
#include "ui.h"
#include "wm8960.h"

static const char *TAG = "hfp";

#define MIC_BOOST_DEFAULT 20
#define MIC_PGA_DEFAULT   0

static struct {
    hfp_state_t st;
    uint8_t peer[6];
    int ind_call;     // indicatore "call" del telefono (0/1)
    int ind_setup;    // indicatore "callsetup" (0 niente, 1 in arrivo, 2 composto, 3 squilla)
    uint32_t prev_rate;  // frequenza della musica, da ripristinare a fine chiamata
    bool prev_mic;       // il microfono era già acceso (prova da console)
    int prev_boost, prev_pga;
} s;

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_audio_on;  // letto dai callback dei dati

// Parametro + copia delle stringhe (nel parametro sono puntatori validi solo dentro il callback)
typedef struct {
    esp_hf_client_cb_param_t p;
    char str[HFP_NUMBER_MAX];
} hf_evt_t;

static const char *call_name(uint8_t c)
{
    switch (c) {
    case HFP_CALL_INCOMING: return "in arrivo";
    case HFP_CALL_DIALING: return "composto";
    case HFP_CALL_ALERTING: return "squilla dall'altra parte";
    case HFP_CALL_ACTIVE: return "in corso";
    default: return "nessuna";
    }
}

// ---------------------------------------------------------------- soppressione dell'eco
// La voce di chi chiama esce dalle casse e rientra nel microfono: senza niente la sente tornare.
// La cancellazione vera la fa aec.c (in audio_out, prima della FIFO del microfono); qui resta il
// soppressore del residuo, più leggero quando l'antieco ha già trovato l'eco. Half-duplex semplice: mentre arriva voce dal telefono (e per hang_ms dopo, il tempo che il
// suono fa casse -> abitacolo -> microfono) il microfono viene attenuato di att_db. Se chi guida
// parla più forte dell'eco prevista (livello del telefono * dt), il microfono resta aperto.
// Il guadagno cambia per rampe, in fretta in giù e piano in su, per non fare click.

static hfp_es_t s_es = {.on = true, .att_db = 30, .att_aec_db = 12, .hang_ms = 250, .thr = 300, .dt = 0};
static volatile int32_t s_far_level;    // media del modulo dell'ultimo pacchetto ricevuto
static volatile int64_t s_far_until_ms; // fino a qui il microfono resta attenuato
static int32_t s_es_gain = 32768;       // guadagno attuale del microfono, Q15
static uint32_t s_es_active_pkts;       // pacchetti del microfono attenuati (statistica)

static int32_t mean_abs(const int16_t *x, uint32_t n)
{
    int64_t sum = 0;
    for (uint32_t i = 0; i < n; i++) {
        sum += abs(x[i]);
    }
    return n ? (int32_t)(sum / n) : 0;
}

static int32_t db_to_q15(int att_db)  // -att_db dB in Q15
{
    int32_t g = 32768;
    for (int i = 0; i < att_db / 6; i++) {
        g >>= 1;  // -6 dB per passo: basta e non serve la virgola mobile nel contesto dello stack
    }
    return g;
}

static void es_far(const int16_t *x, uint32_t n)
{
    int32_t lvl = mean_abs(x, n);
    s_far_level = lvl;
    if (s_es.on && lvl >= s_es.thr) {
        s_far_until_ms = esp_timer_get_time() / 1000 + s_es.hang_ms;
    }
}

static void es_near(int16_t *x, uint32_t n)
{
    int32_t target = 32768;
    if (s_es.on && esp_timer_get_time() / 1000 < s_far_until_ms) {
        bool talk = s_es.dt > 0 && mean_abs(x, n) > s_far_level * s_es.dt;  // parla anche chi guida
        if (!talk) {
            target = db_to_q15(audio_aec_converged() ? s_es.att_aec_db : s_es.att_db);
            s_es_active_pkts++;
        }
    }
    int32_t g = s_es_gain;
    int32_t down = 32768 / 40, up = 32768 / 800;  // ~5 ms in giù, ~100 ms in su (a 8 kHz)
    for (uint32_t i = 0; i < n; i++) {
        if (g > target) {
            g = g - down < target ? target : g - down;
        } else if (g < target) {
            g = g + up > target ? target : g + up;
        }
        x[i] = (int16_t)((x[i] * g) >> 15);
    }
    s_es_gain = g;
}

void hfp_es_get(hfp_es_t *out, uint32_t *active_pkts)
{
    *out = s_es;
    if (active_pkts) {
        *active_pkts = s_es_active_pkts;
    }
}

void hfp_es_set(const hfp_es_t *es)
{
    s_es = *es;
    if (!s_es.on) {
        s_far_until_ms = 0;
    }
}

// ---------------------------------------------------------------- audio

static void incoming_cb(const uint8_t *buf, uint32_t len)
{
    es_far((const int16_t *)buf, len / 2);
    // PCM 16 bit mono -> stereo verso l'I2S
    static int16_t stereo[2 * 128];
    const int16_t *in = (const int16_t *)buf;
    uint32_t n = len / 2;
    while (n) {
        uint32_t k = n > 128 ? 128 : n;
        for (uint32_t i = 0; i < k; i++) {
            stereo[2 * i] = stereo[2 * i + 1] = in[i];
        }
        audio_out_push((const uint8_t *)stereo, k * 4);
        in += k;
        n -= k;
    }
    s.st.rx_bytes += len;
    // Lo stack chiede i campioni del microfono (outgoing_cb) a ogni pacchetto ricevuto
    esp_hf_client_outgoing_data_ready();
}

static uint32_t outgoing_cb(uint8_t *buf, uint32_t len)
{
    audio_call_mic_read((int16_t *)buf, len / 2);
    es_near((int16_t *)buf, len / 2);
    s.st.tx_bytes += len;
    return len;
}

static void audio_start(uint32_t rate)
{
    wm8960_state_t cd;
    wm8960_get_state(&cd);
    s.prev_rate = audio_out_get_rate();
    s.prev_mic = cd.mic;
    s.prev_boost = cd.mic_boost_db;
    s.prev_pga = cd.mic_pga_db;
    audio_out_set_tone(0, -12, 3);
    audio_out_flush();
    audio_out_set_rate(rate);
    if (cd.present) {
        wm8960_set_rate(rate);
        wm8960_set_mic(true, s.st.mic_boost, s.st.mic_pga);
    }
    audio_call_mode(true);
    s_es_gain = 32768;
    s_far_until_ms = 0;
    s_es_active_pkts = 0;
    s_audio_on = true;
}

static void audio_stop(void)
{
    s_audio_on = false;
    audio_call_mode(false);
    audio_out_flush();
    uint32_t rate = s.prev_rate ? s.prev_rate : 44100;
    audio_out_set_rate(rate);
    if (wm8960_present()) {
        wm8960_set_rate(rate);
        wm8960_set_mic(s.prev_mic, s.prev_boost, s.prev_pga);
    }
}

// ---------------------------------------------------------------- eventi

static void update_call(void)
{
    uint8_t c;
    if (s.ind_setup == ESP_HF_CALL_SETUP_STATUS_INCOMING && !s.ind_call) {
        c = HFP_CALL_INCOMING;
    } else if (s.ind_setup == ESP_HF_CALL_SETUP_STATUS_OUTGOING_DIALING) {
        c = HFP_CALL_DIALING;
    } else if (s.ind_setup == ESP_HF_CALL_SETUP_STATUS_OUTGOING_ALERTING) {
        c = HFP_CALL_ALERTING;
    } else if (s.ind_call) {
        c = HFP_CALL_ACTIVE;
    } else {
        c = HFP_CALL_IDLE;
    }
    portENTER_CRITICAL(&s_mux);
    // seconda chiamata in arrivo mentre una è attiva
    s.st.waiting = s.ind_call && s.ind_setup == ESP_HF_CALL_SETUP_STATUS_INCOMING;
    bool changed = c != s.st.call;
    s.st.call = c;
    if (c == HFP_CALL_IDLE) {
        s.st.number[0] = 0;
        s.st.name[0] = 0;
        s.st.held = false;
    }
    portEXIT_CRITICAL(&s_mux);
    if (changed) {
        ui_printf("[hfp] chiamata: %s%s%s\n", call_name(c), s.st.number[0] ? " " : "", s.st.number);
        if (c == HFP_CALL_INCOMING || c == HFP_CALL_DIALING) {
            esp_hf_client_query_current_calls();  // numero anche se il telefono non manda CLIP
        }
    }
}

static void set_number(const char *n)
{
    if (!n || !n[0]) {
        return;
    }
    portENTER_CRITICAL(&s_mux);
    bool changed = strncmp(s.st.number, n, HFP_NUMBER_MAX) != 0;
    strlcpy(s.st.number, n, sizeof(s.st.number));
    if (changed) {
        s.st.name[0] = 0;
    }
    portEXIT_CRITICAL(&s_mux);
    if (changed) {
        ui_printf("[hfp] numero %s\n", n);
        pbap_lookup(n);
    }
}

void hfp_set_name(const char *number, const char *name)
{
    portENTER_CRITICAL(&s_mux);
    if (!strncmp(s.st.number, number, HFP_NUMBER_MAX)) {
        strlcpy(s.st.name, name, sizeof(s.st.name));
    }
    portEXIT_CRITICAL(&s_mux);
}

static void reset_state(void)
{
    portENTER_CRITICAL(&s_mux);
    s.st.connected = false;
    s.st.call = HFP_CALL_IDLE;
    s.st.held = s.st.waiting = s.st.vr = s.st.inband = false;
    s.st.number[0] = 0;
    s.st.name[0] = 0;
    s.st.signal = s.st.battery = -1;
    portEXIT_CRITICAL(&s_mux);
    s.ind_call = s.ind_setup = 0;
}

static void hf_work(uint16_t event, void *param)
{
    hf_evt_t *e = param;
    esp_hf_client_cb_param_t *p = &e->p;
    switch (event) {
    case ESP_HF_CLIENT_PROF_STATE_EVT:
        if (p->prof_stat.state == ESP_HF_INIT_SUCCESS) {
            esp_hf_client_register_data_callback(incoming_cb, outgoing_cb);
            ESP_LOGI(TAG, "pronto");
        }
        break;

    case ESP_HF_CLIENT_CONNECTION_STATE_EVT:
        if (p->conn_stat.state == ESP_HF_CLIENT_CONNECTION_STATE_SLC_CONNECTED) {
            memcpy(s.peer, p->conn_stat.remote_bda, 6);
            s.st.connected = true;
            ui_printf("[hfp] vivavoce collegato (funzioni del telefono 0x%lx)\n", (unsigned long)p->conn_stat.peer_feat);
            pbap_connect(s.peer);
        } else if (p->conn_stat.state == ESP_HF_CLIENT_CONNECTION_STATE_DISCONNECTED) {
            if (s_audio_on) {
                audio_stop();
                s.st.sco = HFP_SCO_OFF;
            }
            if (s.st.connected) {
                ui_printf("[hfp] vivavoce scollegato\n");
            }
            reset_state();
        }
        break;

    case ESP_HF_CLIENT_AUDIO_STATE_EVT:
        if (p->audio_stat.state == ESP_HF_CLIENT_AUDIO_STATE_CONNECTED ||
            p->audio_stat.state == ESP_HF_CLIENT_AUDIO_STATE_CONNECTED_MSBC) {
            bool msbc = p->audio_stat.state == ESP_HF_CLIENT_AUDIO_STATE_CONNECTED_MSBC;
            uint32_t rate = msbc ? 16000 : 8000;
            s.st.sco = msbc ? HFP_SCO_MSBC : HFP_SCO_CVSD;
            s.st.rx_bytes = s.st.tx_bytes = 0;
            if (!s_audio_on) {
                audio_start(rate);
            }
            ui_printf("[hfp] audio della chiamata sull'auto: %s, %lu Hz\n", msbc ? "mSBC" : "CVSD", (unsigned long)rate);
        } else if (p->audio_stat.state == ESP_HF_CLIENT_AUDIO_STATE_DISCONNECTED) {
            s.st.sco = HFP_SCO_OFF;
            if (s_audio_on) {
                audio_stop();
                ui_printf("[hfp] audio della chiamata chiuso (ricevuti %lu byte, mandati %lu)\n",
                          (unsigned long)s.st.rx_bytes, (unsigned long)s.st.tx_bytes);
            }
        }
        break;

    case ESP_HF_CLIENT_CIND_CALL_EVT:
        s.ind_call = p->call.status;
        update_call();
        break;
    case ESP_HF_CLIENT_CIND_CALL_SETUP_EVT:
        s.ind_setup = p->call_setup.status;
        update_call();
        break;
    case ESP_HF_CLIENT_CIND_CALL_HELD_EVT:
        s.st.held = p->call_held.status != ESP_HF_CALL_HELD_STATUS_NONE;
        break;
    case ESP_HF_CLIENT_CLIP_EVT:
    case ESP_HF_CLIENT_CLCC_EVT:
        set_number(e->str);
        break;
    case ESP_HF_CLIENT_CCWA_EVT:
        ui_printf("[hfp] seconda chiamata in attesa: %s\n", e->str[0] ? e->str : "numero sconosciuto");
        break;
    case ESP_HF_CLIENT_RING_IND_EVT:
        if (!s.st.inband) {
            ui_printf("[hfp] squilla\n");
        }
        break;
    case ESP_HF_CLIENT_BSIR_EVT:
        s.st.inband = p->bsir.state == ESP_HF_CLIENT_IN_BAND_RINGTONE_PROVIDED;
        break;
    case ESP_HF_CLIENT_BVRA_EVT:
        s.st.vr = p->bvra.value == ESP_HF_VR_STATE_ENABLED;
        ui_printf("[hfp] assistente vocale %s\n", s.st.vr ? "attivo" : "chiuso");
        break;
    case ESP_HF_CLIENT_VOLUME_CONTROL_EVT:
        if (p->volume_control.type == ESP_HF_VOLUME_CONTROL_TARGET_SPK) {
            s.st.spk_vol = p->volume_control.volume;
        }
        break;
    case ESP_HF_CLIENT_CIND_SIGNAL_STRENGTH_EVT:
        s.st.signal = p->signal_strength.value;
        break;
    case ESP_HF_CLIENT_CIND_BATTERY_LEVEL_EVT:
        s.st.battery = p->battery_level.value;
        break;
    case ESP_HF_CLIENT_AT_RESPONSE_EVT:
        if (p->at_response.code != ESP_HF_AT_RESPONSE_CODE_OK) {
            ui_printf("[hfp] il telefono ha risposto errore %d (cme %d)\n", p->at_response.code, p->at_response.cme);
        }
        break;
    default:
        break;
    }
}

static void hf_cb(esp_hf_client_cb_event_t event, esp_hf_client_cb_param_t *param)
{
    // RING (ESP_HF_CLIENT_RING_IND_EVT) arriva con param NULL: copiarlo manda in crash la scheda
    hf_evt_t e = {0};
    if (param) {
        e.p = *param;
    }
    const char *str = NULL;
    if (!param) {
        bt_work_post(hf_work, event, &e, sizeof(e));
        return;
    }
    switch (event) {
    case ESP_HF_CLIENT_CLIP_EVT: str = param->clip.number; break;
    case ESP_HF_CLIENT_CCWA_EVT: str = param->ccwa.number; break;
    case ESP_HF_CLIENT_CLCC_EVT: str = param->clcc.number; break;
    default: break;
    }
    if (str) {
        strlcpy(e.str, str, sizeof(e.str));
    }
    bt_work_post(hf_work, event, &e, sizeof(e));
}

// ---------------------------------------------------------------- API

esp_err_t hfp_init(void)
{
    s.st.mic_boost = MIC_BOOST_DEFAULT;
    s.st.mic_pga = MIC_PGA_DEFAULT;
    s.st.spk_vol = -1;
    reset_state();
    ESP_RETURN_ON_ERROR(esp_hf_client_register_callback(hf_cb), TAG, "callback");
    ESP_RETURN_ON_ERROR(esp_hf_client_init(), TAG, "init");
    if (pbap_init() != ESP_OK) {
        ESP_LOGW(TAG, "rubrica (PBAP) non disponibile");
    }
    return ESP_OK;
}

void hfp_get(hfp_state_t *st)
{
    portENTER_CRITICAL(&s_mux);
    *st = s.st;
    portEXIT_CRITICAL(&s_mux);
    audio_call_stats(&st->mic_drop, &st->mic_short);
}

bool hfp_audio_active(void)
{
    return s_audio_on;
}

esp_err_t hfp_connect(const uint8_t bda[6])
{
    if (s.st.connected) {
        return ESP_OK;
    }
    uint8_t a[6];
    memcpy(a, bda, 6);
    return esp_hf_client_connect(a);
}

esp_err_t hfp_disconnect(void)
{
    return s.st.connected ? esp_hf_client_disconnect(s.peer) : ESP_ERR_INVALID_STATE;
}

esp_err_t hfp_answer(void)
{
    return s.st.connected ? esp_hf_client_answer_call() : ESP_ERR_INVALID_STATE;
}

esp_err_t hfp_hangup(void)
{
    return s.st.connected ? esp_hf_client_reject_call() : ESP_ERR_INVALID_STATE;
}

esp_err_t hfp_dial(const char *number)
{
    if (!s.st.connected) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_hf_client_dial(number && number[0] ? number : NULL);
}

esp_err_t hfp_voice(bool on)
{
    if (!s.st.connected) {
        return ESP_ERR_INVALID_STATE;
    }
    return on ? esp_hf_client_start_voice_recognition() : esp_hf_client_stop_voice_recognition();
}

esp_err_t hfp_audio(bool on)
{
    if (!s.st.connected) {
        return ESP_ERR_INVALID_STATE;
    }
    return on ? esp_hf_client_connect_audio(s.peer) : esp_hf_client_disconnect_audio(s.peer);
}

void hfp_set_mic_gain(int boost_db, int pga_db)
{
    s.st.mic_boost = boost_db;
    s.st.mic_pga = pga_db;
    if (s_audio_on && wm8960_present()) {
        wm8960_set_mic(true, boost_db, pga_db);
    }
}

esp_err_t hfp_set_volume(int vol)
{
    if (!s.st.connected) {
        return ESP_ERR_INVALID_STATE;
    }
    if (vol < 0) vol = 0;
    if (vol > 15) vol = 15;
    s.st.spk_vol = vol;
    return esp_hf_client_volume_update(ESP_HF_VOLUME_CONTROL_TARGET_SPK, vol);
}
