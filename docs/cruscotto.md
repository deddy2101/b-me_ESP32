# Cruscotto di debug (`host/`)

Programma per il PC che controlla la scheda dalla seriale, sullo stesso modello di dummyEarPods
(`host/dep`). Ha una GUI in PySide6 e una riga di comando, e c'è un simulatore per lavorare senza
scheda.

## Installazione e avvio

```sh
cd host
python3 -m venv .venv
.venv/bin/pip install -e '.[dev]'

.venv/bin/bme gui                     # cerca la scheda da solo (CP210x, CH340...); --port /dev/ttyUSB0
.venv/bin/bme --sim gui               # senza scheda
.venv/bin/bme status                  # stato in breve (--json: tutto)
.venv/bin/bme send codec spk on -10   # un comando della console, con le risposte
.venv/bin/bme monitor -i --state      # console interattiva con lo stato
.venv/bin/python -m pytest -q         # test (la GUI gira anche senza schermo)
```

Il cruscotto e `pio device monitor` non possono tenere aperta la seriale nello stesso momento.

**Aprire la porta non resetta la scheda.** Sulla DevKit, DTR e RTS del CP2102 comandano EN e IO0.
Su Linux il kernel li abbassa quando la porta si chiude (HUPCL), e prima ogni chiusura riavviava
l'ESP32, facendo cadere il Bluetooth. Ora `bme` apre la porta con DTR e RTS alti e toglie HUPCL.
Il pulsante «Reset scheda» fa un reset vero dalle stesse linee, come esptool.

## Pagine

| pagina | cosa si controlla |
|---|---|
| Panoramica | porta, simulatore, reset, frequenza dello stato; riquadri di BT, audio, codec, CAN, emulatore e scheda; azioni rapide |
| Bluetooth | brano e avanzamento; stop, precedente, indietro e avanti veloce (tenendo premuto), play/pausa, successivo; tasti volume del telefono; volume assoluto AVRCP; scollega/ricollega; visibilità; volume applicato ai campioni; dimentica gli accoppiamenti |
| Audio e codec | livelli L/R del segnale mandato al DAC, buffer, persi/svuotamenti, muto; tono di prova (frequenza, livello, canali); **cassa classe D** (accesa, volume, guadagno DC/AC); uscita di linea (accesa, volume); volume e muto del DAC; microfono (boost, PGA); reinizializzazione del codec |
| Registri WM8960 | copia dei 56 registri con nomi e bit, scrittura del singolo registro o dei singoli bit |
| CAN | bus B/C, bitrate, avvio/arresto, solo ascolto / normale (con conferma), autostart, autobaud; stato del controller, del TJA1055 ed ERR_N; contatori; log sulla seriale (tutti, solo se cambiano, nessuno), filtro, segnaposto; invio di un frame (solo in modo normale, con conferma) |
| Traffico CAN | tabella degli ID (dal log ricevuto o quella del firmware), byte appena cambiati in giallo; log dei frame, pausa, salvataggio in formato candump |
| Emulatore Blue&Me | spento, prova o acceso (con conferma); log dei frame trasmessi; contatori di stato e PROXI; sorgente della radio, tasti, testo sul quadro |
| Console | tutte le righe della scheda, comandi a mano con la cronologia |

Ogni comando parte come riga di testo. La vista cambia solo quando arriva lo stato successivo che
conferma il comando: se un interruttore non resta acceso, la scheda non ha eseguito il comando.

## Protocollo (firmware `api.c`)

Il cruscotto usa la console di sempre. Manda gli stessi comandi testuali che si scrivono a mano
(elenco con `help`). La scheda risponde con il suo testo e, dopo `api on`, aggiunge delle righe JSON
precedute da `@`:

| comando | risposta |
|---|---|
| `api on [ms]` | `@{"t":"hello",...}`, poi `@{"t":"st",...}` ogni `ms` (default 250, da 50 a 5000). Disattiva l'eco dei caratteri |
| `api off` | smette di mandare lo stato |
| `api hello` / `api state` | una riga subito |
| `codec regs` | `@{"t":"regs","v":[56 valori]}` (con `api on`; senza, una tabella di testo) |
| `ids json` | `@{"t":"ids","part":i,"parts":n,"total":N,"full":k,"l":[[id,ext,rtr,dlc,"dati",cambiati,conteggio,cambi,periodo_ms,età_ms],...]}` |

I frame CAN restano nel formato `candump -l`, `(sec.usec) can0 ID#DATI`. Le righe che iniziano
con `#` o `[bt]` sono messaggi per l'utente. In slcan il JSON non esce.

Campi di `st`:

