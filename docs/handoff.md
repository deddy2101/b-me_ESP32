# Handoff — Panda 2012: emulatore Blue&Me con ESP32 + CAN

Nov 15, 2026 · @deddy

## Obiettivo e auto

Il progetto è fattibile: un ESP32 si presenta sul B-CAN come modulo Blue&Me, riceve audio Bluetooth e manda titolo e tempo del brano a radio e quadro strumenti. Il protocollo è già stato decodificato da altri su auto del gruppo Fiat; manca solo la conferma sulla Panda con uno sniff.

- **Auto:** Fiat Panda 2012 (319), 1.3 Multijet
- **Radio:** Continental originale; tasto MEDIA che oggi alterna AUX (ponticello dietro la radio) e radio/CD
- **Bluetooth di fabbrica:** probabilmente assente (si pensava Blue&Me o U-Connect, da verificare)
- **Comunicazione radio ↔ quadro:** via CAN (B-CAN)
- **Strumenti a disposizione:** MultiECUScan

L'idea iniziale: ESP32 + interfaccia CAN + amplificatore/uscita audio verso l'AUX, con l'ESP32 che simula i pacchetti che il modulo infotainment mandava a radio e quadro.

## Hardware

Serve un ESP32 classico: è l'unico della famiglia con Bluetooth Classic, necessario per A2DP (audio) e AVRCP (metadati e comandi).

| Componente | Scelta | Nota |
| --- | --- | --- |
| MCU | ESP32 classico (es. WROOM-32) | S3 e C3 non hanno Bluetooth Classic |
| Controller CAN | TWAI integrato nell'ESP32 | Supporta frame a 29 bit |
| Transceiver | TJA1055 se il bus è B-CAN low-speed fault-tolerant (\~50 kbps) | SN65HVD230 va bene solo per CAN high-speed |
| Audio | DAC/uscita verso la radio | AUX oppure ingresso Blue&Me (vedi sezione Audio) |

Da verificare: se la Panda ha B-CAN low-speed o CAN-IHS, e la velocità esatta del bus.

Scelta ESP32 vs Linux: Montefoschi ha usato un single board computer Linux perché voleva rifare tutta la centralina e prototipare comodo (stack Bluetooth, SocketCAN, Python). Per solo audio, titolo/tempo e tasti al volante l'ESP32 basta, si accende subito e non rischia di rovinare una SD se si toglie il quadro.

## Fonti trovate

La fonte principale è Francesco Montefoschi, che ha decodificato il B-CAN di un Fiat Doblò 263 per sostituire la centralina infotainment con una sua, con audio A2DP. Nessuna fonte trovata lo smentisce.

