# Protocollo dell'emulatore Blue&Me

Codice: `firmware/src/bme_emu.c` (logica), `bme_text.c` (codifica del testo), **`bme_ids.h` (tutti
gli ID, i valori e i tempi)**.

Fonte: Francesco Montefoschi, Fiat Doblò 263, [fmntf/fiatcan](https://github.com/fmntf/fiatcan):
`FiatProtocol.py`, `initproxi.c`, `CanOneHertzLoop.py`, `TextMessage.py` e i log in `Traces/`.
Le tabelle sotto vengono dal Doblò. **Quello che vale sulla Panda 319, provato in auto il
2026-12-08, è nella sezione [Panda 319](#panda-319-provato-in-auto-2026-12-08)**, e dove le due cose
differiscono vince la Panda (i valori in `bme_ids.h` sono già quelli della Panda).

## ID

Sul Doblò il B-CAN va a 50 kbit/s con ID a 29 bit: `[topic 16 bit][mittente 16 bit]`.
I mittenti sono 4000 body computer, 4003 quadro, 4005 radio, 4021 Blue&Me.

| ID | Da | Cosa | Cosa fa l'emulatore |
|---|---|---|---|
| `0E094000` | body | stato della rete, ~1 s: `001C...` al risveglio, `001E0400106B` a regime | risponde subito su `0E094021` con i primi 2 byte del body (`001E`) |
| `1E114000` | body | richiesta PROXI (DLC 0), solo all'avvio | risponde su `1E114021` con i 6 byte degli altri nodi |
| `1E11xxxx` | altri nodi | risposte PROXI, es. `362630045880` | impara i 6 byte |
| `06354000` | body | tasti al volante, primi 2 byte | SU = brano successivo, GIU = precedente, MUTE = play/pausa; per il telefono vedi sotto |
| `06314005` | radio | sorgente attiva, byte 4 bit `0x10` = Blue&Me | play quando si passa a Blue&Me, pausa quando si esce |
| `06314021` | noi, 1 s | canale audio, ultimo byte (byte 6 = flag) | `84` media player se c'è un telefono, `80` muto se no; in chiamata `81` (telefono), con Siri `82` (voce), entrambi con byte 6 = `04` (bloccato) |
| `08094021` | noi, 1 s | tempo del brano: `MM SS 48 78 00 00 00 00`, minuti e secondi scritti in decimale | posizione AVRCP del telefono; in chiamata la durata |
| `0A014021` | noi, 1 s | watchdog: `4000000000000002`, dopo 20 ms `5000000000000002` | fisso |
| `0A394021` | noi | testo | brano: al cambio e ogni 5 s; senza brano `0028000000000000` ogni secondo |

I frame periodici partono solo se il bus è sveglio, cioè se c'è stato traffico negli ultimi 3 s.
Quando l'auto si spegne il traffico si ferma e l'emulatore tace.

Chiave (byte 2 bit `04` di `0E094000`) e radio (byte 4 bit `08` di `0A114005`): solo con la chiave
tolta **e** la radio spenta il telefono viene staccato (dopo 1,5 s, mai durante una chiamata o Siri;
A2DP e HFP) e la scheda resta non connettibile, così l'iPhone salva la posizione dell'auto. La pausa
la manda lo spegnimento della radio. Con la radio accesa a chiave tolta il Bluetooth resta attivo.
Chiave inserita o radio riaccesa: di nuovo connettibile, riconnessione ai telefoni salvati e play se
la pausa l'avevamo messa noi e la radio è sul Blue&Me.

Sequenza nel secondo, come sul Doblò: canale audio, +200 ms tempo, +250 ms watchdog ×2,
+400 ms testo (frame a 15 ms l'uno dall'altro).

### PROXI

Nel log del Doblò il Blue&Me non risponde alla prima richiesta del body; alla seconda risponde
subito, prima degli altri, con gli stessi 6 byte. L'emulatore fa lo stesso: se conosce già i byte
risponde subito, altrimenti risponde appena li manda un altro nodo, entro 300 ms. `initproxi.c` di
Montefoschi copia la risposta del nodo 4003.

## Telefono (vivavoce, `hfp.c`)

Durante una chiamata, o mentre è attivo l'assistente vocale con l'audio sull'auto:

- canale audio `81` (telefono) o `82` (voce) con il flag "bloccato": la radio lascia la sua sorgente
  e passa il nostro audio, che va a 16 kHz (mSBC) o 8 kHz (CVSD) invece che alla frequenza della musica;
- testo del brano: cartella `TELEFONO`, artista = stato (`IN ARRIVO`, `CHIAMO`, `IN CORSO`, `SIRI`),
  titolo = numero (`NUMERO PRIVATO` se il telefono non lo manda);
- tempo del brano = durata della chiamata in corso.

Tasti al volante, con qualunque sorgente della radio:

| Tasto | In arrivo | In corso / in uscita | Nessuna chiamata |
|---|---|---|---|
| SRC (OK) | risponde | — | (musica) |
| WINDOWS | risponde | — | apre/chiude Siri |
| MUTE (ESC) | rifiuta | chiude | (play/pausa) |

In chiamata SU/GIU non comandano la musica. **Da verificare sulla Panda**: come la radio e il
quadro mostrano il testo e se il canale `81` interrompe davvero la sorgente.

## Testo (`0A394021`)

Caratteri da 6 bit (`0`–`9` = 1–10, `.` = 11, `A`–`Z` = 12–37, spazio = 40, poi `_ ? ° ! + - : / # *`);
`000000` = fine, `111111` = separatore.

- **Brano:** il flusso è cartella (o `000000`), separatore, artista (max 14), separatore, titolo
  (max 18). È diviso in pezzi da 48 bit; ogni frame è `[N-1 | indice] 2A [6 byte]`, es. `302A...`,
  `312A...`, `322A...`, `332A...`.
- **Quadro:** 2 frame con prefisso `1016` / `1116` (`101A` / `111A` con le frecce del menu) e 96 bit
  di testo. `0000000000000000` cancella. Dalla console: `emu text CIAO`, `emu clear`.

Le stringhe vengono messe in maiuscolo, senza accenti (`perché` → `PERCHE`); i caratteri che non
esistono diventano spazi. `firmware/test/test_bme_text.c` confronta i frame con quelli che produce
l'algoritmo di Montefoschi.

## Panda 319 (provato in auto, 2026-12-08)

Sniff completo in `riferimenti/sniff-radio-20261208.txt` (non versionato, con i `MARK` di ogni prova).

### Nodi e rete

Nodi sul B-CAN: 4000 body, 4001 motore, 4002/4006 (dal C-CAN attraverso il gateway), 4003 quadro,
4005 radio, 401A (airbag?), 4021 noi.

Stato della rete `0E094000`, byte 1: `0E`/`1C` all'avvio, `1E` a regime; a chiave spenta `1A`, poi
`1B` (tutti zitti), poi `18` (sonno). Il bit `0x04` acceso = rete attiva (`BME_STATUS_ACTIVE`).
Byte 2 del body: `04` = chiave inserita (`001E0400006F`); senza chiave `001E00000029` (rete
svegliata da porta o chiusura). Gli altri nodi rispondono su `0E09xxxx`: il quadro senza chiave
`001A` ("posso dormire"), la radio `0002`. **Senza chiave l'emulatore risponde `001A`** (salvo
chiamata o Siri in corso): rispondendo `001E`, dopo l'apertura di una porta il body teneva la rete
sveglia all'infinito. Con la correzione la rete si spegne (`1B`) da sola.
**L'emulatore tace quando il bit è spento**: se trasmettesse nella finestra `1B`→`18` la rete si
risveglierebbe e l'auto non andrebbe più a dormire (era il LED sempre acceso). Con `sleep auto 15`
dopo 15 s di bus fermo il TJA1055 va in sleep e il buck si spegne; se arriva traffico (ERR_N o RXD
bassi) il CAN riparte da solo (`can_bus_wake_pending`).

### PROXI e allineamento

Al primo avvio dopo la configurazione il body chiede `1E114000` e ogni nodo risponde sul suo
`1E11xxxx` con 6 byte: sulla Panda `063190054510` (codice della vettura). Se il nostro nodo non
risponde il contachilometri lampeggia. L'emulatore li impara dagli altri nodi e **li salva in NVS**
(`bme/proxi`), così risponde anche alla prima richiesta dopo un riavvio.

Configurazione del body (UDS su `18DA40F1`, nessuna protezione: niente servizio `27`). MultiECUScan
fa, per ogni nodo (body `40`, quadro `60`, `C0` e noi `61`): `10 03`, `22 2023` (blocco PROXI, 134
byte), `22 40A1`/`40A2` (maschere dei nodi), `2E 2023` (scrittura), `22 102A`/`40AA` (verifica).
Il blocco inizia col codice della vettura. Differenze rispetto all'originale (salvato nello sniff e
nelle foto in `riferimenti/mes-originale-20261208/`):

