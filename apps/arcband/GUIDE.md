# ARCADIA Band

## A cosa serve

La grande superficie di controllo della band di **ARCADIA 32**: più schede ESP32 che suonano lo stesso brano dello Studio (la regia, sulla LilyGO VGA32). Il P4 entra nella sessione come una scheda che comanda e mostra, con le viste della Session e del Mixer di Ableton Live.

Il P4 non ha ESP-NOW: parla **UDP sulla porta 8770** della rete di casa. Fra la rete di casa e le schede serve il **ponte ESP-NOW ↔ UDP** di ARCADIA 32.

## In alto, il trasporto

- **–  BPM  +** cambia il tempo di 5 BPM (tenendo premuto ripete).
- I quattro quadratini sono i battiti della battuta, presi dall'orologio della band.
- **▶** suona, **■** ferma.
- **Scena, Riga, Pattern**: dove si trova lo Studio. **CPU**: quanto lavora lo Studio.
- **Schede**: quante schede ci sono nella band (P4 compreso). Il pallino è verde quando il P4 è agganciato all'orologio. Un tocco apre la vista Rete.

In basso scegli la vista: **SESSION**, **MIXER**, **DEVICE**, **MAGIA**, **RETE**. A destra compare l'ultima cosa fatta, oppure lo stato della band.

## SESSION

- Una colonna per traccia, una riga per scena. **Tocca una clip** per farla partire su quella traccia: il triangolo diventa verde quando suona, la barra in fondo dice dove si trova nel pattern.
- Le clip compaiono quando la scena è suonata almeno una volta: il P4 non riceve il brano intero, impara quale pattern ha ogni scena. Una casella vuota vuol dire "non ancora conosciuta".
- Sotto le clip, il **quadratino** ferma la traccia; **Ferma clip** le ferma tutte.
- I pulsanti **gialli numerati** sono gli attivatori: giallo la traccia suona, grigio è muta.
- A destra le **scene**: un tocco lancia tutta la riga (triangolo arancione mentre aspetta la battuta). **↑ ↓** cambiano pagina; la pagina segue il brano da sola.
- Il pallino nella testata della traccia vuol dire che quella traccia la suona un'altra scheda.

## MIXER

- Per ogni traccia il **fader** del volume (trascinalo su e giù: si muove dal punto in cui è, non salta sotto il dito), il valore in **dB**, il **misuratore** e l'attivatore.
- **Master** a destra: il volume generale. Il suo misuratore mostra il picco delle tracce (lo Studio non manda il livello del mix).

## DEVICE

Come la catena di device di Live: un pannello per ogni scheda della band, con i comandi che quella scheda pubblica (lo Studio: volume, tempo, swing, filtro, eco, pad, suona, metronomo; il Cardputer: volume, muto, vocoder...). Le **manopole** girano trascinando il dito su e giù, gli **interruttori** si accendono e spengono con un tocco, le **scelte** passano alla voce dopo. Il valore arriva subito alla scheda, che lo rimanda indietro: tutte le interfacce della band vedono lo stesso.

Le schede mandano i loro comandi qualche secondo dopo essere entrate nella band.

## MAGIA

Il pad XY: trascina il dito. A sinistra e a destra il **filtro**, in alto più **eco**. Lasciando il dito l'effetto si spegne; con **Tieni** resta acceso dove l'hai lasciato.

## RETE

- A sinistra le **schede in sessione**: il pallino verde vuol dire agganciata all'orologio; le etichette dicono chi dà l'**orologio** e chi è l'**uscita** audio.
- A destra la **nomina**, che vale per tutta la band: chi dà l'orologio (**Automatico** = la scheda più anziana), quale scheda è l'uscita audio e come suona la band.
- **Gruppo**: più band nella stessa rete senza disturbarsi. Tutte le schede di una band usano lo stesso gruppo (di solito 0).
- In basso i contatori dei pacchetti: se **rx** non sale, al P4 non arriva niente (Wi-Fi, ponte, gruppo).

## Lingua

Italiano o inglese, come la lingua di NucleoOS (Impostazioni).

## Tastiera

- **Spazio**: suona / ferma. **+** e **–**: tempo. **1** … **0**: muto delle tracce da 1 a 10.
- **S** Session, **M** Mixer, **D** Device, **G** Magia, **R** Rete. **Pag↑ Pag↓**: pagina delle scene.
- **Frecce** e **Tab** spostano la selezione, **Invio** la attiva, **Esc** torna alla Session (e poi esce). Su un fader le frecce su e giù cambiano il volume; sul pad acceso muovono il punto.

## Se qualcosa non va

- **Rete assente**: il P4 non è sul Wi-Fi.
- **In attesa della regia**: nessuno Studio manda il suo stato. Controlla che lo Studio sia in *Band in rete*, che il ponte sia acceso e che il gruppo sia lo stesso.
- **La regia tace**: lo Studio non si sente da 3 secondi; l'app mostra l'ultimo stato ricevuto.
