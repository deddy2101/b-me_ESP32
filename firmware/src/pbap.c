#include "pbap.h"

#include <ctype.h>
#include <string.h>

#include "bt_work.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_pbac_api.h"
#include "hfp.h"
#include "nvs.h"
#include "ui.h"

static const char *TAG = "pbap";

#define LINE_MAX_ 160
#define MATCH_DIGITS 9  // si confrontano le ultime 9 cifre (+39 371... = 371...)

typedef struct {
    esp_pbac_event_t event;
    bool connected;
    esp_pbac_conn_hdl_t handle;
    int result;
    bool final;
} pb_evt_t;

static struct {
    bool connected, busy, found;
    esp_pbac_conn_hdl_t handle;
    char number[HFP_NUMBER_MAX];  // numero cercato
    char want[MATCH_DIGITS + 1];  // sue ultime cifre
    char queued[HFP_NUMBER_MAX];  // richiesta arrivata durante una ricerca
    char line[LINE_MAX_];
    size_t line_len;
    bool card_match;
    char fn[48];
    uint16_t cards;
    uint8_t peer[6];
    bool have_peer, connecting;
    bool listing;                 // fase 1: ricerca fatta dal telefono; fase 2: rubrica intera
    int64_t t0;
} s;

// ---------------------------------------------------------------- memoria dei nomi trovati (NVS)
#define CACHE_N 16
typedef struct {
    char digits[MATCH_DIGITS + 1];
    char name[39];
} cache_t;  // 48 byte
static cache_t s_cache[CACHE_N];  // [0] = il più recente
static bool s_cache_loaded;

static void cache_load(void)
{
    if (s_cache_loaded) {
        return;
    }
    s_cache_loaded = true;
    nvs_handle_t h;
    if (nvs_open("pbap", NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(s_cache);
        if (nvs_get_blob(h, "cache", s_cache, &len) != ESP_OK || len != sizeof(s_cache)) {
            memset(s_cache, 0, sizeof(s_cache));
        }
        nvs_close(h);
    }
}

static const char *cache_find(const char *digits)
{
    cache_load();
    for (int i = 0; i < CACHE_N; i++) {
        if (s_cache[i].digits[0] && !strcmp(s_cache[i].digits, digits)) {
            return s_cache[i].name;
        }
    }
    return NULL;
}

static void cache_put(const char *digits, const char *name)
{
    cache_load();
    int i = 0;
    while (i < CACHE_N - 1 && strcmp(s_cache[i].digits, digits)) {
        i++;
    }
    if (!strcmp(s_cache[i].digits, digits) && !strcmp(s_cache[i].name, name) && i == 0) {
        return;
    }
    memmove(&s_cache[1], &s_cache[0], i * sizeof(cache_t));
    strlcpy(s_cache[0].digits, digits, sizeof(s_cache[0].digits));
    strlcpy(s_cache[0].name, name, sizeof(s_cache[0].name));
    nvs_handle_t h;
    if (nvs_open("pbap", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "cache", s_cache, sizeof(s_cache));
        nvs_commit(h);
        nvs_close(h);
    }
}

static void found(const char *name, const char *how)
{
    s.found = true;
    ui_printf("[pbap] %s = %s (%s, %lld ms)\n", s.number, name, how, (long long)((esp_timer_get_time() - s.t0) / 1000));
    hfp_set_name(s.number, name);
    cache_put(s.want, name);
}

static void last_digits(const char *in, char *out)
{
    char d[48];
    size_t n = 0;
    for (; *in && n < sizeof(d) - 1; in++) {
        if (isdigit((unsigned char)*in)) {
            d[n++] = *in;
        }
    }
    d[n] = 0;
    strlcpy(out, n > MATCH_DIGITS ? d + n - MATCH_DIGITS : d, MATCH_DIGITS + 1);
}

// "Rossi\, Mario" -> "Rossi, Mario"
static void unescape(const char *in, char *out, size_t size)
{
    size_t n = 0;
    for (; *in && n + 1 < size; in++) {
        if (*in == '\\' && in[1]) {
            in++;
        }
        out[n++] = *in;
    }
    out[n] = 0;
}

static void on_line(const char *l)
{
    if (s.found) {
        return;
    }
    if (!strncasecmp(l, "BEGIN:VCARD", 11)) {
        s.card_match = false;
        s.fn[0] = 0;
        s.cards++;
    } else if (!strncasecmp(l, "FN", 2) && (l[2] == ':' || l[2] == ';')) {
        const char *v = strchr(l, ':');
        if (v) {
            unescape(v + 1, s.fn, sizeof(s.fn));
        }
    } else if (!strncasecmp(l, "TEL", 3) && (l[3] == ':' || l[3] == ';')) {
        const char *v = strchr(l, ':');
        char d[MATCH_DIGITS + 1];
        if (v) {
            last_digits(v + 1, d);
            if (strlen(d) >= 6 && !strcmp(d, s.want)) {
                s.card_match = true;
            }
        }
    } else if (!strncasecmp(l, "END:VCARD", 9)) {
        if (s.card_match && s.fn[0]) {
            found(s.fn, "rubrica intera");
        }
    }
}

// Riga del vCard-listing: <card handle="12.vcf" name="Pitta;Simo;;;"/>
static void on_listing_line(const char *l)
{
    if (s.found) {
        return;
    }
    const char *v = strstr(l, "name=\"");
    if (!v) {
        return;
    }
    v += 6;
    const char *end = strchr(v, '"');
    if (!end) {
        return;
    }
    // "Cognome;Nome;..." -> "Nome Cognome"
    char raw[48], parts[2][40] = {{0}};
    size_t n = (size_t)(end - v) < sizeof(raw) - 1 ? (size_t)(end - v) : sizeof(raw) - 1;
    memcpy(raw, v, n);
    raw[n] = 0;
    char *semi = strchr(raw, ';');
    if (semi) {
        *semi = 0;
        char *first = semi + 1;
        char *semi2 = strchr(first, ';');
        if (semi2) {
            *semi2 = 0;
        }
        strlcpy(parts[0], first, sizeof(parts[0]));
    }
    strlcpy(parts[1], raw, sizeof(parts[1]));
    char name[96];
    snprintf(name, sizeof(name), "%s%s%s", parts[0], parts[0][0] && parts[1][0] ? " " : "", parts[1]);
    // entità XML più comuni
    char *amp;
    while ((amp = strstr(name, "&amp;"))) {
        memmove(amp + 1, amp + 5, strlen(amp + 5) + 1);
    }
    while ((amp = strstr(name, "&apos;"))) {
        *amp = '\'';
        memmove(amp + 1, amp + 6, strlen(amp + 6) + 1);
    }
    if (name[0]) {
        found(name, "ricerca del telefono");
    }
}

static void feed(const uint8_t *d, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        char c = (char)d[i];
        if (c == '\r') {
            continue;
        }
        if (c == '\n') {
            s.line[s.line_len] = 0;
            if (s.listing) {
                on_listing_line(s.line);
            } else {
                on_line(s.line);
            }
            s.line_len = 0;
        } else if (s.line_len < sizeof(s.line) - 1) {
            s.line[s.line_len++] = c;
        }
    }
}

