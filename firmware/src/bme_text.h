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
// Esperimento: campi separati da '|' ("" = codice di fine) con il tipo del messaggio dato
size_t bme_text_raw_stream(const char *spec, uint8_t type, bme_frame8_t *out, size_t max);
size_t bme_text_music(const char *folder, const char *artist, const char *title, bme_frame8_t *out, size_t max);

// Come bme_text_music, ma il titolo è una finestra già normalizzata (bme_text_scroll), scritta
// senza togliere gli spazi in testa e in coda. Al massimo 18 caratteri.
// Con un quarto campo (extra): la radio della Panda toglie l'etichetta "FOLDER:" e in riga 2 mostra
// il tempo del brano (prova del 2026-12-08)
size_t bme_text_music_window_x(const char *folder, const char *artist, const char *window, const char *extra,
                               bme_frame8_t *out, size_t max);
size_t bme_text_music_window(const char *folder, const char *artist, const char *window, bme_frame8_t *out,
                             size_t max);

// Scorrimento: finestra di cols caratteri che parte da pos nel testo normalizzato seguito da 3
// spazi, e ricomincia. Se il testo ci sta intero lo copia com'è. Ritorna la lunghezza scritta.
size_t bme_text_scroll(const char *norm, size_t pos, size_t cols, char *out, size_t outsize);

// Testo sul quadro: 2 frame, al massimo 16 caratteri (Montefoschi tronca a 14). menu = con le
// frecce del menu. Ritorna 2 (0 = errore).
size_t bme_text_panel(const char *text, int menu, bme_frame8_t *out, size_t max);

// Come bme_text_panel, ma con una finestra già normalizzata scritta così com'è (spazi compresi)
size_t bme_text_panel_window(const char *window, bme_frame8_t *out, size_t max);

// Normalizza una stringa UTF-8 nell'alfabeto del quadro, come normalize_string di Montefoschi:
// spazi finali tolti, maiuscole, accenti tolti, caratteri sconosciuti -> spazio, spazi doppi
// ridotti, al massimo maxlen caratteri. In uscita ° e § restano come byte 0xB0 e 0xA7.
// Ritorna la lunghezza scritta.
size_t bme_text_normalize(const char *in, size_t maxlen, char *out, size_t outsize);
