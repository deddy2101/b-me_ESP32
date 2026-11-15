// Da dummyEarPods/fw-bt (deddy2101), invariato salvo questo commento.
// Uscita audio: I2S master verso il DAC (PCM5102A). Il clock resta sempre attivo e si manda silenzio
// quando non c'è musica, così il bridge non deve gestire clock che spariscono.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

esp_err_t audio_out_init(void);

// Chiamata dal callback A2DP (contesto stack BT): PCM 16 bit stereo interleaved. Non blocca.
void audio_out_push(const uint8_t *pcm, uint32_t len);

// Cambia frequenza di campionamento (svuota il buffer). 0 = ignora.
void audio_out_set_rate(uint32_t rate);
uint32_t audio_out_get_rate(void);

// Volume 0..127 e se scalare i campioni (APPLY_VOLUME)
void audio_out_set_volume(uint8_t volume);
void audio_out_set_apply_volume(bool on);

// Svuota il buffer (stop/disconnessione) per non riprodurre audio vecchio
void audio_out_flush(void);

typedef struct {
    uint32_t pushed_bytes;
    uint32_t overruns;   // dati persi per buffer pieno
    uint32_t underruns;  // volte che il buffer si è svuotato durante la riproduzione
} audio_out_stats_t;

void audio_out_get_stats(audio_out_stats_t *s);
