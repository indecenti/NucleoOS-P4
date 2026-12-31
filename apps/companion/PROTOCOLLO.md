# Protocollo: Satellite API di Bitfocus Companion

Fonte unica: la documentazione pubblica <https://companion.free/for-developers/Satellite-API>, letta il 30 dicembre 2026.
Non è stato aperto, copiato o tradotto codice di Companion, di Companion Satellite, di Touchy-pad o di OpenDeck.

- **Versione documentata**: API 1.18 (Companion 5.2). Ogni Companion accetta anche le versioni precedenti.
- **Trasporto**: WebSocket in chiaro, porta **16623**, disponibile da Companion **3.5** (API 1.7). La porta TCP 16622 non è
  raggiungibile da un'app: l'SDK di NucleoOS offre WebSocket, HTTP, UDP e MQTT, non il TCP semplice. Chi scrive `:16622` viene
  portato sulla 16623.

## Che cosa si usa

| Messaggio | Uso | Da API |
|---|---|---|
| `BEGIN`, `CAPS` | versione e formati delle immagini | 1.0 / 1.10 |
| `CLIENT-INFO` | nome del pannello | 1.18 |
| `ADD-DEVICE` | griglia, `BITMAPS` (lato in pixel), `COLORS=hex`, `TEXT`, `TEXT_STYLE`, `BRIGHTNESS`, `PINCODE_LOCK=FULL`, `SERIAL`, `CAN_CHANGE_PAGE`, `BITMAP_FORMAT=png` | ognuno solo se la versione lo prevede |
| `KEY-STATE`, `KEYS-CLEAR` | immagine, colore, testo, premuto, posizione | 1.0 |
| `KEY-PRESS` | pressione e rilascio | 1.0 |
| `CHANGE-PAGE` | frecce della barra, PagSu/PagGiù | 1.10 |
| `LOCKED-STATE`, `PINCODE-KEY` | blocco con PIN | 1.8 |
| `BRIGHTNESS` | luminosità dello schermo (mai sotto il 10 %) | 1.0 |
| `PING`, `PONG` | ogni 2 s; 7 s di silenzio = collegamento caduto | 1.0 |
| `QUIT` | uscita | 1.0 |
| mDNS `_comp-sat-ws._tcp` | ricerca nella rete | – |

Le immagini si chiedono in **PNG** da API 1.12, alla misura esatta del tasto. Prima esiste solo l'RGB grezzo: si chiedono al
massimo 96 × 96 pixel (37 KB a tasto) e l'app le ingrandisce.

## Che cosa non si usa, e perché

- **Cifratura (Noise, API 1.18)**: non c'è. Se Companion accetta solo collegamenti cifrati, la barra lo dice.
- WebP, cache delle immagini, abbonamenti, variabili, manopole, LED: non servono a una griglia di tasti.

## Punti che la documentazione non chiarisce

| Dubbio | Scelta |
|---|---|
| L'ordine dei pixel RGB | per righe, dall'alto a sinistra; il lato si ricava dal numero di byte |
| Se nei messaggi WebSocket c'è l'a capo in fondo | funziona con e senza, anche con righe spezzate su più messaggi |
| Come si scrivono le virgolette dentro un valore | nessuna sequenza speciale: il valore finisce alla prima `"` |
| Il percorso dell'URL WebSocket | `/` |

Questi punti vanno confermati con un Companion vero.

## Limiti sui dati in arrivo

Riga 100 KB (oltre si butta fino all'a capo) · 50 tasti · base64 di un'immagine fino a 64 KB, meno con griglie fitte · PNG fino a
256 × 256, 8 bit, non interlacciato, con lunghezza e Adler-32 verificati · testo 95 byte · messaggi per altri `DEVICEID` ignorati.
Un'immagine non valida non rompe niente: al suo posto si vedono testo e colore del tasto.

Dal sistema (`nv_wasm_net.cpp`): un messaggio WebSocket oltre 64 KB o che non sta nella coda di 128 KB va perso senza avviso.

## Che cosa manca al sistema, e il ripiego

| Manca | Effetto | Ripiego |
|---|---|---|
| Un'app non può tenere acceso lo schermo | il pannello fisso si spegne con il tempo delle impostazioni | l'utente mette lo spegnimento su *mai* (scritto nella guida) |
| TCP semplice nell'SDK | niente porta 16622, niente Companion prima della 3.5 | WebSocket 16623 |
| Tastiera di sistema nelle app che disegnano da sole | – | piccola tastiera nell'app, solo i segni di un indirizzo |
| Un solo rettangolo da rinfrescare per fotogramma | due tasti lontani rinfrescano anche ciò che sta in mezzo | si ridisegnano solo i tasti cambiati |
| Superficie USB (HID) | – | solo Wi-Fi |

## Prove sul PC

    wsl python3 apps/companion/test/prova.py [--foto cartella] [--solo nome,nome]

Compila l'app vera con un finto sistema (`test/host.c`, WebSocket vero, stessi limiti di coda) e un finto Companion
(`test/companion_finto.py`), con i controlli di memoria di gcc. Il finto Companion serve anche da solo, per provare la scheda senza
Companion: `python3 apps/companion/test/companion_finto.py --ascolta 0.0.0.0 --porta 16623`.
Il finto Companion segue la nostra lettura della documentazione: non sostituisce la prova con quello vero.

## Pubblicazione

In `server/appstore/catalog.json` l'app ha `"hidden": true`: nessuna esportazione la mette nello Store pubblico. Il campo si toglie dopo
la prova sulla scheda.

## Da provare sulla scheda

1. Companion vero (5.x e, se possibile, 3.5 / 4.x): comparsa tra le superfici, immagini con i colori e il verso giusti, testo, tasto
   premuto, cambio pagina, blocco con PIN, luminosità.
2. Ricerca nella rete (mDNS) e indirizzo scritto a mano; nome `.local`.
3. Tempo fra tocco e azione, fluidità con tutta la pagina che cambia, con `app.aot` e senza.
4. Più dita insieme e pressione lunga; dito che scivola fuori dal tasto.
5. Companion chiuso e riaperto, Wi-Fi spento e riacceso, computer sospeso: stato nella barra e ritorno da solo.
6. Tastiera e mouse USB: frecce, Invio tenuto, Tab, PagSu/PagGiù, Esc, scrittura dell'indirizzo.
7. Gesto indietro dal bordo: una volta avvisa, due esce; al ritorno la luminosità è quella dell'utente.
8. Schermo su *mai* per qualche ora: memoria stabile, nessun riavvio.
9. Griglia 10 × 5 con immagini: memoria sufficiente all'avvio, anche dopo aver usato altre app.
10. Uscire dall'app tenendo un tasto premuto: in Companion il tasto deve risultare rilasciato.
11. Revisione 3.2 della scheda JC1060P470C, quella di chi ha chiesto l'app.
