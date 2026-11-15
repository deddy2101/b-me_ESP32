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
- Solo fili per i segnali (richiesta dell'utente): niente net label. Per GND/+5V/+3V3 si usano i
  simboli di alimentazione.
- I pin in `firmware/src/pins.h` devono coincidere con lo schema.

## Stato (2026-11-15)

Firmware di test scritto e compilato (devkit e d1mini), **mai provato su hardware**: sniffer
(log candump, tabella ID, autobaud, filtro), slcan, Bluetooth A2DP/AVRCP, driver WM8960.
Schema KiCad pronto (ERC 0). Pezzi ordinati: TJA1055T/3, adattatori SO14, WM8960 SparkFun,
cavo OBD a 16 pin. Prossimi passi: montaggio, prova sul banco, sniff in auto (vedi README).
