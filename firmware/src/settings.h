// Impostazioni salvate in NVS: sopravvivono al riavvio, così in auto basta alimentare la scheda.
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    BUS_B = 0,  // B-CAN carrozzeria (TJA1055)
    BUS_C = 1,  // C-CAN motore (SN65HVD230)
} bus_id_t;

typedef enum {
    LOG_OFF = 0,      // niente frame sulla console (solo tabella "ids")
    LOG_ALL = 1,      // tutti i frame, formato candump -l
    LOG_CHANGES = 2,  // solo i frame il cui contenuto è cambiato rispetto al precedente con lo stesso ID
} log_mode_t;

typedef enum {
    CONSOLE_MONITOR = 0,  // comandi testuali + log leggibile
    CONSOLE_SLCAN = 1,    // protocollo Lawicel/slcan per slcand (SocketCAN)
} console_mode_t;

typedef enum {
    EMU_OFF = 0,  // emulatore spento
    EMU_DRY = 1,  // prova: calcola i frame e li stampa, non trasmette
    EMU_ON = 2,   // trasmette (serve anche il modo "normal" del CAN)
} emu_mode_t;

typedef struct {
    uint8_t bus;           // bus_id_t
    uint32_t bitrate;      // bit/s
    bool listen_only;      // true = l'ESP32 non trasmette nulla, neanche l'ACK
    uint8_t log_mode;      // log_mode_t
    uint8_t console_mode;  // console_mode_t
    bool slcan_tx;         // in slcan, permettere i comandi di trasmissione (t/T)
    bool can_autostart;    // avvia il CAN all'accensione (solo monitor)
    uint8_t emu_mode;      // emu_mode_t: emulatore Blue&Me
    bool emu_log;          // stampa i frame trasmessi dall'emulatore
    uint16_t sleep_auto_s; // auto-sleep del TJA1055 dopo N s di bus fermo (0 = off); mai in chiamata
    // codec WM8960 (applicate all'avvio)
    int8_t line_db;        // uscita di linea verso la radio, -74 = muto
    bool line_on;
    bool spk_on;           // cassa del banco
    int8_t spk_db;
    uint8_t spk_dc, spk_ac;  // guadagno classe D, codici 0..5
    int8_t dac_db;         // volume digitale del DAC, da -127 a 0
} settings_t;

void settings_load(void);
void settings_save(void);
settings_t *settings(void);
