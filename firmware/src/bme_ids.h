// Protocollo Blue&Me sul B-CAN: TUTTI gli ID, i valori e i tempi stanno in questo file.
//
// Fonte: Francesco Montefoschi, Fiat Doblò 263 (github.com/fmntf/fiatcan: FiatProtocol.py,
// initproxi.c, CanOneHertzLoop.py, TextMessage.py, SteeringWheelButtons.py e i log in Traces/).
// DA CONFERMARE SULLA PANDA con uno sniff prima di trasmettere.
//
// Sul Doblò gli ID sono a 29 bit: [topic 16 bit][nodo mittente 16 bit]. Cosa cambiare:
//   - nodi con un altro indirizzo  -> BME_NODE_*
//   - un messaggio con un altro topic -> il suo BME_TOPIC_*
//   - ID a 11 bit (come l'Alfa 159) -> BME_EXTENDED_ID 0 e gli ID completi BME_ID_* uno per uno
// Ogni valore si può anche ridefinire da platformio.ini, es.  build_flags = -DBME_NODE_RADIO=0x4006
#pragma once

#include <stdint.h>

#ifndef BME_EXTENDED_ID
#define BME_EXTENDED_ID 1  // 1 = ID a 29 bit, 0 = a 11 bit
#endif

// ---------------------------------------------------------------- nodi
#ifndef BME_NODE_BODY
#define BME_NODE_BODY   0x4000  // body computer (NBC)
#endif
#ifndef BME_NODE_RADIO
#define BME_NODE_RADIO  0x4005  // radio
#endif
#ifndef BME_NODE_SELF
#define BME_NODE_SELF   0x4021  // Blue&Me (noi)
#endif

// ---------------------------------------------------------------- topic
#ifndef BME_TOPIC_STATUS
#define BME_TOPIC_STATUS      0x0E09  // stato della rete: il body chiede, ogni nodo risponde
#endif
#ifndef BME_TOPIC_PROXI
#define BME_TOPIC_PROXI       0x1E11  // allineamento PROXI (configurazione della vettura)
#endif
#ifndef BME_TOPIC_WATCHDOG
#define BME_TOPIC_WATCHDOG    0x0A01  // watchdog del Blue&Me, 1 Hz
#endif
#ifndef BME_TOPIC_AUDIO_CH
#define BME_TOPIC_AUDIO_CH    0x0631  // canale audio richiesto (nostro) / sorgente attiva (radio)
#endif
#ifndef BME_TOPIC_TRACK_TIME
#define BME_TOPIC_TRACK_TIME  0x0809  // tempo del brano
#endif
#ifndef BME_TOPIC_TEXT
#define BME_TOPIC_TEXT        0x0A39  // testo su quadro/radio
#endif
#ifndef BME_TOPIC_BUTTONS
#define BME_TOPIC_BUTTONS     0x0635  // tasti al volante (dal body)
#endif

#define BME_ID(topic, node) ((((uint32_t)(topic)) << 16) | (uint32_t)(node))

// ---------------------------------------------------------------- ID completi
// Ricevuti
#ifndef BME_ID_BODY_STATUS
#define BME_ID_BODY_STATUS   BME_ID(BME_TOPIC_STATUS, BME_NODE_BODY)     // 0E094000
#endif
#ifndef BME_ID_BODY_PROXI
#define BME_ID_BODY_PROXI    BME_ID(BME_TOPIC_PROXI, BME_NODE_BODY)      // 1E114000, richiesta (DLC 0)
#endif
#ifndef BME_ID_BUTTONS
#define BME_ID_BUTTONS       BME_ID(BME_TOPIC_BUTTONS, BME_NODE_BODY)    // 06354000
#endif
#ifndef BME_ID_RADIO_AUDIO
#define BME_ID_RADIO_AUDIO   BME_ID(BME_TOPIC_AUDIO_CH, BME_NODE_RADIO)  // 06314005
#endif
// Risposte PROXI degli altri nodi: (id & MASK) == MATCH, escluso il body e noi
#ifndef BME_PROXI_OTHERS_MASK
#define BME_PROXI_OTHERS_MASK  0xFFFF0000u
#endif
#ifndef BME_PROXI_OTHERS_MATCH
#define BME_PROXI_OTHERS_MATCH BME_ID(BME_TOPIC_PROXI, 0)
#endif

