// Da dummyEarPods/fw-bt (deddy2101). Aggiunti per il cruscotto: tono di prova, muto, livelli di picco.
// Uscita audio: I2S master verso il DAC (PCM5102A). Il clock resta sempre attivo e si manda silenzio
// quando non c'è musica, così il bridge non deve gestire clock che spariscono.
#pragma once

#include <stdbool.h>
#include <stddef.h>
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
    uint32_t buffered;   // byte nel buffer in questo momento
    uint32_t buffer_size;
    bool playing;        // sta mandando musica (non silenzio né tono)
} audio_out_stats_t;

void audio_out_get_stats(audio_out_stats_t *s);

// Tono di prova al posto della musica: frequenza in Hz (0 = spento), livello in dBFS (<= 0),
// canali: bit 0 = sinistro, bit 1 = destro. La musica in arrivo intanto viene scartata.
void audio_out_set_tone(uint32_t hz, int dbfs, uint8_t channels);
void audio_out_get_tone(uint32_t *hz, int *dbfs, uint8_t *channels);

// Muto: al DAC va silenzio (il buffer continua a svuotarsi, così si resta in sincronia)
void audio_out_set_mute(bool on);
bool audio_out_get_mute(void);
bool audio_out_get_apply_volume(void);
uint8_t audio_out_get_volume(void);

// Picco dei campioni mandati al DAC (0..32767) da quando è stato letto l'ultima volta
void audio_out_take_peaks(uint16_t *left, uint16_t *right);

// Ingresso dal codec (ADCDAT, microfono). Picco del canale sinistro (0..32767) dall'ultima lettura.
uint16_t audio_in_take_peak(void);

// Registrazione di prova in RAM (mu-law, frequenza di uscita / 5, o / 10 se la RAM non basta) e riproduzione al posto della musica.
// La riproduzione porta il picco registrato a -3 dBFS (guadagno massimo 30 dB). A fine riascolto il
// buffer si libera (la RAM serve al Bluetooth): per risentire si registra di nuovo.
esp_err_t audio_in_record(uint32_t ms);  // ESP_ERR_NO_MEM se non c'è RAM, INVALID_STATE in chiamata
esp_err_t audio_in_play(void);           // ESP_ERR_INVALID_STATE se non c'è niente di registrato
void audio_in_stop(void);

typedef struct {
    bool recording;
    bool playing;
    uint32_t rate;      // Hz della registrazione
    uint32_t len;       // campioni registrati
    uint32_t cap;       // campioni massimi
    uint32_t pos;       // posizione della riproduzione
    uint16_t rec_peak;  // picco della registrazione
    int gain_x100;      // guadagno in riproduzione x100
} audio_in_state_t;

void audio_in_get(audio_in_state_t *st);

// Cancellazione dell'eco in chiamata (aec.h)
#include "aec.h"
typedef struct {
    bool on;            // abilitata (vale dalla prossima chiamata se si riaccende)
    bool active;        // al lavoro in questa chiamata
    bool nomem;         // non c'era RAM
    aec_cfg_t cfg;
    aec_stats_t stats;
    uint32_t us_max, us_avg, block_us;  // tempo di calcolo per blocco del microfono, durata del blocco
    uint32_t cfg_rate_khz;              // frequenza della chiamata in kHz (per convertire i campioni in ms)
    uint32_t mic_clip;                  // campioni del microfono saturati in questa chiamata
    uint16_t mic_peak, ref_peak;        // picchi di microfono e casse dall'ultima lettura (0..32767)
} audio_aec_state_t;
void audio_aec_set(bool on);
void audio_aec_config(const aec_cfg_t *cfg);
void audio_aec_get(audio_aec_state_t *st);
bool audio_aec_converged(void);  // ritardo trovato ed eco giù di almeno 10 dB

// Chiamata (hfp.c): buffer corto in uscita e microfono (canale sinistro) in una FIFO mono.
// La frequenza dell'I2S la cambia chi chiama (audio_out_set_rate), il microfono lo accende wm8960_set_mic.
void audio_call_mode(bool on);
// Campioni del microfono per lo stack Bluetooth; se non bastano il resto è silenzio. Ritorna quelli veri.
size_t audio_call_mic_read(int16_t *dst, size_t samples);
void audio_call_stats(uint32_t *dropped, uint32_t *short_reads);
