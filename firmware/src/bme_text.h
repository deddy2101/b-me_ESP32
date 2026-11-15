// Codifica del testo Blue&Me (0A39xxxx): caratteri da 6 bit, mappa di Montefoschi (TextMessage.py).
// C puro, senza dipendenze ESP-IDF: si prova anche sul PC (firmware/test/test_bme_text.c).
#pragma once

#include <stddef.h>
#include <stdint.h>

#define BME_TEXT_MAX_FRAMES 8

typedef struct {
    uint8_t data[8];
} bme_frame8_t;

// Brano: cartella (può essere NULL), artista (max 14 caratteri), titolo (max 18).
// Ritorna il numero di frame (0 = errore).
size_t bme_text_music(const char *folder, const char *artist, const char *title, bme_frame8_t *out, size_t max);

// Testo sul quadro: 2 frame, al massimo 16 caratteri (Montefoschi tronca a 14). menu = con le
// frecce del menu. Ritorna 2 (0 = errore).
size_t bme_text_panel(const char *text, int menu, bme_frame8_t *out, size_t max);

// Normalizza una stringa UTF-8 nell'alfabeto del quadro, come normalize_string di Montefoschi:
// spazi finali tolti, maiuscole, accenti tolti, caratteri sconosciuti -> spazio, spazi doppi
// ridotti, al massimo maxlen caratteri. In uscita ° e § restano come byte 0xB0 e 0xA7.
// Ritorna la lunghezza scritta.
size_t bme_text_normalize(const char *in, size_t maxlen, char *out, size_t outsize);
