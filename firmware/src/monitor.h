// Consumatore dei frame in modalità monitor: log in formato candump e tabella degli ID visti.
//
// Formato di log (lo stesso di `candump -l`, quindi si riapre con canplayer, SavvyCAN, cantools):
//   (1234.567890) can0 0A394021#0102030405060708
// Le righe di testo dell'utente iniziano con "#" o con "[", così si filtrano con grep '^('.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "driver/twai.h"

typedef struct {
    uint32_t id;
    bool ext;
    bool rtr;
    uint8_t len;
    uint8_t data[8];
    uint8_t changed;     // bit i = byte i cambiato almeno una volta
    uint32_t count;
    uint32_t changes;    // quante volte il contenuto è cambiato
    int64_t first_us;
    int64_t last_us;
} monitor_id_t;

void monitor_init(void);

// Copia di un pezzo della tabella degli ID (non ordinata) da start, al massimo max voci. Ritorna quante;
// *total = voci in tabella, *full = frame di ID nuovi persi.
size_t monitor_copy_ids(monitor_id_t *out, size_t start, size_t max, size_t *total, uint32_t *full);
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