static void start_full(void)
{
    s.listing = false;
    s.card_match = false;
    s.line_len = 0;
    s.cards = 0;
    esp_pbac_pull_phone_book_app_param_t ap = {0};
    ap.include_property_selector = 1;
    ap.property_selector = (1ULL << 1) | (1ULL << 7);  // FN, TEL
    ap.include_format = 1;
    ap.format = 0x01;  // vCard 3.0: testo in UTF-8
    if (esp_pbac_pull_phone_book(s.handle, "telecom/pb.vcf", &ap) == ESP_OK) {
        s.busy = true;
    } else {
        ui_printf("[pbap] richiesta della rubrica fallita\n");
    }
}

static void start(const char *number)
{
    strlcpy(s.number, number, sizeof(s.number));
    last_digits(number, s.want);
    s.found = false;
    s.line_len = 0;
    s.t0 = esp_timer_get_time();
    // fase 1: la ricerca per numero la fa il telefono (veloce, se il formato coincide)
    static char value[HFP_NUMBER_MAX];
    strlcpy(value, number, sizeof(value));
    esp_pbac_pull_vcard_listing_app_param_t ap = {0};
    ap.include_search_property = 1;
    ap.search_property = 0x01;  // numero
    ap.include_search_value = 1;
    ap.search_value = value;
    ap.include_max_list_count = 1;
    ap.max_list_count = 1;
    s.listing = true;
    if (esp_pbac_pull_vcard_listing(s.handle, "telecom/pb", &ap) == ESP_OK) {
        s.busy = true;
    } else {
        start_full();
    }
}

