// Uscita sulla console (UART0). In modalità slcan l'uscita "umana" tace: sulla seriale
// devono passare solo i frame del protocollo, che usano ui_raw().
#pragma once

#include <stdbool.h>
#include <stddef.h>

void ui_init(void);

// Testo per l'utente; ignorato quando la console è in slcan
void ui_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// Byte grezzi, sempre trasmessi (slcan, log dei frame)
void ui_raw(const char *buf, size_t len);

// true = console in modalità slcan (niente log, niente testo)
void ui_set_quiet(bool quiet);
bool ui_quiet(void);
