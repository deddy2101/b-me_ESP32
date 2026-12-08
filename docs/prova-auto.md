# Checklist prova in auto — Panda 319

Da seguire sul PC di lavoro (clone `~/devDeddy2101/b-me_ESP32`). Prima di tutto:

```sh
git pull
```

Tutti gli ID/valori del protocollo sono in `firmware/src/bme_ids.h`; se sulla Panda sono diversi si
cambia solo quel file. **Regola d'oro: niente trasmissione sul CAN senza motivo.** Il default è
listen-only; si trasmette solo con `normal` e, per l'emulatore, `emu on`.

## 0. Collegamenti (vedi docs/hardware.md e lo schema PDF)
- **CAN**: A1 (B-CAN H) → CANH, A3 (B-CAN L) → CANL. Verifica col tester a quadro acceso:
  CANH ~0 V, CANL ~5 V; se invertiti, scambia.
- **Massa**: A8 → GND, in comune con la radio.
- **Alimentazione**: 12 V (dalla radio, come già fatto) → D1 → modulo, con **fusibile 1 A**.
  Regola l'uscita dell'LM2596 a **5,0–5,1 V** (sotto 4,5 V il TJA resta in standby).
- **Audio** (per ora si resta sull'AUX col ponticello): l'uscita WM8960 andrà sui pin **1/2/3 del
  connettore C blu** (AUX sx/dx/massa da Blue&Me), HPL/HPR con 10 µF in serie, GND audio (non OUT3).
  Il ponticello su C18/19/20 si toglie SOLO quando col tasto MEDIA compare la sorgente Blue&Me.

## 1. Flash e verifica scheda
```sh
~/.platformio/penv/bin/pio run -d firmware -e devkit -t upload
~/.platformio/penv/bin/pio device monitor -d firmware -e devkit   # console 921600
```
- `status` → CAN, TJA ERR_N, heap.
- `codec` → deve trovare il WM8960 (0x1A). Se "non trovato": controlla 3V3/5V della breakout, GND
  comune, SDA21/SCL22 non invertiti.
- Accoppia il telefono (BT): `bt` per lo stato; i metadati arrivano come `[bt] ...`.

## 2. Sniff all'accensione (NON trasmette)
```
listen
log changes
auto          # trova il bitrate reale del B-CAN
ids           # nodi presenti
```
- Gira la chiave / accendi: controlla che compaiano i nodi (body 4000, quadro 4003, radio 4005).
- **Se il nodo 4021 (Blue&Me) risponde già**, la Panda ha già un Blue&Me → non è il caso previsto.

## 3. Attivare il nodo Blue&Me nel body (MultiECUScan)
- **Salvare prima la configurazione PROXI originale** del body computer.
- Aggiungere il nodo **0x4021** (Blue&Me) e rifare l'allineamento PROXI.
- Senza questo, dopo, il contachilometri può lampeggiare (controllo PROXI).

## 4. Emulatore in prova (NON trasmette)
```
emu dry
```
- Reagisce ai frame veri del body e stampa `[emu] prova 0E094021#...` per ogni frame che manderebbe.
- All'accensione deve comparire la "risposta" a `1E114000` (PROXI) e a `0E094000` (stato).
- Premendo i tasti al volante compare `[emu] tasto ...`.
- Nel log confronta le risposte con le richieste del body.

## 5. Emulatore acceso (TRASMETTE)
```
normal
emu on
emu log on     # opzionale: mostra i frame trasmessi
```
- Premi **MEDIA** (o SRC al volante): deve comparire la sorgente **Blue&Me** e, sul quadro, il testo
  del brano (titolo/artista dal Bluetooth).
- Prova i tasti al volante (successivo/precedente/play-pausa) e, se vuoi, una **chiamata** (`call`).
- `0E094000#001A...` dal body = richiesta di spegnimento: l'emulatore risponde `001A` come
  l'originale (non tiene sveglio il bus).
- Per tornare al sicuro: `emu off` poi `listen`. (emu_mode e normal/listen restano salvati in NVS.)

## 6. Sleep del transceiver (gestione batteria)
- Comando manuale: `sleep` → TJA in go-to-sleep, INH si apre, il buck si spegne.
  **Provato al banco**: dopo `sleep`, staccando la USB il modulo resta spento col solo 12 V.
- Auto-sleep (per l'alimentazione permanente su A4 +30): `sleep auto <sec>` abilita lo spegnimento
  dopo N s di bus fermo (mai in chiamata); `sleep auto off` lo disattiva. **Default off.**
  **Prima misura in auto**: a chiave tolta, con `log all` o il contatore dei frame, guarda dopo
  quanto il B-CAN tace, poi imposta `sleep auto` a un valore poco sopra (es. 10–15 s).

## Note / trappole
- In listen-only, se fai da body e poi torni ad ascoltare senza altri nodi che fanno ACK, la radio
  ripete `06314005` all'infinito: in auto non succede (gli altri nodi fanno ACK).
- Se la radio chiede "RADIO CODE" al banco è perché manca il body vero (CANCHECK): **in auto il body
  la sblocca da solo**. Il Master Code (Code Card, 4 cifre 1-6) si inserisce solo se serve, senza
  tirare a indovinare.
- Gli ID vengono dal Doblò di Montefoschi: confermali sulla Panda prima di fidarti della TX.
