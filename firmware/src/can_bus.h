// CAN tramite il controller TWAI dell'ESP32. Un solo controller, due transceiver: il driver si
// reinstalla sui pin del bus scelto (B-CAN o C-CAN).
//
// Sicurezza: in listen-only il controller non trasmette nulla (né ACK né error frame) e tiene TXD
// recessivo. Il TJA1055 non ha un modo solo-ricezione: è in modo normale ogni volta che il B-CAN è
// avviato, in standby quando è fermo. Per trasmettere serve il modo normale del TWAI.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "driver/twai.h"
#include "esp_err.h"
#include "settings.h"

typedef void (*can_rx_cb_t)(const twai_message_t *m, int64_t ts_us);

typedef struct {
    bool running;
    bus_id_t bus;
    uint32_t bitrate;
    bool listen_only;
    uint32_t rx_frames;      // ricevuti da quando è partito
    uint32_t rx_missed;      // persi: coda piena (console troppo lenta)
    uint32_t rx_overrun;     // persi: FIFO hardware
    uint32_t bus_errors;     // errori di bit/stuff/form visti sul bus (bitrate sbagliato?)
    uint32_t tx_failed;
    uint32_t tec, rec;       // contatori di errore del controller
    twai_state_t state;
    int err_n;               // ERR_N del TJA1055: 0 = guasto segnalato, 1 = ok, -1 = n/d
    bool tja_active;         // TJA1055 in modo normale (STB_N=1 EN=1); false = standby
} can_stats_t;

typedef struct {
    uint32_t bitrate;
    uint32_t frames;
    uint32_t errors;
} can_probe_t;

esp_err_t can_bus_init(void);
void can_bus_set_rx_cb(can_rx_cb_t cb);
// Secondo callback, chiamato prima di quello della console (monitor o slcan). Deve essere veloce:
// gira nel task di ricezione.
void can_bus_set_tap(can_rx_cb_t cb);

esp_err_t can_bus_start(bus_id_t bus, uint32_t bitrate, bool listen_only);
// Dopo can_bus_sleep: true se il transceiver segnala il risveglio dal bus (RXD/ERR_N bassi)
bool can_bus_wake_pending(void);
void can_bus_stop(void);
// Ferma il CAN e manda il TJA1055 in sleep (INH aperto: il buck si spegne)
void can_bus_sleep(void);
bool can_bus_running(void);

// Solo in modo normale (non listen-only)
esp_err_t can_bus_send(const twai_message_t *m);

void can_bus_get_stats(can_stats_t *st);

bool can_bus_bitrate_supported(uint32_t bitrate);
const uint32_t *can_bus_bitrates(size_t *n);

// Prova tutti i bitrate in listen-only per window_ms ciascuno. Riempie probes (una voce per
// bitrate, al massimo max) e ritorna il bitrate migliore (0 = nessun traffico valido).
// Lascia il bus fermo: il chiamante lo riavvia.
uint32_t can_bus_autobaud(bus_id_t bus, uint32_t window_ms, can_probe_t *probes, size_t max, size_t *count);

const char *can_bus_name(bus_id_t bus);

// Prova del transceiver senza bus: controller in modo NO_ACK, frame con auto-ricezione. Ogni frame
// esce da TXD, passa per il transceiver e deve tornare identico da RXD. TRASMETTE: solo al banco,
// con il cavo staccato dall'auto. Lascia il bus fermo: il chiamante lo riavvia.
typedef struct {
    int rxd_idle;        // RXD a controller fermo, transceiver in modo normale (atteso 1 = recessivo)
    int err_n_idle;      // ERR_N allo stesso momento
    int sent, tx_ok, rx_ok, rx_bad;
    uint32_t bus_errors, tec;
    twai_state_t state;
    int err_n;           // ERR_N dopo la prova
} can_selftest_t;

esp_err_t can_bus_selftest(bus_id_t bus, uint32_t bitrate, int count, can_selftest_t *r);
