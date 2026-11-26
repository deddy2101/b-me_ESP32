# Comandi al volante: cablaggio devioluci → body computer

Ricerca del 2026-11-26. I pinout della **Panda 319** vengono dall'eLearn Fiat recuperato dalla
Wayback Machine (copia locale non versionata in `riferimenti/elearn-319/`, nodi 139001871 e
139001858). L'eLearn non riporta i colori dei fili.

## Panda 319: pinout dall'eLearn

**I comandi al volante non passano dal connettore del devioguida.** Il modulo devioguida ha due
connettori: A, quello del devioguida (12 vie, nero: luci, tergi, TRIP), e B, quello del **cavo
spiralato** (12 vie, nero). I tasti del volante sono sul connettore B.

Connettore del cavo spiralato (12 vie, nero), lato cablaggio:

| pin | funzione | va al body computer |
|---|---|---|
| 3 | comandi al volante (vol−, vol+, mute, voice) | **M001D pin 50**: comandi radio lato sinistro (VOL+, VOL−, MUTE/ESC, PHONE ON/OFF) |
| 4 | comandi al volante (scan−, scan+, source, tel) | **M001D pin 52**: comandi radio lato destro (SCAN+, SCAN−, SOURCE/OK, VOICE, MENU) |
| 5 | alimentazione illuminazione comandi al volante | **M001E pin 17**: INT (F49), illuminazione gruppo comandi sul volante / presa USB/AUX |
| 6 | massa comandi al volante / illuminazione | **M001D pin 35**: riferimento di massa per gruppo comandi su volante |
| 7, 8 | avvisatore acustico (massa, comando) | già cablati |
| 9, 10 | airbag lato guida | **non toccare** |
| 1, 2, 11, 12 | non collegati | |

M001D è il connettore **marrone a 60 pin** del body (cablaggio plancia), M001E quello **verde a 20
pin**. Le due tabelle dell'eLearn non dicono la stessa cosa su «voice» e «tel», ma vol± e scan±
lasciano pochi dubbi: pin 3 → 50 e pin 4 → 52. Verificarlo col tester: premendo i tasti di un gruppo
cambia la resistenza tra quella linea e il pin 6.

Connettore del devioguida (12 vie, nero), per completezza: 1 direzione, 2 abbaglianti/lampo,
3 posizione/DRL/anabbaglianti, 4 tergilunotto, 5 pompa lavacristallo/lavalunotto,
7 leva tergicristallo (analogico), 9 pulsante TRIP, 10 massa devioguida, 6/8/11/12 non collegati.
Lato body vanno su M001D: 34 massa devioguida, 36 abbaglianti, 38 selettore luci/DRL, 51
direzione, 54 tergicristallo, 55 lavacristallo, 59 tergilunotto.

Quindi, sulla Panda nata senza comandi, mancano **4 fili**: spiralato 3, 4, 5, 6 → M001D 50, 52,
35 e M001E 17. Per il quarto basta anche lasciare la retroilluminazione spenta.

## Situazione sulla Panda

- Volante con i tasti già montato, devioluci nuovo con lo spiralato per i comandi.
- **Mancano i fili tra il connettore del devioluci e il body computer**: il cablaggio di una Panda
  nata senza comandi al volante non li ha.
- Stesso caso documentato sulla Ypsilon 846, che è sulla stessa piattaforma: volante a 8 tasti,
  spiralato giusto, comandi attivati nel body, ma non funzionano perché mancano i fili dal connettore
  dello spiralato al body. Lì citano lo schema d'officina **H016**, senza risposta.
- Ricambio di riferimento (dal handoff): comandi al volante Panda originali, codice 735540436.

## Come funziona

- I tasti sono **due catene di resistenze** (gruppo sinistro e gruppo destro) più un **comune di
  riferimento**: **3 fili** dal volante, attraverso lo spiralato e il connettore del devioluci,
  fino al **body computer**. Un quarto filo, quando c'è, è la retroilluminazione dei tasti.
- Il body legge i tasti come tensione: circa 1 V a riposo, che scende a valori diversi per ogni
  tasto (esempio Stilo/Bravo: volume+ 0,8 V, volume− 0,6 V, mute 0,4 V). Poi li manda sul B-CAN.
- Sulla Panda 312/319 i tasti dietro la radio si leggono **dal CAN**: le interfacce per autoradio
  aftermarket (Connects2 CTSFA023.2) sono interfacce CAN. Sul bus sono il topic `0x0635` dal body,
  `0x06354000` in `firmware/src/bme_ids.h`, da confermare con lo sniff.

## Esempio Fiat: Stilo/Bravo (schema eLearn)

