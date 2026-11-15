// Codec WM8960 (breakout SparkFun BOB-21250) via I2C, indirizzo 0x1A.
//
// Clock: la breakout ha un oscillatore a 24 MHz su MCLK; il PLL del codec ne ricava SYSCLK
// (11,2896 MHz per 44,1 kHz, 12,288 MHz per 48 kHz). L'ESP32 è master I2S (BCLK, LRCLK) e il
// codec è periferica: stessa configurazione degli esempi SparkFun con ESP32.
//
// Uscite:  HPL/HPR = linea verso la radio (con condensatori in serie, riferimento GND: OUT3 non usato).
//          SL+/SL- = cassa per il banco (classe D a ponte), spenta di default.
// Ingresso: microfono electret su LINPUT1 con MICBIAS (spento di default; servirà per il vivavoce).
//
// Il WM8960 su I2C è in sola scrittura: il driver tiene una copia dei registri.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

// Avvia I2C, verifica che il codec risponda e lo configura per la riproduzione a 44,1 kHz.
// ESP_ERR_NOT_FOUND se non risponde (si può usare un DAC senza I2C sugli stessi pin I2S).
esp_err_t wm8960_init(void);
bool wm8960_present(void);

// 8000, 11025, 16000, 22050, 32000, 44100, 48000
esp_err_t wm8960_set_rate(uint32_t rate);

// Uscita di linea/cuffia: da -73 a +6 dB, < -73 = muto. 0 dB = circa 1 Vrms a fondo scala.
esp_err_t wm8960_set_line_volume(int db);

// Cassa (classe D): on/off e volume da -73 a +6 dB
esp_err_t wm8960_set_speaker(bool on, int db);

// Microfono su LINPUT1: boost 0/13/20/29 dB, PGA da -17 a +30 dB. Il segnale va all'ADC (ADCDAT),
// su entrambi i canali.
esp_err_t wm8960_set_mic(bool on, int boost_db, int pga_db);

typedef struct {
    bool present;
    uint32_t rate;
    int line_db;
    bool speaker;
    int speaker_db;
    bool mic;
    int mic_boost_db;
    int mic_pga_db;
} wm8960_state_t;

void wm8960_get_state(wm8960_state_t *st);
