# ARCADIA Band

## A cosa serve

La grande superficie di controllo della band di **ARCADIA 32**: più schede ESP32 che suonano lo stesso brano dello Studio (la regia, sulla LilyGO VGA32). Il P4 entra nella sessione come una scheda che comanda e mostra: vede cosa suona la regia e la comanda col tocco, come una Session view.

Il P4 non ha ESP-NOW: parla **UDP sulla porta 8770** della rete di casa. Fra la rete di casa e le schede serve il **ponte ESP-NOW ↔ UDP** di ARCADIA 32.

## Lo schermo

- **In alto, il trasporto**: **–** e **+** cambiano il tempo di 5 BPM (tenendo premuto ripetono); i quattro quadratini sono i battiti della battuta, presi dall'orologio della band; **▶** suona, **■** ferma; poi scena, riga e pattern della regia, la CPU della regia, e **Band**.
- **Le tracce**: una colonna per traccia, con il colore in cima e il livello. **Tocca la colonna** per mutare o riattivare la traccia: il pulsante in fondo è giallo quando la traccia suona, grigio quando è muta. Il pallino in alto a destra vuol dire che quella traccia la suona un'altra scheda.
- **Le scene**, a destra: tocca una riga per lanciarla. Il triangolo diventa arancione mentre aspetta la battuta, verde quando suona. Le frecce **↑ ↓** cambiano pagina (8 scene per pagina); la pagina segue da sola il brano.
- **Magia**, il pad XY: trascina il dito. A sinistra e a destra il **filtro**, in alto più **eco**. Lasciando il dito l'effetto si spegne; con **Tieni** resta acceso dove l'hai lasciato.

## La pagina Band

Tocca **Band** in alto a destra.

- A sinistra le **schede in sessione**: il pallino verde vuol dire agganciata all'orologio; le etichette dicono chi dà l'**orologio** e chi è l'**uscita** audio.
- A destra la **nomina**, che vale per tutta la band: chi dà l'orologio (**Automatico** = la scheda più anziana), quale scheda è l'uscita audio, e come suona la band (**ogni scheda le sue tracce** oppure **una sola uscita suona tutto**, che vuole un'uscita scelta).
- **Gruppo**: più band nella stessa rete senza disturbarsi. Tutte le schede di una band usano lo stesso gruppo (di solito 0).
- In fondo i contatori dei pacchetti: se **rx** non sale, al P4 non arriva niente (Wi-Fi, ponte, gruppo).

## Tastiera

- **Spazio**: suona / ferma. **+** e **–**: tempo. **1** … **0**: muto delle tracce da 1 a 10.
- **B**: pagina Band. **Pag↑ Pag↓**: pagina delle scene.
- **Frecce** e **Tab** spostano la selezione, **Invio** la attiva, **Esc** torna indietro. Sul pad acceso le frecce muovono il punto.

## Se qualcosa non va

- **Rete assente**: il P4 non è sul Wi-Fi.
- **In attesa della regia**: nessuno Studio manda il suo stato. Controlla che lo Studio sia in *Band in rete*, che il ponte sia acceso e che il gruppo sia lo stesso.
- **La regia tace**: lo Studio non si sente da 3 secondi; l'app mostra l'ultimo stato ricevuto.
