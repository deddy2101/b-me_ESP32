// Bluetooth Classic: A2DP sink (audio -> I2S) e AVRCP (metadati, posizione, comandi).
// Derivato da dummyEarPods/fw-bt/src/bt_core.c, senza protocollo verso il bridge.
// I metadati qui raccolti sono quelli che poi andranno sul quadro via 0x0A394021.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#define BT_META_MAX   64
#define BT_POS_UNKNOWN 0xFFFFFFFFu
#define BT_MAX_PHONES 5           // come il Blue&Me: al sesto si cancella quello usato meno di recente
#define BT_DISCOVER_WINDOW_S 180  // visibile per l'accoppiamento per 3 minuti dall'accensione

typedef enum {
    BT_PLAY_STOPPED = 0,
    BT_PLAY_PLAYING = 1,
    BT_PLAY_PAUSED = 2,
    BT_PLAY_FWD_SEEK = 3,
    BT_PLAY_REV_SEEK = 4,
    BT_PLAY_ERROR = 0xFF,
} bt_play_t;

typedef struct {
    bool connected;
    bool streaming;
    char peer_name[32];
    char title[BT_META_MAX + 1];
    char artist[BT_META_MAX + 1];
    char album[BT_META_MAX + 1];
    uint32_t duration_ms;  // BT_POS_UNKNOWN se non noto
    uint32_t pos_ms;       // BT_POS_UNKNOWN se non noto
    uint8_t play;          // bt_play_t
    uint32_t sample_rate;
    uint8_t peer_mac[6];
    bool avrc;             // AVRCP controller collegato (comandi e metadati)
    uint8_t volume;        // volume assoluto AVRCP 0..127 (lo imposta il telefono o bt_audio_set_volume)
    bool vol_sync;         // il telefono segue il volume assoluto (ha registrato la notifica)
    bool discoverable;     // visibile per l'accoppiamento quando nessuno è collegato
    int bonded;            // telefoni accoppiati salvati
    int32_t pair_pin;      // codice dell'accoppiamento in corso (6 cifre), -1 = nessuno
    bool pair_wait;        // codice in attesa di conferma (modo manuale)
    uint32_t paired_seq;   // cresce a ogni telefono nuovo accoppiato
    char paired_name[32];  // nome dell'ultimo telefono accoppiato
} bt_track_t;

typedef enum {
    BT_CMD_PLAY,
    BT_CMD_PAUSE,
    BT_CMD_PLAY_PAUSE,
    BT_CMD_NEXT,
    BT_CMD_PREV,
    BT_CMD_STOP,
    BT_CMD_VOL_UP,    // tasti volume del telefono (passthrough)
    BT_CMD_VOL_DOWN,
    BT_CMD_FFWD,      // avanti/indietro veloce: con bt_audio_hold si tiene premuto
    BT_CMD_REWIND,
} bt_cmd_t;

esp_err_t bt_audio_init(const char *name);
void bt_audio_get(bt_track_t *out);
esp_err_t bt_audio_cmd(bt_cmd_t cmd);
void bt_audio_forget_all(void);

// Tasto tenuto premuto (down=true) o rilasciato: per avanti/indietro veloce
esp_err_t bt_audio_hold(bt_cmd_t cmd, bool down);
// Volume assoluto 0..127: lo applica e lo notifica al telefono se lo segue
void bt_audio_set_volume(uint8_t volume);
esp_err_t bt_audio_disconnect(void);
esp_err_t bt_audio_connect_last(void);
// Chiave tolta (on): stacca il telefono e resta non connettibile, così l'iPhone salva la posizione
// dell'auto. Chiave inserita (off): di nuovo connettibile e riconnessione ai telefoni salvati.
void bt_audio_park(bool on);
// on: visibile per BT_DISCOVER_WINDOW_S secondi (poi solo i telefoni già accoppiati)
void bt_audio_set_discoverable(bool on);
void bt_audio_pair_mode(void);  // visibile per BT_DISCOVER_WINDOW_S s anche con un telefono collegato
// Accoppiamento con confronto numerico: il codice va sul quadro. auto = l'ESP32 accetta subito
// (si conferma sul telefono), manuale = aspetta bt_audio_pair_reply (tasto OK al volante, console)
void bt_audio_set_pair_manual(bool manual);
bool bt_audio_get_pair_manual(void);
// on = confronto numerico (codice sul quadro), off = senza codice (Just Works); salvato in NVS
void bt_audio_set_pin(bool on);
bool bt_audio_get_pin(void);
esp_err_t bt_audio_pair_reply(bool accept);
// Telefoni salvati, dal più recente: ritorna quanti, mac in out (max BT_MAX_PHONES)
int bt_audio_phones(uint8_t out[][6], int max);
// Stampa su console i cambi di brano e di posizione (default: sì)
void bt_audio_set_verbose(bool on);
