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
| INH (1) | R7 100 kΩ → base di Q1 (BC847) | accende il buck: alto da sveglio, flottante in sleep (max 0,18 mA). Vedi sotto |

**Modi** (tabella 5 del datasheet):

| STB | EN | Modo |
|---|---|---|
| 1 | 1 | normale |
| 0 | 0 | standby |
| 1 | 0 | power-on standby: su RXD esce il flag di wake-up, **non** i dati del bus |
| 0 | 1 | go-to-sleep: tenuto almeno 50 µs porta in sleep, INH si apre e il buck si spegne |

**Il TJA1055 non ha un modo "solo ricezione".** Quando il B-CAN è avviato il firmware lo mette in
modo normale; il silenzio in listen-only lo garantisce il controller TWAI, che non trasmette nulla
e tiene TXD recessivo. A bus fermo il TJA1055 va in standby.

**Alimentazione a 5 V:** dalla USB il pin VIN della DevKit dà circa 4,7 V (c'è un diodo), appena
sotto il minimo del TJA1055. Sul banco di solito funziona lo stesso; in auto VIN lo alimenta il
modulo LM2596 (sotto).

### Accensione e spegnimento col B-CAN (INH)

L'ESP32 deve consumare il meno possibile a auto spenta, quindi il modulo si accende e si spegne
con il bus, come una centralina vera. Valori dai datasheet TJA1055 rev.5 e LM2596 (TI, rev.G).

- **+12 V permanente** (dopo D1) → **D3 TVS SMBJ24CA** → ingresso del **modulo LM2596** (A1) e BAT
  del TJA1055.
- **INH** del TJA1055 è commutato verso BAT: alto in normale/standby/power-on standby, **flottante in
  sleep**. R7 (100 kΩ) → base di **Q1**, R8 (100 kΩ) tiene Q1 spento quando INH è flottante.
- Q1 tira a massa il pin **ON/OFF** (pin 5) dell'LM2596, che è **attivo basso** (< 1,3 V acceso,
  > 2 V spento, massimo 25 V). **R9** (100 kΩ verso +12 V) lo tiene spento; **D2** (zener 18 V)
  lo protegge dai picchi del 12 V.
- **Sul modulo già pronto ON/OFF è saldato a massa (sempre acceso): va staccato** (pin 5 sollevato
  o pista tagliata) e portato fuori.

Ciclo:

1. Auto spenta: TJA1055 in sleep, sorveglia il bus dalla BAT. Buck spento, ESP32 e WM8960 senza
   corrente.
2. Il body sveglia il B-CAN (chiave o telecomando): un frame con fase dominante di almeno 38 µs
   (`tdom`) sveglia il TJA1055, INH sale, il buck si accende, l'ESP32 parte (circa 1 s).
3. Bus fermo per qualche secondo: il firmware dà go-to-sleep (STB=0, EN=1 per almeno 50 µs,
   `td(sleep)`); INH si apre e il buck si spegne con l'ESP32. Quando la VCC sparisce il TJA1055
   forza STB/EN bassi e resta in sleep.

INH torna alto solo per: collegamento della batteria, fronte su WAKE (da noi a BAT, quindi mai),
frame sul bus, STB alto con VCC presente.

**Consumo a riposo:** TJA1055 in sleep 25 µA tipici (40 max a 14 V) + LM2596 spento 80 µA tipici
(200 max) ≈ **0,1 mA** (0,3 mA nel caso peggiore). Per scendere ancora serve un buck con
shutdown da circa 1 µA.

**Da fare nel firmware:** go-to-sleep quando il bus tace, più un watchdog che lo dà comunque se
l'ESP32 resta acceso senza traffico.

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

### Dove entra l'audio nella radio (eLearn 319, nodo 139001876)

Sul Blue&Me di serie la musica entra nella radio dal **connettore modulare C** (6+6+8 pin), non
dal CDC e non da PHONE IN. Sulle radio senza USB/AUX è collegato solo il primo modulo a 6 pin. Sulle
versioni con USB/AUX il connettore è unico, a 20 pin.

| pin C | funzione |
|---|---|
| 1 / 2 / 3 | **AUX sinistro / destro / massa dalla centralina Blue&Me (NCV)**: qui va l'uscita del WM8960 |
| 7 / 8 / 9 | Telefono audio in + / − / mute (predisposti) |
| 10 / 11 / 12 | comandi su volante 1 / 2, massa per dispositivi esterni (predisposti) |
| 13–17 | CDC dati e alimentazioni (predisposti) |
| 18 / 19 / 20 | massa / sinistro / destro per CDC o per la presa AUX del tunnel |

Quindi il Blue&Me usa i pin 1–3 sia per la musica sia, con buona probabilità, per le chiamate.
Tel audio e tel mute sono solo predisposti. La presa AUX esterna usa invece i pin 18–20. Se l'AUX
provato prima era sui pin 18–20, è normale che la sorgente «USB/MP» non lo sentisse. Il nome dei
pin sull'etichetta Continental (CDC/PHONE/AUX1) va confrontato con questa numerazione prima di
spostare i fili.

Connettore A della radio (grigio, 16 pin): A1 B-CAN B (high), A3 B-CAN A (low), A4 +30 (F36),
A6 illuminazione, A7 INT (F51), A8 massa; B1–B8 altoparlanti. **INT (F51) su A7 è il +15 che si
accende con la chiave**: il pin che sale quando la radio è alimentata.

### Nodo Convergence originale (32 vie, nero, cablaggio posteriore; nodo 139001877)

3 / 19 USB D+ / D−, 4 massa USB, 20 alimentazione USB, 31 schermo USB; 5 / 22 / 21 AUX sinistro /
destro / massa; 7 / 23 / 25 tel audio + / − / mute (predisposti); 8 / 24 microfono plafoniera e
schermo; 14 B-CAN A (low), 30 B-CAN B (high); 15 massa; 16 +30 (F36); 32 INT (F51).
Sul body il B-CAN per il Convergence esce da M001F (viola, 60 pin) pin 37 (A) e 52 (B), e le
alimentazioni da M001E 5 (INT F51) e 19 (+30 F36). Sulla Panda che non ha mai avuto il Blue&Me
il cablaggio posteriore probabilmente non ha questi fili: il B-CAN si prende dietro la radio (A1/A3).

## 5. Altre uscite audio sugli stessi pin I2S

Senza WM8960 il firmware funziona lo stesso (lo segnala come "assente"). Sugli stessi pin
(BCLK 18, LRCK 19, DIN 23) va bene:

- **MAX98357A**: amplificatore in classe D per una cassa sul banco. **Non** è un'uscita di linea:
  non collegarlo alla radio.
- **PCM5102A**: DAC con uscita di linea, senza I2C.
