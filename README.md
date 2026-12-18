# b&me ESP32 — Blue&Me per Fiat Panda 319 (2012)

ESP32 che si presenta sul B-CAN come modulo Blue&Me. Riceve l'audio Bluetooth (A2DP), lo manda
alla radio e scrive titolo e tempo del brano su radio e quadro. Contesto, fonti e protocollo
(Montefoschi, Doblò 263) sono in [`docs/handoff.md`](docs/handoff.md). Hardware, collegamenti OBD
e audio sono in [`docs/hardware.md`](docs/hardware.md).

**Stato:** firmware di test ed emulatore Blue&Me scritti e compilati, non ancora provati su
hardware. Di default non trasmette nulla sul CAN: l'emulatore è spento e il CAN in listen-only.

## Struttura

| cartella | cosa |
|---|---|
| `firmware/` | PlatformIO + ESP-IDF 5.5 (ESP32 classico). Sniffer CAN, slcan, Bluetooth, emulatore Blue&Me. `test/`: test della codifica del testo sul PC |
| `host/` | cruscotto di debug per il PC (PySide6) e riga di comando `bme`, con simulatore: [docs/cruscotto.md](docs/cruscotto.md) |
| `docs/` | handoff, hardware, [protocollo](docs/protocollo.md) dell'emulatore, [cruscotto](docs/cruscotto.md), [comandi al volante](docs/comandi-volante.md) |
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

All'accensione parte sul **B-CAN a 50 kbit/s in listen-only**: il controller non manda niente
sul bus, né ACK né error frame (il TJA1055 non ha un modo solo ricezione, il silenzio lo garantisce
il controller). Le impostazioni restano salvate in NVS.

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
| `emu dry` / `emu on` / `emu off` | emulatore Blue&Me: prova (stampa i frame) / trasmette / spento |
| `emu` | stato dell'emulatore: richieste del body, PROXI, tasti, sorgente della radio |
| `emu panel <s>` / `emu panel once` | brano sul quadro: ripetuto dopo `<s>` secondi / una volta a brano |
| `sleep auto 15` | sleep del TJA1055 dopo 15 s di bus fermo (si risveglia col traffico) |
| `bt pin off` | accoppiamento senza codice (Just Works) |
| `bt pb <numero>` | cerca il nome di un numero nella rubrica del telefono |
| `emu raw 2A A\|B\|C` | esperimento: testo alla radio con tipo e campi a scelta (`_` = spazio) |

In auto la scheda si usa senza PC con le frecce della radio (menu sul quadro, accoppiamento,
brano successivo/precedente): vedi [protocollo](docs/protocollo.md#frecce-della-radio-e-menu).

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

### Cruscotto

```sh
cd host && python3 -m venv .venv && .venv/bin/pip install -e '.[dev]'
.venv/bin/bme gui          # oppure: .venv/bin/bme --sim gui (senza scheda)
```

Il cruscotto controlla Bluetooth, audio, codec (compresi i registri), CAN, traffico ed emulatore.
Usa i comandi della console e le righe `@{json}` che il firmware manda dopo `api on`: vedi
[docs/cruscotto.md](docs/cruscotto.md). Aprire o chiudere il cruscotto non resetta la scheda.

### Bluetooth e audio

Il telefono vede «deddas Panda» come dispositivo audio da auto. L'audio esce in I2S verso il codec
WM8960 (uscita di linea verso la radio). Comandi: `codec`, `codec vol <dB>`, `codec spk on`
(cassa del banco), `codec mic on`, `audio tone 1000 -12` (tono di prova), `audio` (livelli).
Le impostazioni del codec restano salvate.

Accoppiamento: «deddas Panda» è visibile per **3 minuti dall'accensione** (o dopo `bt discover on`);
poi accetta solo i telefoni già accoppiati. Si usa il confronto numerico: il codice di 6 cifre
compare sul telefono, in console e, con l'emulatore attivo, **sul quadro** («PIN 123456»). Di
default l'ESP32 accetta e si conferma sul telefono; con `bt pin manual` serve anche SOURCE/OK al
volante (MUTE/ESC rifiuta) o `bt pin ok`. Tiene **al massimo 5 telefoni**: al sesto cancella quello
usato meno di recente (`bt phones` li elenca). All'accensione prova a ricollegarsi ai telefoni
salvati, dal più recente.
Titolo, artista, album e posizione compaiono sulla console (`[bt] ...`). Sono i dati che poi
andranno sul quadro tramite 0x0A394021.

## Prima prova in auto (sniff)

Checklist completa passo-passo: [`docs/prova-auto.md`](docs/prova-auto.md).

1. Banco: flash, monitor, accoppia il telefono e controlla che arrivino i metadati `[bt]`.
2. Auto, quadro acceso, ESP32 alimentato da USB (portatile): collega **solo** B-CAN H/L e massa.
3. `auto` per trovare il bitrate, poi `ids` per vedere i nodi presenti.
4. `log changes`, poi premi MEDIA, i tasti radio, il volume... con un `mark` prima di ogni azione.
5. Salva il log: è quello che serve per confermare gli ID di Montefoschi sulla Panda.

## Emulatore Blue&Me

Cosa fa, da dove vengono gli ID e cosa va verificato: [`docs/protocollo.md`](docs/protocollo.md).
Tutti gli ID e i valori sono in **`firmware/src/bme_ids.h`**: se sulla Panda sono diversi si
cambia solo quel file.

1. **Prova senza trasmettere** (CAN in listen-only): `emu dry`. L'emulatore reagisce ai frame veri
   del body e stampa `[emu] prova 0E094021#001E` per ogni frame che manderebbe. Nel log si
   confrontano le "risposte" con le richieste del body (`0E094000`, `1E114000`). Premendo i tasti al
   volante compare `[emu] tasto ...`.
2. Attiva il nodo Blue&Me nel body computer con MultiECUScan (dopo aver salvato la
   configurazione originale).
3. **Trasmissione:** `normal` e poi `emu on`. Con `emu log on` si vedono anche i frame trasmessi.
   Entrambe le impostazioni restano salvate: alla prossima accensione l'emulatore trasmette da
   solo. Per tornare al sicuro: `emu off` e `listen`.

Test della codifica del testo sul PC (confronta con l'algoritmo di Montefoschi):

```sh
gcc -Wall -Ifirmware/src -o /tmp/test_bme_text firmware/test/test_bme_text.c firmware/src/bme_text.c && /tmp/test_bme_text
```

Cancellazione dell'eco (`firmware/src/aec.c`, C puro) con un eco simulato:

```sh
gcc -O2 -Wall -Ifirmware/src -o /tmp/test_aec firmware/test/test_aec.c firmware/src/aec.c -lm && /tmp/test_aec
```