static void pb_work(uint16_t event, void *param)
{
    pb_evt_t *e = param;
    switch (event) {
    case ESP_PBAC_CONNECTION_STATE_EVT:
        s.connected = e->connected;
        s.connecting = false;
        s.busy = false;
        if (e->connected) {
            s.handle = e->handle;
            ui_printf("[pbap] rubrica del telefono collegata\n");
            if (s.queued[0]) {
                char q[HFP_NUMBER_MAX];
                strlcpy(q, s.queued, sizeof(q));
                s.queued[0] = 0;
                start(q);
            }
        } else {
            ui_printf("[pbap] rubrica scollegata (motivo 0x%x)%s\n", e->result,
                      e->result == ESP_PBAC_FORBIDDEN || e->result == ESP_PBAC_UNAUTHORIZED
                          ? ": sull'iPhone attiva 'Sincronizza contatti'" : "");
        }
        break;
    case ESP_PBAC_PULL_VCARD_LISTING_RESPONSE_EVT:
        if (e->final || e->result != ESP_PBAC_SUCCESS) {
            feed((const uint8_t *)"\n", 1);
            if (!s.found) {
                ui_printf("[pbap] la ricerca del telefono non trova %s (0x%x, %lld ms): scorro la rubrica\n", s.number,
                          e->result, (long long)((esp_timer_get_time() - s.t0) / 1000));
                start_full();
            } else {
                s.busy = false;
            }
        }
        break;
    case ESP_PBAC_PULL_PHONE_BOOK_RESPONSE_EVT:
        if (e->result != ESP_PBAC_SUCCESS) {
            ui_printf("[pbap] il telefono ha rifiutato la rubrica (0x%x)%s\n", e->result,
                      e->result == ESP_PBAC_FORBIDDEN ? ": attiva 'Sincronizza contatti'" : "");
            s.busy = false;
            break;
        }
        // i dati li ha già scorsi pb_cb
        if (e->final) {
            feed((const uint8_t *)"\n", 1);
            s.busy = false;
            if (!s.found) {
                ui_printf("[pbap] %s non è in rubrica (%u contatti, %lld ms)\n", s.number, s.cards,
                          (long long)((esp_timer_get_time() - s.t0) / 1000));
            }
            if (s.queued[0] && strcmp(s.queued, s.number)) {
                char q[HFP_NUMBER_MAX];
                strlcpy(q, s.queued, sizeof(q));
                s.queued[0] = 0;
                start(q);
            }
            s.queued[0] = 0;
        }
        break;
    default:
        break;
    }
}

static void pb_cb(esp_pbac_event_t event, esp_pbac_param_t *p)
{
    if (!p) {
        return;
    }
    pb_evt_t e = {.event = event};
    const uint8_t *data = NULL;
    switch (event) {
    case ESP_PBAC_CONNECTION_STATE_EVT:
        e.connected = p->conn_stat.connected;
        e.handle = p->conn_stat.handle;
        e.result = p->conn_stat.reason;
        break;
    case ESP_PBAC_PULL_PHONE_BOOK_RESPONSE_EVT:
        e.result = p->pull_phone_book_rsp.result;
        e.final = p->pull_phone_book_rsp.final;
        data = p->pull_phone_book_rsp.data;
        break;
    case ESP_PBAC_PULL_VCARD_LISTING_RESPONSE_EVT:
        e.result = p->pull_vcard_listing_rsp.result;
        e.final = p->pull_vcard_listing_rsp.final;
        if (e.result == ESP_PBAC_SUCCESS && p->pull_vcard_listing_rsp.data) {
            feed(p->pull_vcard_listing_rsp.data, p->pull_vcard_listing_rsp.data_len);
        }
        if (!e.final && e.result == ESP_PBAC_SUCCESS) {
            return;
        }
        break;
    default:
        return;
    }
    if (event == ESP_PBAC_PULL_PHONE_BOOK_RESPONSE_EVT && e.result == ESP_PBAC_SUCCESS && data) {
        // la rubrica arriva a pezzi: si scorre qui, nel task di Bluedroid, senza copiarla
        feed(data, p->pull_phone_book_rsp.data_len);
        if (!e.final) {
            return;
        }
    }
    bt_work_post(pb_work, event, &e, sizeof(e));
}

esp_err_t pbap_init(void)
{
    ESP_RETURN_ON_ERROR(esp_pbac_register_callback(pb_cb), TAG, "callback");
    ESP_RETURN_ON_ERROR(esp_pbac_init(), TAG, "init");
    return ESP_OK;
}

void pbap_connect(const uint8_t bda[6])
{
    memcpy(s.peer, bda, 6);
    s.have_peer = true;
    if (s.connected || s.connecting) {
        return;
    }
    esp_bd_addr_t a;
    memcpy(a, bda, 6);
    if (esp_pbac_connect(a) == ESP_OK) {
        s.connecting = true;
    } else {
        ui_printf("[pbap] connessione alla rubrica non partita\n");
    }
}

void pbap_lookup(const char *number)
{
    if (!number || !number[0]) {
        return;
    }
    char d[MATCH_DIGITS + 1];
    last_digits(number, d);
    const char *known = cache_find(d);
    if (known) {
        // nome subito dalla memoria; la rubrica lo riconferma (o lo aggiorna) in background
        hfp_set_name(number, known);
        ui_printf("[pbap] %s = %s (memoria)\n", number, known);
    }
    if (!s.connected || s.busy) {
        strlcpy(s.queued, number, sizeof(s.queued));
        if (!s.connected) {
            // l'iPhone chiude la rubrica quando non serve: la si riapre alla chiamata
            ui_printf("[pbap] rubrica non collegata: la ricollego\n");
            if (s.have_peer) {
                pbap_connect(s.peer);
            }
        }
        return;
    }
    start(number);
}

bool pbap_connected(void)
{
    return s.connected;
}
