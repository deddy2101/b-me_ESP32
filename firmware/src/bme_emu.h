// Emulatore del modulo Blue&Me (nodo 0x4021) sul B-CAN: risponde al body computer (stato e
// PROXI), manda i frame periodici (canale audio, tempo del brano, watchdog) e il testo del brano
// preso dal Bluetooth, e usa i tasti al volante e la sorgente della radio per comandare il telefono.
//
// ID e valori: tutti in bme_ids.h. Spento di default; in prova (EMU_DRY) stampa i frame senza
// trasmetterli. Trasmette solo con EMU_ON e il CAN in modo normale.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "settings.h"

void bme_emu_init(void);
void bme_emu_set_mode(emu_mode_t mode);
void bme_emu_set_log(bool on);

// Testo sul quadro (una volta) / cancellazione, dal task della console. Rispettano la modalità
// (in prova stampano soltanto, spento non fanno nulla).
void bme_emu_panel_text(const char *text, bool menu);
void bme_emu_panel_clear(void);
// Esperimento: testo alla radio con tipo a scelta, campi separati da '|'; ferma per 10 s il testo normale
bool bme_emu_raw_text(uint8_t type, const char *spec);
// Brano sul quadro: dopo ogni giro si toglie e si rimanda dopo seconds s (0 = una volta a brano)
void bme_emu_set_panel_repeat(int seconds);
int bme_emu_get_panel_repeat(void);

// Testo del brano fisso al posto di quello del Bluetooth (NULL, NULL = torna al Bluetooth) e
// cartella mostrata davanti al brano ("" = nessuna). Non salvati: al riavvio si riparte dal Bluetooth.
void bme_emu_set_title(const char *artist, const char *title);
void bme_emu_set_folder(const char *folder);
// Canale audio richiesto alla radio forzato (es. BME_AUDIO_PHONE), -1 = automatico. Non salvato.
void bme_emu_set_channel(int ch);

typedef struct {
    emu_mode_t mode;
    bool transmitting;     // EMU_ON e CAN in modo normale
    bool bus_awake;        // traffico visto negli ultimi BME_BUS_SLEEP_MS
    uint32_t tx_ok, tx_fail;
    uint32_t status_req, status_replies;
    uint32_t proxi_req, proxi_replies;
    bool proxi_known;
    uint8_t proxi[6];
    int radio_bm;          // -1 = mai visto, 0 = altra sorgente, 1 = sorgente Blue&Me
    uint16_t last_buttons;
} bme_emu_stats_t;

void bme_emu_get_stats(bme_emu_stats_t *st);
