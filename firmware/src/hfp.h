// Vivavoce: HFP Hands-Free (HF client) verso il telefono.
// L'audio della chiamata passa via HCI: Bluedroid decodifica CVSD (8 kHz) o mSBC (16 kHz) e dà PCM
// mono; durante la chiamata l'I2S e il WM8960 vanno a quella frequenza, l'altoparlante è l'uscita
// verso la radio e il microfono è LINPUT1 (MICBIAS). Alla fine si torna alla frequenza della musica.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#define HFP_NUMBER_MAX 32

typedef enum {
    HFP_CALL_IDLE = 0,
    HFP_CALL_INCOMING,  // squilla
    HFP_CALL_DIALING,   // in uscita, numero composto
    HFP_CALL_ALERTING,  // in uscita, squilla dall'altra parte
    HFP_CALL_ACTIVE,
} hfp_call_t;

typedef enum {
    HFP_SCO_OFF = 0,
    HFP_SCO_CVSD,  // 8 kHz
    HFP_SCO_MSBC,  // 16 kHz (wide band)
} hfp_sco_t;

typedef struct {
    bool connected;          // canale di servizio (SLC) attivo
    uint8_t sco;             // hfp_sco_t
    uint8_t call;            // hfp_call_t
    bool held;               // c'è una chiamata in attesa
    bool waiting;            // seconda chiamata in arrivo durante una attiva
    char number[HFP_NUMBER_MAX];  // numero della chiamata (CLIP/CLCC), vuoto se non noto
    char name[48];           // nome in rubrica (PBAP), vuoto se non noto
    int signal;              // 0..5, -1 = non noto
    int battery;             // 0..5, -1 = non noto
    int spk_vol;             // 0..15, volume chiesto dal telefono
    bool inband;             // il telefono manda la suoneria nell'audio
    bool vr;                 // riconoscimento vocale (Siri) attivo
    uint32_t rx_bytes;       // PCM ricevuto dal telefono
    uint32_t tx_bytes;       // PCM mandato al telefono
    uint32_t mic_short;      // richieste dello stack con il microfono senza dati
    uint32_t mic_drop;       // campioni del microfono scartati (FIFO piena)
    int mic_boost;           // guadagno del microfono in chiamata
    int mic_pga;
} hfp_state_t;

esp_err_t hfp_init(void);  // dopo esp_bluedroid_enable
void hfp_get(hfp_state_t *st);
void hfp_set_name(const char *number, const char *name);  // da pbap.c: vale solo se è ancora quel numero
bool hfp_audio_active(void);  // audio della chiamata sull'auto: la musica A2DP si scarta

esp_err_t hfp_connect(const uint8_t bda[6]);
esp_err_t hfp_disconnect(void);
esp_err_t hfp_answer(void);
esp_err_t hfp_hangup(void);          // rifiuta (squilla) o chiude (attiva)
esp_err_t hfp_dial(const char *number);  // NULL o "" = richiama l'ultimo numero
esp_err_t hfp_voice(bool on);        // Siri / assistente vocale
esp_err_t hfp_audio(bool on);        // porta l'audio della chiamata sull'auto (on) o sul telefono (off)
// Guadagno del microfono in chiamata (stessi valori di "codec mic"); se c'è una chiamata si applica subito
void hfp_set_mic_gain(int boost_db, int pga_db);
// Soppressione dell'eco (vedi hfp.c): microfono attenuato mentre parla chi chiama
typedef struct {
    bool on;
    int att_db;    // attenuazione del microfono, a passi di 6 dB
    int att_aec_db;  // attenuazione quando l'antieco (aec) ha già tolto l'eco
    int hang_ms;   // quanto resta attenuato dopo l'ultima voce dal telefono
    int thr;       // livello (media del modulo, 0..32767) oltre il quale il telefono "parla"
    int dt;        // doppio parlato: mic > telefono * dt lascia aperto; 0 = mai
} hfp_es_t;
void hfp_es_get(hfp_es_t *out, uint32_t *active_pkts);
void hfp_es_set(const hfp_es_t *es);
// Volume dell'altoparlante 0..15 notificato al telefono (+VGS)
esp_err_t hfp_set_volume(int vol);
