# b&me ESP32 — Blue&Me per Fiat Panda 319 (2012)

ESP32 che si presenta sul B-CAN come modulo Blue&Me. Riceve l'audio Bluetooth (A2DP), lo manda
alla radio e scrive titolo e tempo del brano su radio e quadro. Contesto, fonti e protocollo
(Montefoschi, Doblò 263) sono in [`docs/handoff.md`](docs/handoff.md). Hardware, collegamenti OBD
e audio sono in [`docs/hardware.md`](docs/hardware.md).

**Stato:** firmware di test scritto e compilato, non ancora provato su hardware. Per ora non
trasmette nulla sul CAN.

## Struttura

| cartella | cosa |
|---|---|
| `firmware/` | PlatformIO + ESP-IDF 5.5 (ESP32 classico). Sniffer CAN, slcan, test Bluetooth |
| `docs/` | handoff, hardware |
| `hardware/` | schema KiCad (`bme-interface/`) e lo script che lo genera e lo verifica |
| `tools/` | `slcan-up.sh`: l'ESP32 come interfaccia SocketCAN `can0` |

## Build e flash

```sh
~/.platformio/penv/bin/pio run -d firmware -e devkit               # ESP32 DevKit v1 (o -e d1mini)
~/.platformio/penv/bin/pio run -d firmware -e devkit -t upload
~/.platformio/penv/bin/pio device monitor -d firmware -e devkit    # 921600
```

> **Attenzione:** PlatformIO non compila se il percorso contiene `&`: i comandi di compilazione
> si spezzano sulla `&`. Per questo la cartella si chiama `bme_eps`.

## Firmware di test

All'accensione parte sul **B-CAN a 50 kbit/s in listen-only**: non manda niente sul bus, né ACK
né error frame, e il TJA1055 è in solo ricezione. Le impostazioni restano salvate in NVS.

Comandi principali (`help` per l'elenco completo):

| comando | cosa fa |
|---|---|
| `auto` | prova tutti i bitrate in ascolto e salva quello giusto |
| `bus b` / `bus c` | B-CAN (TJA1055) / C-CAN motore (SN65HVD230) |
| `log all` / `log changes` / `log off` | tutti i frame / solo quelli che cambiano / nessuno |
| `filter 0A390000 1FFF0000` | log solo del topic 0x0A39 (testo Blue&Me), qualunque mittente |
| `ids` | tabella degli ID: conteggio, periodo, byte che cambiano (`*`) |
| `mark premuto MEDIA` | riga di riferimento nel log |
| `bt` / `bt next` | brano corrente / comandi AVRCP al telefono |
| `slcan` | passa a slcan per SocketCAN; `!` + Invio per tornare |

Il log usa il formato `candump -l`: `(1234.567890) can0 0A394021#0102...`. Le righe di testo
iniziano con `#` o `[`, quindi per salvare solo i frame basta:

```sh
pio device monitor -d firmware -e devkit | tee sessione.txt
grep '^(' sessione.txt > panda.log      # poi: canplayer, SavvyCAN, cantools
```

### SocketCAN (candump, cansniffer, SavvyCAN, codice Python di Montefoschi)

```sh
# console monitor: "bus b", poi "slcan"; chiudi il monitor
sudo tools/slcan-up.sh /dev/ttyUSB0 can0 S2     # S2 = 50k, S6 = 500k
candump -l can0
cansniffer -c can0
```

`O` apre in listen-only. Per permettere di trasmettere da SocketCAN serve `slcan tx on` dalla
console monitor.

### Bluetooth e audio

Il telefono vede «Panda BT» come dispositivo audio da auto. L'audio esce in I2S verso il codec
WM8960 (uscita di linea verso la radio). Comandi: `codec`, `codec vol <dB>`, `codec spk on`
(cassa del banco), `codec mic on`.
Titolo, artista, album e posizione compaiono sulla console (`[bt] ...`). Sono i dati che poi
andranno sul quadro tramite 0x0A394021.

## Prima prova in auto (sniff)

1. Banco: flash, monitor, accoppia il telefono e controlla che arrivino i metadati `[bt]`.
2. Auto, quadro acceso, ESP32 alimentato da USB (portatile): collega **solo** B-CAN H/L e massa.
3. `auto` per trovare il bitrate, poi `ids` per vedere i nodi presenti.
4. `log changes`, poi premi MEDIA, i tasti radio, il volume... con un `mark` prima di ogni azione.
5. Salva il log: è quello che serve per confermare gli ID di Montefoschi sulla Panda.
