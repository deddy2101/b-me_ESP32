// Consumatore dei frame in modalità monitor: log in formato candump e tabella degli ID visti.
//
// Formato di log (lo stesso di `candump -l`, quindi si riapre con canplayer, SavvyCAN, cantools):
//   (1234.567890) can0 0A394021#0102030405060708
// Le righe di testo dell'utente iniziano con "#" o con "[", così si filtrano con grep '^('.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/twai.h"

void monitor_init(void);
void monitor_on_frame(const twai_message_t *m, int64_t ts_us);

// Filtro software sul log: si stampano solo i frame con (id & mask) == (filter & mask)
void monitor_set_filter(uint32_t id, uint32_t mask);
void monitor_clear_filter(void);
bool monitor_get_filter(uint32_t *id, uint32_t *mask);

// Tabella degli ID: conteggio, periodo medio, ultimi dati, byte cambiati
void monitor_print_ids(void);
void monitor_clear_ids(void);

// Marca nel log (riga "# MARK n testo"), utile per ritrovare "qui ho premuto MEDIA"
void monitor_mark(const char *text);
