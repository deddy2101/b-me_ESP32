// Protocollo slcan (Lawicel CAN232/CANUSB) sulla console: l'ESP32 diventa un'interfaccia
// SocketCAN su Linux con slcand, e si usano candump, cansniffer, SavvyCAN e il codice Python
// di Montefoschi senza modifiche. Vedi README per i comandi.
//
// Sicurezza: "O" apre in listen-only, a meno che la trasmissione slcan sia stata abilitata dalla
// console monitor ("slcan tx on"). "L" apre sempre in listen-only.
#pragma once

#include "driver/twai.h"

void slcan_init(void);
// Una riga senza il '\r' finale
void slcan_handle_line(const char *line);
void slcan_on_frame(const twai_message_t *m, int64_t ts_us);