**Non è la Panda: i pin del body sono diversi** (sulla Panda vedi sopra). Serve per capire la struttura, e perché spesso
Fiat mantiene gli stessi colori tra modelli diversi.

| Gruppo comandi al volante (D047) | Funzione | Colore Fiat | Body computer (M001) |
|---|---|---|---|
| pin 2 | comune (negativo) | NZ nero-viola | connettore I, pin 8 |
| pin 3 | tasti di sinistra | BM bianco-marrone | connettore H, pin 15 |
| pin 4 | tasti di destra | LM blu-marrone | connettore H, pin 27 |

Codici colore Fiat: B bianco, L blu, M marrone, N nero, Z viola.

## Attivazione nel body computer (MultiECUScan)

Procedura da una guida per la Giulietta, che usa lo stesso sistema PROXI. I nomi delle voci sulla
Panda vanno verificati.

1. **Salvare prima la configurazione originale** del body.
2. CAN Setup → **PROXI Alignment Procedure** → Connetti.
3. Scheda **Adeguamento**.
4. Attivare **«Comandi al volante type A, 6 buttons, no CTM»** (o la variante giusta per il numero
   di tasti). Se la leva lo prevede, anche **«Leva cruise control»**.
5. **Procedura di allineamento PROXI.**
6. Spegnere il quadro, staccare l'interfaccia, aspettare 2 minuti, riaccendere e provare.

I connettori del body hanno terminali di tipi diversi: usare **terminali originali** (anche presi
da un cablaggio di demolizione), altrimenti il contatto è inaffidabile.

## Verifica col tester

1. **Devioluci nuovo, smontato:** col tester in ohm trovare il comune e le due linee dei tasti. Tra
   il comune e una linea la resistenza **cambia premendo i tasti** di un gruppo, tra il comune e
   l'altra linea con quelli dell'altro gruppo.
2. **Lato auto:** sul connettore dello spiralato i posti 3–6 sono probabilmente vuoti, e lo sono
   anche M001D 50/52/35 sul body. Un cablaggio di una Panda 319 con i comandi, preso dallo
   sfasciacarrozze, dà terminali originali e i colori; Fiat usa spesso NZ / BM / LM.
3. **Prima di lavorare sul piantone:** staccare il negativo della batteria e aspettare 10 minuti.
   Nel connettore sotto il volante ci sono anche i contatti dell'airbag.

## Alternativa: tasti letti dall'ESP32

I 3 fili possono arrivare anche all'ESP32, che legge le due catene con l'ADC e comanda il telefono
(brano avanti/indietro, play, risposta) senza pin del body né MultiECUScan. Limite: volume e
sorgente della radio non funzionano, perché quelli la radio li prende dal body via CAN.

## Fonti

- [Come utilizzare i comandi al volante senza interfaccia (Stilo&Bravo Club, PDF con lo schema eLearn)](https://www.fiat-lancia.org.rs/Korisno/multimedia/Comandi-al-volante.pdf)
- [Guida: installazione comandi al volante e cruise, Giulietta (ClubAlfa)](https://forum.clubalfa.it/threads/guida-installazione-comandi-al-volante.82696/)
- [Montaggio comandi al volante Ypsilon 2011 (Viva Lancia)](https://forum.viva-lancia.com/viewtopic.php?t=1402314)
- [Connects2 CTSFA023.2, Fiat Panda 312/319 (manuale)](https://bilradiospes.no/media/multicase/documents/connects2/ctsfa023.2%20manual.pdf)
- [Comandi al volante su aftermarket senza centralina (Cinquecentisti)](https://www.cinquecentisti.com/forum/showthread.php?t=67583)
- [Grande Punto, steering wheel controls (forum Multiecuscan)](http://forum.multiecuscan.net/viewtopic.php?t=3482)
- [Wiring up steering wheel controls with aftermarket headunit (FiatForum)](https://www.fiatforum.com/threads/wiring-up-steering-wheel-controls-with-aftermarket-headunit.348579/)
- [Schema connessioni autoradio Delphi Panda III (Car Audio Forum)](https://www.caraudioforum.it/forum/viewtopic.php?t=14837)
- eLearn Fiat 319 dalla Wayback Machine: nodo 139001871 (segnalazioni avviso e manovra, devioguida e
  spiralato), 139001858 (body computer, pinout M001A–F), 139001877 (Blue&Me), 139001876 (autoradio)
- [eLearn Fiat 319, schema elettrico](https://lab-aftersales.fiat.com/elearn_testreda/frmMainPage.aspx?nodeID=139000364&languageID=1&markID=1&modelID=139000000&valID=139000001&prodID=99&modelName=Fiat+-+319+-+Nuova+Panda&langDesc=Italiano&sectionName=Prove&validityName=0.9+Twinair)
