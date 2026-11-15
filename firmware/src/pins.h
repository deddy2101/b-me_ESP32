// Collegamenti — vedi docs/hardware.md. Valgono per ESP32 DevKit v1 e D1 Mini ESP32 (stesso chip).
// Si possono ridefinire da platformio.ini con build_flags = -DPIN_BCAN_TX=... ecc.
// -1 = pin non collegato.
#pragma once

// ---- B-CAN (carrozzeria: radio, quadro, body computer) — transceiver fault-tolerant TJA1055T/3
// OBD pin 1 = B-CAN H, pin 9 = B-CAN L (quelli che il cavo giallo di MultiECUScan porta su 6/14)
#ifndef PIN_BCAN_TX
#define PIN_BCAN_TX   27   // -> TJA1055 TXD (pull-down interno nella /3: pull-up 10k a 3V3)
#endif
#ifndef PIN_BCAN_RX
#define PIN_BCAN_RX   35   // <- TJA1055 RXD (open-drain nella /3: pull-up 2k2 a 3V3; GPIO35 solo ingresso)
#endif
#ifndef PIN_BCAN_EN
#define PIN_BCAN_EN   32   // -> TJA1055 EN    (STB_N=1,EN=1 normale; STB_N=0,EN=0 standby)
#endif
#ifndef PIN_BCAN_STB
#define PIN_BCAN_STB  33   // -> TJA1055 STB_N
#endif
#ifndef PIN_BCAN_ERR
#define PIN_BCAN_ERR  34   // <- TJA1055 ERR_N (open-drain nella /3: pull-up 10k a 3V3)
#endif

// ---- C-CAN (motore/ABS, 500 kbit/s) — transceiver high-speed SN65HVD230 (3,3 V), opzionale,
// non nello schema. OBD pin 6 = CAN H, pin 14 = CAN L. Su moduli WROVER 16/17 sono della PSRAM.
#ifndef PIN_CCAN_TX
#define PIN_CCAN_TX   16   // -> SN65HVD230 D
#endif
#ifndef PIN_CCAN_RX
#define PIN_CCAN_RX   17   // <- SN65HVD230 R
#endif

// ---- Audio: I2S master verso il codec WM8960 (o un DAC PCM5102A / MAX98357A sugli stessi pin)
#ifndef PIN_I2S_BCK
#define PIN_I2S_BCK   18   // -> BCLK
#endif
#ifndef PIN_I2S_WS
#define PIN_I2S_WS    19   // -> DACLRC (l'ADC usa lo stesso clock: bit ALRCGPIO)
#endif
#ifndef PIN_I2S_DOUT
#define PIN_I2S_DOUT  23   // -> DACDAT
#endif
#ifndef PIN_I2S_DIN
#define PIN_I2S_DIN   4    // <- ADCDAT (microfono, per il vivavoce: non ancora usato)
#endif

// ---- I2C di controllo del WM8960 (indirizzo 0x1A; la breakout ha già i pull-up da 2k2)
#ifndef PIN_I2C_SDA
#define PIN_I2C_SDA   21
#endif
#ifndef PIN_I2C_SCL
#define PIN_I2C_SCL   22
#endif

// ---- LED di stato (blu su GPIO2 su DevKit v1 e D1 Mini). Lampeggia a ogni frame ricevuto.
#ifndef PIN_STATUS_LED
#define PIN_STATUS_LED 2
#endif
