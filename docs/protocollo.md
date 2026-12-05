# Protocollo dell'emulatore Blue&Me

Codice: `firmware/src/bme_emu.c` (logica), `bme_text.c` (codifica del testo), **`bme_ids.h` (tutti
gli ID, i valori e i tempi)**.

Fonte: Francesco Montefoschi, Fiat Doblò 263, [fmntf/fiatcan](https://github.com/fmntf/fiatcan):
`FiatProtocol.py`, `initproxi.c`, `CanOneHertzLoop.py`, `TextMessage.py` e i log in `Traces/`.
**Niente è ancora verificato sulla Panda 319.**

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