| byte | prima → dopo | significato |
|---|---|---|
| 29 | `00` → `02` | nodo 0x21 (Blue&Me) nella maschera dei nodi configurati |
| 37 | `00` → `02` | lo stesso, seconda maschera |
| 41 | `83` → `C3` | bit `0x40`: probabilmente "telematica/Blue&Me presente" |
| 49 | `00` → `A0` | audio stereo/mute via CAN + display "Comfort/1 riga" |

Il significato dei byte 41 e 49 va confermato cambiando un'opzione alla volta. Per non far fallire
l'allineamento ("errore TCM") l'emulatore risponde alla diagnosi su `18DA61F1` → `18DAF161`
(ISO-TP con flow control `30 00 00`): `10` → `50 xx 00 32 01 F4`, `3E` → `7E 00`, `2E 2023` →
`6E 20 23`, il resto risposta negativa.

### Radio

| ID | Cosa |
|---|---|
| `0A114005` | byte 0 = sorgente: bit `0xA0` accesi = la nostra (`F8`, `B8`, `E4`, `E0`), spenti sulle altre (`58` FM, `44`); byte 1-2 = frequenza FM (`0376` = 88,6 MHz); byte 4 = `02` radio accesa, `0A` dopo la chiave tolta, `00` col nostro canale bloccato (ipotesi da confermare: bit `08` = radio spenta, anche dal tasto; l'emulatore la tratta come un'altra sorgente e stampa ogni cambio del byte). Sul Doblò era `06314005` byte 4 |
| `06314005` | tasti, accesi finché premuti: byte 0 bit `01` = su, bit `08` = MEDIA; byte 1 `80` = giù, `40` = sinistra, `20` = destra. I tasti 1–6 non vanno sul CAN |
| `0A194005` | testo della radio per il quadro (stazione, "MP"), che il quadro **non mostra più** dopo la nuova configurazione |

