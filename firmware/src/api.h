// Righe per il cruscotto (host/bme): JSON su una riga, preceduto da "@". Il resto della console
// (testo "#", "[bt]", log candump) resta com'è, così si legge anche con un terminale qualsiasi.
//
//   @{"t":"hello",...}   chi sono: versione, pin, bitrate supportati (a "api on" e "api hello")
//   @{"t":"st",...}      stato completo, ogni "api on <ms>" (default 250 ms)
//   @{"t":"regs",...}    copia dei registri del WM8960 ("codec regs")
//   @{"t":"ids",...}     tabella degli ID CAN a pezzi ("ids json")
//
// Formato dei campi: docs/cruscotto.md. In slcan non esce niente.
#pragma once

#include <stdbool.h>
#include <stdint.h>

void api_init(void);
void api_set(bool on, uint32_t period_ms);
bool api_active(void);

void api_send_hello(void);
void api_send_state(void);
void api_send_regs(void);
void api_send_ids(void);