| Fonte | Auto | Cosa conferma |
| --- | --- | --- |
| [Fiat infotainment CAN messages (Medium)](https://medium.com/@fmntf/fiat-infotainment-can-messages-67591a22ed2f) | Doblò 263 | Fonte primaria: ID, sorgente audio, testo, PROXI, tasti al volante. Rimanda a repo Git con codice Python e log |
| Forum Fiat (Stilo) | Stilo | ID 0A114005 con primo byte = sorgente radio (FM, AM, CD, MP3): stesso ID e significato di Montefoschi |
| Utente Panda 4x4 2013 | Panda | Blue&Me guasto → contachilometri lampeggiante: è l'effetto del controllo PROXI |
| Progetto Giulietta 2011 | Alfa Giulietta | Blue&Me sostituito con Raspberry Pi Zero W partendo da fiatcan e dagli articoli Medium |
| [alfa-blue-me (GitHub)](https://github.com/karolkrupa/alfa-blue-me) | Alfa 159 | Emulatore Blue&Me su Raspberry |

Il Blue&Me era montato su Punto Evo, Panda e 500, quindi è probabile che usi lo stesso protocollo. Non ho trovato una conferma dell'ID testo 0x0A394021 proprio su una Panda: va verificato con uno sniff.

Codice di Montefoschi: Python 3 su Linux (SocketCAN, candump), non Arduino né ESP-IDF. La logica dei frame si porta facilmente su ESP32.

## Protocollo B-CAN (da Montefoschi, Doblò 263)

Gli ID sono a 29 bit: i primi 2 byte sono il topic, gli ultimi 2 il mittente. Tutto va confermato sulla Panda con un candump prima di trasmettere.

| Nodo | Indirizzo mittente |
| --- | --- |
| Body computer | 0x4000 |
| Radio | 0x4005 |
| Blue&Me | 0x4021 |

| ID / topic | Direzione | Funzione |
| --- | --- | --- |
| 0x06314021 | ESP32 → bus | Stato sorgente audio Blue\&Me; ultimo byte 0x84 = uscita attiva come lettore multimediale, la radio rende selezionabile la sorgente (altrimenti "No source available") |
| 0x0A394021 | ESP32 → bus | Testo su quadro strumenti / display radio; mappa caratteri in un articolo collegato (non ancora aperto) |
| 0x0E09xxxx | bus → ESP32 | Richiesta di stato: rispondere 0x001E (keep-alive) |
| 0x06354000 | body computer → bus | Tasti al volante, utilizzabili per avanti/indietro brano |
| 0x0A114005 | radio → bus | Sorgente radio: primo byte = FM/AM/CD/MP3 (confermato anche su Stilo) |

Il testo sarà probabilmente spezzato su più frame. Il tempo di riproduzione va costruito dai dati AVRCP.

## PROXI e body computer

Se il Blue&Me non è nella configurazione PROXI, va attivato con MultiECUScan prima di collegare l'ESP32, altrimenti il contachilometri lampeggia.

- **Blue&Me già presente di fabbrica:** il nodo 0x4021 è registrato. Nessun allineamento: l'ESP32 risponde alle richieste di stato e ripubblica lo stesso valore PROXI degli altri nodi. Montefoschi ha fatto così e il body computer l'ha accettato.
- **Blue&Me mai montato:** il nodo non risulta. Va aggiunto nella configurazione del body computer con MultiECUScan e poi rifatto l'allineamento PROXI. Non è certo che senza questo la radio accetti la sorgente.

Come capirlo: leggere la configurazione del body computer con MultiECUScan, oppure cercare il menu Blue&Me sul quadro.

La radio fisicamente non cambia tra auto con e senza Blue&Me: la sorgente si abilita via CAN (0x06314021). L'unica differenza possibile è nel cablaggio, dove i fili dell'ingresso Blue&Me potrebbero mancare.

## Audio: AUX o ingresso Blue&Me

La scelta dell'ingresso decide se la radio usa la sorgente Blue&Me o resta su AUX.

| Opzione | Pro | Contro |
| --- | --- | --- |
| AUX (ponticello attuale) | Già cablato e funzionante | La radio resta su AUX, non su sorgente Blue\&Me; non è certo che mostri il testo 0x0A394021 mentre è su AUX: da provare |
| Ingresso Blue&Me | Comportamento originale: sorgente dedicata selezionabile col tasto MEDIA | Bisogna trovare i pin sul connettore posteriore della radio; i fili potrebbero mancare nel cablaggio |

Il Blue&Me non ha un connettore separato: manda l'audio su linee analogiche dedicate che arrivano al connettore posteriore della radio. I pin esatti sulla Continental non sono noti: vanno presi dallo schema E3570 su eLearn o cercando posizioni vuote nel connettore.

## Comandi al volante

Ricerca completa, esempio di cablaggio Fiat e attivazione con MultiECUScan in
[`comandi-volante.md`](comandi-volante.md). Il pinout del cablaggio devioluci → body computer della
Panda 319 non è stato trovato online; non è stato dato a memoria per non rischiare collegamenti sbagliati.

- **Situazione:** devioluci con predisposizione per i comandi al volante, auto senza comandi di serie. Il cablaggio pronto si trova a circa 80 €, sono 4 fili.
- **Ricambio di riferimento:** comandi al volante Panda originali, codice 735540436 (visti in vendita a circa 60 €).
- **Percorso tipico:** i 4 fili passano dalla spirale contatti al connettore del devioluci. Un pezzo di cablaggio da una Panda allo sfascio costa molto meno.
- **Dopo il collegamento:** probabilmente vanno abilitati nel body computer con MultiECUScan, come il Blue&Me.
- **Collegamento al progetto:** una volta attivi, i tasti arrivano su 0x06354000 e l'ESP32 può usarli per cambiare brano.

## Schemi elettrici e link

Gli schemi ufficiali sono su eLearn Fiat; da qui non si sono aperti (errore del server), vanno aperti dal browser.

- [eLearn Panda 319 — Radiotelefono integrato, schema elettrico E3570 (Blue&Me)](https://lab-aftersales.fiat.com/elearn_testreda/frmMainPage.aspx?nodeID=139000364&languageID=1&markID=1&modelID=139000000&valID=139000001&prodID=99&modelName=Fiat+-+319+-+Nuova+Panda&langDesc=Italiano&sectionName=Prove&validityName=0.9+Twinair): pin audio e CAN verso la radio
- [eLearn Panda 319 — sezione Diagnosi](https://lab-aftersales.fiat.com/elearn_testreda/frmMainPage.aspx?nodeID=139001874&languageID=1&markID=1&modelID=139000000&valID=139000001&prodID=99&modelName=Fiat+-+319+-+Nuova+Panda&langDesc=Italiano&sectionName=Diagnosi&validityName=0.9+Twinair)
- [eServiceInfo — Panda (new) schema elettrico, comandi/controllo/diagnosi](<https://www.eserviceinfo.com/downloadsm/43399/FIAT_Panda%20(new).html>): possibili comandi al volante

In eLearn cercare "comandi al volante" o "spirale contatti" negli schemi elettrici. Uno screenshot dello schema E3570 basta per identificare i pin.

## Prossimi passi

Il primo passo è leggere la configurazione del body computer: decide se serve riprogrammare il PROXI.

1. Leggere con MultiECUScan la configurazione del body computer: Blue&Me presente o no.
2. Se assente, attivarlo e rifare l'allineamento PROXI.
3. Verificare il tipo di bus (B-CAN low-speed o CAN-IHS) e scegliere il transceiver (TJA1055 o altro).
4. Fare un candump con la radio originale in riproduzione e confermare gli ID di Montefoschi sulla Panda.
5. Aprire su eLearn lo schema E3570 e individuare i pin audio Blue&Me sul connettore della radio.
6. Decidere tra AUX e ingresso Blue\&Me; se AUX, provare se il testo compare sul quadro.
7. Aprire l'articolo di Montefoschi con la mappa dei caratteri del testo.
8. Portare la logica da Python a ESP32 (TWAI + A2DP/AVRCP): keep-alive 0x0E09, PROXI, sorgente 0x06314021, testo 0x0A394021, tasti 0x06354000.
9. Comandi al volante: trovare il pinout su eLearn o prendere un cablaggio allo sfascio, poi abilitarli con MultiECUScan.

### Punti aperti

- [ ] Il Blue&Me è nel PROXI della Panda?
- [ ] B-CAN low-speed o CAN-IHS, e a che velocità?
- [ ] L'ID testo 0x0A394021 vale anche sulla Panda?
- [ ] La radio mostra il testo quando è su AUX?
- [ ] I fili dell'ingresso Blue&Me ci sono nel connettore della radio?