La radio mostra 12 caratteri per riga e non scorre da sola: l'emulatore fa scorrere
"TITOLO - ARTISTA" di un carattere ogni 500 ms. La riga 2 la impagina la radio: "FOLDER:" + 4
caratteri se c'è la cartella, "ARTIST:" + artista se la cartella è vuota (`MENU`, `BT`, `TEL` per
menu, accoppiamento e chiamata). In chiamata la radio mostra la sua scritta fissa "B&ME PHONE".

Prova dei tipi di messaggio (`emu raw <tipo> <campi>`, 2026-12-08): i tipi `26`, `2E`, `3A`, `22`,
`2B`, `0A` e i flussi con 1 o 2 campi non cambiano l'etichetta. **Con un quarto campo**
(`ABCD|ARTISTA|TITOLO|EXTRA`, mandato una volta sola) l'etichetta sparisce e la riga 2 mostra il
**tempo del brano**. Rimandando il testo ogni 500 ms (scorrimento) la radio resta su "FOLDER:";
con la cartella vuota pure. Viste con la freccia giù (salvate in NVS): TEMPO (quarto campo,
cartella `BT`, testo mandato solo al cambio, senza scorrimento), ARTISTA, CARTELLA. **Da verificare**
se la vista TEMPO col testo fermo passa davvero al tempo e dopo quanti secondi.

