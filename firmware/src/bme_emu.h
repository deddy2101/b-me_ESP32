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
