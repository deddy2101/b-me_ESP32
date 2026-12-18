# b&me ESP32 — emulatore Blue&Me per Panda 319

- Rispondere all'utente **in italiano**.
- Contesto, fonti e protocollo: `docs/handoff.md`. Hardware e collegamenti: `docs/hardware.md`.
- Remote: `git@github.com:deddy2101/b-me_ESP32.git` (SSH: su HTTPS non ci sono credenziali).

## Build

- `~/.platformio/penv/bin/pio run -d firmware -e devkit` (`pio` non è nel PATH). Piattaforma
  `espressif32@6.12.0`, ESP-IDF 5.5.0, già installata.
- **Il percorso del progetto non deve contenere `&`**: PlatformIO passa i percorsi alla shell senza
  virgolette e la build si rompe (`sh: me_eps/firmware=.: not found`). Per questo la cartella è
  `bme_eps` (prima era `b&me_eps`); un symlink non basta perché viene risolto.
- `PROJECT_VER` è fisso in `firmware/CMakeLists.txt`: con il repo senza commit `git describe` fa fallire CMake.
- Tabella partizioni: `board_build.partitions` in `platformio.ini` (PlatformIO ignora quella del sdkconfig).
- Il baud della console (921600) lo imposta `ui.c`: `CONFIG_ESP_CONSOLE_UART_BAUDRATE` da solo non basta in IDF 5.5.

## Cruscotto (`host/`)

- Python, PySide6: `host/.venv/bin/bme gui` (`--sim` senza scheda); test `host/.venv/bin/python -m pytest -q`
  (anche la GUI, offscreen). Screenshot di ogni pagina: `bme --sim gui --screenshot-dir <dir>`.
- Stessa struttura di dummyEarPods: `proto/client/state/sim` senza Qt, `gui/` sopra. Protocollo in
  `docs/cruscotto.md`: comandi testuali della console + righe `@{json}` di `firmware/src/api.c`.
  Un campo nuovo nello stato va in `api.c`, nel simulatore (`sim.py`) e nella doc.
- La seriale va aperta con DTR/RTS alti e senza HUPCL (`transport.open_serial`), altrimenti la
  chiusura della porta resetta la DevKit.
- Nella GUI ogni azione che può trasmettere sul CAN (modo normale, `send`, `emu on`) chiede conferma.

## Regole

- **Niente trasmissioni sul CAN dell'auto senza conferma dell'utente.** Il default è listen-only.
  Il modo normale e `slcan tx` si attivano solo con un comando esplicito.
- Gli ID di Montefoschi (Doblò 263) vanno confermati con uno sniff sulla Panda prima di usarli in TX.
- **La Panda dell'utente non ha mai avuto il Blue&Me**: il nodo 0x4021 va attivato nel body computer
  con MultiECUScan (PROXI). Prima di cambiare la configurazione, salvare quella originale.
- `bt_audio.c` e `audio_out.c` vengono da `deddy2101/dummyEarPods` (`fw-bt`), un progetto provato
  dall'utente: mantenere lo stesso pattern (callback → coda → task di lavoro).

## Schema

- `hardware/bme-interface/` è **generato** da `hardware/scripts/gen_schematic.py`: modifiche nello
  script, poi `python3 hardware/scripts/gen_schematic.py --check`, che rigenera e confronta la
  netlist con `EXPECTED`/`POWER`. Lancia anche `kicad-cli sch erc` (deve dare 0 violazioni).
  KiCad 10 è installato come flatpak: `flatpak run --command=kicad-cli org.kicad.KiCad ...` (lo script
  lo trova da solo). Il flatpak non scrive in `/tmp`: esportare dentro la cartella del progetto.
- Solo fili per i segnali (richiesta dell'utente): niente net label. Per GND/+5V/+3V3 si usano i
  simboli di alimentazione.
- I pin in `firmware/src/pins.h` devono coincidere con lo schema.

## Stato (2026-12-08)

**Provato in auto sulla Panda** (dettagli in `docs/protocollo.md`, sezione Panda 319): nodo 4021
allineato col body via MultiECUScan (PROXI in NVS, risposta UDS su 0x61), sorgente Blue&Me sulla
radio con titolo che scorre, titolo e chiamante sul quadro, frecce della radio (brani e menu della
scheda: accoppiamento, richiama, Siri, info, cancella telefoni), vivavoce con nome dalla rubrica
(PBAP), silenzio quando la rete si spegne e sleep del TJA1055.
Impostazioni in NVS sulla scheda: CAN normal, autostart, emu on, sleep auto 15, log all, bt pin off.
Aperti: codec WM8960 "non trovato" in auto (niente audio dalle casse), significato dei byte 41/49
del blocco PROXI, configurazione PROXI senza MultiECUScan (scrittura `2E 2023` da fare con conferma).
RAM: con A2DP + HFP + PBAP collegati ~51 KB di heap libero.
Il quadro tiene fisso il nostro testo e blocca trip/menu: mandarlo solo quando cambia e toglierlo.

## Emulatore Blue&Me

- **Tutti gli ID e i valori del protocollo stanno in `firmware/src/bme_ids.h`**: non scrivere ID
  o payload altrove. Vengono dal Doblò di Montefoschi, da confermare sulla Panda.
- Modi (`emu off|dry|on`, salvati in NVS): `dry` stampa i frame senza trasmetterli. Trasmette solo
  con `emu on` **e** il CAN in `normal`; di default è spento.
- La codifica del testo (`bme_text.c`) è C puro: dopo una modifica eseguire il test sul PC
  `firmware/test/test_bme_text.c` (comando nel README).

## Vivavoce: antieco

- `aec.c` (C puro, test `firmware/test/test_aec.c`, comando nel README): riferimento = campioni
  scritti sull'I2S (`tx_write` in `audio_out.c`), NLMS nel task del microfono; il ritardo lo trova
  da solo a ogni chiamata (correlazione decimata). Dopo, in `hfp.c`, il soppressore del residuo.
- Il microfono non deve saturare: con il segnale tagliato l'antieco rende poco (`call mic`).
- Regolazioni da console: `call aec ...`, `call es ...`; stato con `call` (ERLE, ritardo, tempo di calcolo).
- Prova in auto 2026-12-18 (mSBC 16 kHz): heap libero in chiamata ~30 KB senza antieco (quello da
  35 KB non partiva, ora ~15 KB, minimo 15 KB liberi); ritardo trovato ~750-930 campioni dal fronte,
  eco -10/-20 dB, calcolo 2-5 ms su blocchi da 15 ms; microfono a +20 dB senza saturare (picco ~5500).
  Con le casse a fondo scala (volume 15/15) il filtro può divergere e ripartire (reset).
