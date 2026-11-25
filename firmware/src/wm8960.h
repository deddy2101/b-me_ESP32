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

// Uscita di linea accesa/spenta (alimentazione di OUT1 = HPL/HPR)
esp_err_t wm8960_set_line_enable(bool on);

// Guadagno della classe D (R51): codici 0..5 = 1,00 / 1,27 / 1,40 / 1,52 / 1,67 / 1,80 ×.
// DC va scelto in base a SPKVDD/AVDD (5 V / 3,3 V -> 1,52 = codice 3); AC alza il volume.
esp_err_t wm8960_set_speaker_boost(int dc, int ac);

// Volume digitale del DAC (da -127 a 0 dB, passi da 0,5 dB arrotondati a 1 dB) e muto del DAC
esp_err_t wm8960_set_dac(int db, bool mute);

// Registri: scrittura grezza (aggiorna anche la copia) e lettura della copia (il chip non si legge)
#define WM8960_NREGS 56
esp_err_t wm8960_reg_write(uint8_t reg, uint16_t val);
uint16_t wm8960_reg_get(uint8_t reg);

// Reset del chip e configurazione da capo (stato come all'accensione)
esp_err_t wm8960_reinit(void);

typedef struct {
    bool present;
    uint32_t rate;
    int line_db;
    bool line_on;
    bool speaker;
    int speaker_db;
    int spk_dc, spk_ac;
    int dac_db;
    bool dac_mute;
    bool mic;
    int mic_boost_db;
    int mic_pga_db;
    uint32_t i2c_errors;
} wm8960_state_t;

void wm8960_get_state(wm8960_state_t *st);
