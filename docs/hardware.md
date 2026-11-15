# Hardware — Panda 319 (2012)

ESP32 DevKit V1 + transceiver **TJA1055T/3** per il B-CAN + codec **WM8960** (breakout SparkFun
BOB-21250) per l'audio.

**Schema KiCad:** `hardware/bme-interface/bme-interface.kicad_sch`. Lo genera
`hardware/scripts/gen_schematic.py`; con `--check` lo script confronta anche la netlist esportata
con i collegamenti attesi.

Le cose non verificate sulla Panda sono indicate con **(da verificare)**.

## 1. Bus

| Bus | Cosa c'è | Velocità | Transceiver |
|---|---|---|---|
| **B-CAN** (carrozzeria) | body computer, radio, quadro, Blue&Me | 50 kbit/s **(da verificare con `auto`)** | **TJA1055T/3**, fault-tolerant ISO 11898-3 |
| C-CAN (motore) | centralina, ABS... | 500 kbit/s | non usato per ora (il firmware prevede un SN65HVD230 su GPIO16/17) |

### Come riconoscere il bus col multimetro (quadro acceso, presa OBD, massa sui pin 4/5)

| Misura | B-CAN fault-tolerant | C-CAN high-speed |
|---|---|---|
| CAN-H a riposo | circa 0 V (0,2–1 V con traffico) | circa 2,5 V |
| CAN-L a riposo | circa 5 V (4–4,8 V con traffico) | circa 2,5 V |
| Resistenza H–L a quadro spento | kΩ | circa 60 Ω |

## 2. Presa OBD e cavo giallo di MultiECUScan

| Pin OBD | Funzione (Fiat) |
|---|---|
| 4, 5 | massa |
| 16 | +12 V batteria |
| 1 / 9 | B-CAN. **Quale sia H va verificato col multimetro**: lo schema mette 1 → CANH e 9 → CANL; se sono al contrario, scambia i fili |
| 6 / 14 | C-CAN H / L |

Il cavo giallo di MultiECUScan porta 1/9 sui 6/14 dell'ELM327 (verificabile col tester in
continuità). **(da verificare)** Se il body computer della Panda 319 fa da gateway e sui pin 1/9
non passa tutto il traffico, si sniffa sul connettore della radio.

## 3. TJA1055T/3 (datasheet NXP rev.5)

Pinout SO14: 1 INH, 2 TXD, 3 RXD, 4 ERR, 5 STB, 6 EN, 7 WAKE, 8 RTH, 9 RTL, 10 VCC, 11 CANH,
12 CANL, 13 GND, 14 BAT.

| TJA1055 | Collegamento | Nota |
|---|---|---|
| TXD (2) | GPIO27 + **10 kΩ verso 3V3** | nella /3 ha un pull-down interno: senza pull-up, mentre l'ESP32 si avvia, la linea sarebbe dominante |
| RXD (3) | GPIO35 + **2,2 kΩ verso 3V3** | **open-drain** nella /3. GPIO35 non ha pull-up interno |
| ERR (4) | GPIO34 + **10 kΩ verso 3V3** | open-drain. A 0 = guasto sulla linea (in modo normale) |
| STB (5) | GPIO33 | |
| EN (6) | GPIO32 | |
| WAKE (7) | **a BAT** | non usato: il datasheet consiglia di collegarlo a BAT |
| RTH (8) / RTL (9) | 4,7 kΩ verso CANH / CANL | il datasheet ammette da 500 Ω a 16 kΩ |
| VCC (10) | +5 V, 100 nF a massa | **4,75–5,25 V** |
| BAT (14) | +12 V OBD (pin 16) tramite 1N5819, 100 nF a massa | |
| CANH / CANL | OBD 1 / 9 | |
| INH (1) | non collegato | |

**Modi** (tabella 5 del datasheet):

| STB | EN | Modo |
|---|---|---|
| 1 | 1 | normale |
| 0 | 0 | standby |
| 1 | 0 | power-on standby: su RXD esce il flag di wake-up, **non** i dati del bus |
| 0 | 1 | go-to-sleep (da evitare) |

**Il TJA1055 non ha un modo "solo ricezione".** Quando il B-CAN è avviato il firmware lo mette in
modo normale; il silenzio in listen-only lo garantisce il controller TWAI, che non trasmette nulla
e tiene TXD recessivo. A bus fermo il TJA1055 va in standby.

**Alimentazione a 5 V:** dalla USB il pin VIN della DevKit dà circa 4,7 V (c'è un diodo), appena
sotto il minimo del TJA1055. Sul banco di solito funziona lo stesso; in auto alimenta VIN con un
buck a 5 V vero.

## 4. WM8960 (SparkFun BOB-21250)

- **Clock:** la breakout ha un oscillatore da 24 MHz su MCLK e il PLL del codec ricava 11,2896 MHz
  (44,1 kHz) o 12,288 MHz (48 kHz). L'ESP32 è master I2S, il codec periferica, come negli esempi
  SparkFun con ESP32.
- **Alimentazione:** VIN 5 V (3,7–5,5 V; alimenta anche la classe D, jumper SPKVDD=VIN di serie),
  3V3 per la parte digitale. AVDD la fa il regolatore della scheda.
- **I2C:** indirizzo 0x1A, pull-up da 2,2 kΩ già sulla scheda.

| WM8960 | ESP32 / altro |
|---|---|
| BCLK | GPIO18 |
| DLRC (DACLRC) | GPIO19 (anche per l'ADC: il driver imposta ALRCGPIO, ALRC resta libero) |
| DDAT (DACDAT) | GPIO23 |
| ADAT (ADCDAT) | GPIO4 (microfono, per il vivavoce futuro) |
| SDA / SCL | GPIO21 / GPIO22 |
| HPL / HPR | **10 µF in serie** → jack verso la radio (punta / anello), schermo a GND |
| OUT3 | **non collegato**: il modo "capless" mette la massa delle cuffie a 1,65 V e non va unito alla massa della radio |
| MICB → 2,2 kΩ → MIC+, MIC+ → 1 µF → LIN1, MIC− → GND | microfono electret a 2 fili dell'auto |
| SL+ / SL− | cassa per il banco 4–8 Ω. È un'uscita a ponte: **nessuno dei due fili va a massa** |

Se il microfono dell'auto ha 3 fili o un'elettronica sua, la polarizzazione va rivista.

In auto, se senti un ronzio che segue i giri motore (ground loop tra ESP32 alimentato dall'OBD e
radio), metti un isolatore di massa audio sulla linea verso la radio.

## 5. Altre uscite audio sugli stessi pin I2S

Senza WM8960 il firmware funziona lo stesso (lo segnala come "assente"). Sugli stessi pin
(BCLK 18, LRCK 19, DIN 23) va bene:

- **MAX98357A**: amplificatore in classe D per una cassa sul banco. **Non** è un'uscita di linea:
  non collegarlo alla radio.
- **PCM5102A**: DAC con uscita di linea, senza I2C.
