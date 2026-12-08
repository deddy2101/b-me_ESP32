// Rubrica del telefono (PBAP client): il nome di chi chiama.
// Il vivavoce (HFP) dà solo il numero: alla chiamata si scarica la rubrica dall'iPhone, solo FN e TEL,
// e la si scorre al volo senza tenerne copia (la RAM in chiamata è poca). Trovato il nome,
// hfp_set_name() lo mette nello stato della chiamata.
// Sull'iPhone va concesso "Sincronizza contatti" per "deddas Panda".
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

esp_err_t pbap_init(void);                  // dopo esp_bluedroid_enable
void pbap_connect(const uint8_t bda[6]);    // a vivavoce collegato
void pbap_lookup(const char *number);       // cerca il nome; risultato con hfp_set_name()
bool pbap_connected(void);