// Trasmessi
#ifndef BME_ID_STATUS
#define BME_ID_STATUS        BME_ID(BME_TOPIC_STATUS, BME_NODE_SELF)      // 0E094021
#endif
#ifndef BME_ID_PROXI
#define BME_ID_PROXI         BME_ID(BME_TOPIC_PROXI, BME_NODE_SELF)       // 1E114021
#endif
#ifndef BME_ID_WATCHDOG
#define BME_ID_WATCHDOG      BME_ID(BME_TOPIC_WATCHDOG, BME_NODE_SELF)    // 0A014021
#endif
#ifndef BME_ID_AUDIO_CH
#define BME_ID_AUDIO_CH      BME_ID(BME_TOPIC_AUDIO_CH, BME_NODE_SELF)    // 06314021
#endif
#ifndef BME_ID_TRACK_TIME
#define BME_ID_TRACK_TIME    BME_ID(BME_TOPIC_TRACK_TIME, BME_NODE_SELF)  // 08094021
#endif
#ifndef BME_ID_TEXT
#define BME_ID_TEXT          BME_ID(BME_TOPIC_TEXT, BME_NODE_SELF)        // 0A394021
#endif

// ---------------------------------------------------------------- stato (0E09)
// Il body manda 00 xx ...; il Blue&Me originale risponde con 2 byte 00 xx, lo stesso xx del body
// (log del Doblò: 1C all'avvio, 1E a regime). Se il frame del body è più corto si usa questo:
#define BME_STATUS_DEFAULT    0x1E
#define BME_STATUS_LEN        2

// ---------------------------------------------------------------- PROXI (1E11)
// Il body manda una richiesta vuota; gli altri nodi rispondono con 6 byte, uguali per tutti.
// Il Blue&Me originale non risponde alla prima richiesta, poi risponde subito con gli stessi byte.
// Noi: li impariamo dalle risposte degli altri nodi; se arriva una richiesta e non li abbiamo
// ancora, rispondiamo appena risponde un altro nodo, ma solo entro questo tempo.
#define BME_PROXI_LEN         6
#define BME_PROXI_WAIT_MS     300

// ---------------------------------------------------------------- canale audio (0631)
// Ultimo byte = canale, byte 6 = flag
#define BME_AUDIO_MUTED       0x80
#define BME_AUDIO_PHONE       0x81
#define BME_AUDIO_VOICE       0x82
#define BME_AUDIO_NAVIGATION  0x83
#define BME_AUDIO_MEDIA       0x84  // la radio rende selezionabile la sorgente Blue&Me
#define BME_AUDIO_LOCKED      0x04  // byte 6: canale "bloccato" (menu aperto, telefonata)

// Dalla radio: byte 4, bit 0x10 = sta suonando la sorgente Blue&Me
#define BME_RADIO_BM_BYTE     4
#define BME_RADIO_BM_MASK     0x10

// ---------------------------------------------------------------- tempo del brano (0809)
// Byte 0-1: minuti e secondi scritti in decimale (12:34 -> 12 34), poi 48 78 00 00 00 00
#define BME_TIME_TAIL         {0x48, 0x78, 0x00, 0x00, 0x00, 0x00}

// ---------------------------------------------------------------- watchdog (0A01), due frame
#define BME_WATCHDOG_1        {0x40, 0, 0, 0, 0, 0, 0, 0x02}
#define BME_WATCHDOG_2        {0x50, 0, 0, 0, 0, 0, 0, 0x02}
#define BME_WATCHDOG_GAP_MS   20

// ---------------------------------------------------------------- testo (0A39), vedi bme_text.h
#define BME_TEXT_TYPE_MUSIC   0x2A  // byte 1 dei frame "brano"
#define BME_TEXT_REPEAT_MS    5000  // ripetizione del brano mentre è collegato un telefono
#define BME_TEXT_GAP_MS       15    // tra i frame di un testo (Doblò: circa 19 ms)
// Senza brano il Blue&Me originale manda questo, 1 Hz:
#define BME_TEXT_IDLE         {0x00, 0x28, 0, 0, 0, 0, 0, 0}
// Prefissi dei 2 frame del testo sul quadro (16 bit ciascuno)
#define BME_PANEL_PREFIX_1      0x1016
#define BME_PANEL_PREFIX_2      0x1116
#define BME_PANEL_MENU_PREFIX_1 0x101A
#define BME_PANEL_MENU_PREFIX_2 0x111A

// ---------------------------------------------------------------- tasti al volante (0635 dal body)
// Primi 2 byte, big-endian. Il frame si ripete finché il tasto è premuto.
#define BME_BTN_VOL_UP   0x8000
#define BME_BTN_VOL_DN   0x4000
#define BME_BTN_MUTE     0x2000
#define BME_BTN_UP       0x1000
#define BME_BTN_DOWN     0x0800
#define BME_BTN_SOURCE   0x0400
#define BME_BTN_MENU     0x0080
#define BME_BTN_WINDOWS  0x0040
#define BME_BTN_DEBOUNCE_MS 300

// ---------------------------------------------------------------- tempi
#define BME_PERIOD_MS        1000  // frame periodici (canale audio, tempo, watchdog)
#define BME_BUS_SLEEP_MS     3000  // nessun frame dal body per questo tempo = bus addormentato: si tace