### Quadro

Riga da **14 caratteri** (display "Comfort/1 riga"). Il testo `0A394021` con prefisso `1016`/`1116`
**resta fisso e blocca il computer di bordo** (trip, menu) finché non si manda il frame vuoto; ogni
invio, anche uguale, lo fa ridisegnare e lampeggiare. Quindi l'emulatore:

- manda un testo solo quando cambia;
- mostra "TITOLO - ARTISTA" per un giro di scorrimento, poi lo toglie e il quadro mostra "MP play";
  dopo `emu panel <s>` secondi (default 1, `once` = una volta a brano) lo rimanda;
- in chiamata mostra il nome dalla rubrica (o il numero) e lo stato.

`0C214003` = data e ora in BCD (`HH MM DD MM YYYY`).

### Frecce della radio e menu

Fuori dal menu, con la radio sulla nostra sorgente: giù = vista successiva della radio,
destra = brano successivo, sinistra = precedente,
sinistra tenuta 1,5 s = play/pausa, destra tenuta 5 s = accoppiamento. **Su** apre il menu sul quadro
(e sulla radio): su/giù scorrono, destra conferma, sinistra esce, si chiude da solo dopo 10 s.

| Voce | Cosa fa |
|---|---|
| ACCOPPIA | visibile per 3 minuti anche con un telefono collegato; ad accoppiamento riuscito torna invisibile e mostra "ACCOPPIATO" |
| RICHIAMA | richiama l'ultimo numero (senza chiamata in corso) |
| SIRI | assistente vocale (senza chiamata in corso) |
| AUDIO TELEFONO / AUTO | sposta l'audio della chiamata (solo in chiamata) |
| INFO | batteria e segnale del telefono |
| CANCELLA TEL | cancella tutti i telefoni accoppiati: chiede conferma con una seconda destra |
| ESCI | chiude |

### Telefono

- Accoppiamento senza codice (`bt pin off`, Just Works): l'iPhone non mostrava mai il PIN.
- Lo squillo (`ESP_HF_CLIENT_RING_IND_EVT`) arriva dallo stack **con il parametro NULL**: copiarlo
  mandava in crash la scheda e la chiamata tornava sulla radio.
- Il nome di chi chiama viene dalla rubrica (PBAP, `pbap.c`): ricerca per numero fatta dall'iPhone
  (~35 ms), se non trova scorre la rubrica intera (~6 s); i nomi trovati restano in NVS (16). Sull'iPhone
  va concesso l'accesso ai contatti per "deddas Panda".

## Cosa cambiare se la Panda è diversa

Tutto in `bme_ids.h`, oppure con `build_flags` in `platformio.ini`
(es. `-DBME_NODE_RADIO=0x4006`):

- **un nodo con un altro indirizzo** → `BME_NODE_BODY`, `BME_NODE_RADIO`, `BME_NODE_SELF`;
- **un messaggio con un altro topic** → il suo `BME_TOPIC_*`;
- **ID a 11 bit** (come l'Alfa 159, dove lo stato è `0x707`) → `BME_EXTENDED_ID 0` e ogni
  `BME_ID_*` scritto per intero;
- **valori dei payload** (canali audio, tasti, watchdog, coda del tempo) → le costanti nella
  sezione corrispondente.

## Da verificare con lo sniff sulla Panda

1. Bitrate (`auto`) e se gli ID sono a 29 bit con lo stesso schema topic/mittente.
2. `0E094000` del body e chi risponde: se c'è un nodo 4021 la Panda ha già un Blue&Me (non è il caso).
3. Risposte PROXI degli altri nodi a `1E114000`.
4. Tasti al volante (`06354000`) con `mark` prima di ogni tasto.
5. Sorgente della radio (`06314005`): premendo SRC, la Blue&Me compare solo dopo aver attivato
   il nodo 4021 con MultiECUScan.
6. Con `emu dry` il log deve mostrare le "prove" di risposta pochi ms dopo ogni richiesta del body.