- `up`, `heap`, `heap_min`: millisecondi dall'avvio e heap libero (attuale e minimo).
- `bt`: `conn`, `strm`, `avrc`, `peer`, `mac`, `play` (0 fermo, 1 play, 2 pausa, 3/4 avanti/indietro
  veloce), `title`, `artist`, `album`, `dur`/`pos` in ms (-1 se non noti), `rate`, `vol` (0..127),
  `vol_sync` (il telefono usa il volume assoluto), `disc` (visibile), `bonded`,
  `pin` (codice dell'accoppiamento in corso, -1 se nessuno), `pin_wait` (codice in attesa di conferma).
- `hf` (vivavoce, HFP): `conn`, `call` (0 nessuna, 1 in arrivo, 2 composta, 3 squilla dall'altra
  parte, 4 in corso), `sco` (0 audio sul telefono, 1 CVSD 8 kHz, 2 mSBC 16 kHz), `num`, `held`, `wait`,
  `sig`/`batt` (0..5, -1 non noto), `vol` (0..15), `inband`, `vr`, `rx`/`tx` (byte PCM ricevuti e
  mandati), `mic_short`/`mic_drop` (microfono senza dati / campioni scartati), `boost`/`pga`.
- `au`: `rate`, `pushed`/`over`/`under` (byte ricevuti, scarti per buffer pieno, svuotamenti),
  `buf`/`buf_size`, `playing`, `peak_l`/`peak_r` (picco 0..32767 da una riga all'altra), `tone`
  (Hz, 0 = spento), `tone_db`, `tone_ch` (1 L, 2 R, 3 entrambi), `mute`, `swvol`, `mic_peak` (picco dell'ingresso ADCDAT, canale sinistro), `rec`, `rec_play`,
  `rec_len`, `rec_cap` (campioni della registrazione di prova), `rec_rate` (Hz).
- `cd`: `ok`, `rate`, `line`/`line_on`, `spk`/`spk_db`, `dc`/`ac` (codici del guadagno 0..5),
  `dac`/`dac_mute`, `mic`/`boost`/`pga`, `i2c_err`.
- `can`: `run`, `bus` (`b`/`c`), `br`, `lo` (listen-only), `rx`, `miss`, `ovr`, `berr`, `txf`,
  `tec`, `rec`, `state`, `err_n`, `tja` (TJA1055 in modo normale), `log`, `filter` (`[id, mask]` o
  null), `autostart`, `slcan_tx`.
- `emu`: `mode`, `tx`, `awake`, `tx_ok`, `tx_fail`, `st_req`, `st_rep`, `px_req`, `px_rep`, `proxi`
  (hex o null), `radio` (-1, 0, 1), `buttons`, `log`.

Se la scheda si riavvia (riga `# b&me ESP32 — ...`) o lo stato non arriva per 2,5 s, il client
rimanda `api on` da solo.

## Comandi aggiunti al firmware per il cruscotto

```
bt stop | volup | voldown | ff | rew | toggle
bt hold ff|rew  /  bt release ff|rew        avanti/indietro veloce tenendo premuto
bt vol <0-127>                              volume assoluto (notificato al telefono)
bt disconnect | connect | discover on|off | swvol on|off
audio | audio tone <Hz> [dBFS] [l|r|lr] | audio tone off | audio mute on|off
codec line on|off | codec boost <dc> <ac> | codec dac <dB> | codec dacmute on|off
codec reg <r> [val] | codec regs | codec reset
mic | mic rec [s] | mic play | mic stop   livello del microfono, registrazione di prova in RAM e riascolto
call | call answer|hangup|redial | call dial <n> | call siri on|off | call audio car|phone
call mic <boost> <pga> | call vol <0-15>     vivavoce (HFP)
ids json | api on [ms] | api off | api hello | api state
```

Le impostazioni del codec (volume linea, cassa accesa e volume, guadagni, volume del DAC) si salvano
in NVS e vengono riapplicate all'avvio. Per questo le impostazioni salvate sono passate alla
versione 3, e alla prima accensione col firmware nuovo tornano ai valori di default, CAN compreso.

## Pagina Auto

Spie dell'auto decodificate dai frame del B-CAN: frecce, luci, tergi, porte, finestrini, altro e
misure. Servono il B-CAN a 50 kbit/s e il log dei frame acceso (`log changes` basta: le frecce
cambiano a ogni lampeggio). La tabella dei segnali (ID, byte, bit, scala) è in `host/bme/car.py`
(`SIGNALS`), senza Qt; le righe senza ID sono «da mappare».

Ipotesi dalla prima cattura del 2026-11-26, senza mark delle azioni (byte contati da 0):

| frame | byte, bit | ipotesi |
|---|---|---|
| `02214000` | 2, 0x20 e 0x40 | frecce (lampeggiano ogni 0,34 s); non si sa quale sia la sinistra |
| `02214000` | 1, 0x20 e 0x08 | luci (posizione / anabbaglianti), base 0x28 a luci accese |
| `06214000` | 0, 0x08 | si spegne insieme alle luci |
| `02214000` | 1, 0x10 | abbaglianti / lampo |
| `02214000` | 1, 0x02 e 0x04 | leva destra: tergi o lavavetro |
| `02214000` | 3, 0x10 | da capire (luce interna? porta?) |
| `063D4000` | 1 | batteria, 0,16 V per unità (0x59 = 14,2 V a motore acceso) |
| `06214000` | 5 | lento: temperatura o carburante |
| `04294001` | 3 | impulsi 1/2: freno o frizione? |

Per confermarle: sniff guidato, un'azione alla volta (5 s attiva, 5 s ferma) con un `mark` prima di
ognuna; poi in `SIGNALS` si corregge la riga e si mette `confirmed=True`.
