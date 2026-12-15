# ARCADIA Band sul P4: il motore audio (progetto, dicembre 2026)

Cosa deve fare il P4 nella band oltre a essere lo schermo di controllo: suonare le tracce pesanti (calcolo, 32 MB di
PSRAM) e mandarle al master come flusso 'AU' (`arc_band/flusso.h`), perche' il P4 non ha jack. Riferimenti letti (solo
lettura, arcadia32 `75f618e`): `arc_band/BAND.md`, `arc_band/flusso.h`, `arc_suono/STRUMENTI.md`, `arc_suono/BATTERIA.md`.

## 1. Misure sul P4 (15 dicembre, firmware 1.2.198, interprete WAMR "fast interp")

Banco `arcbench` (eseguito una volta e cancellato): una voce semplice = oscillatore a tabella interpolato + filtro SVF di
Chamberlin + inviluppo, blocchi da 400 campioni a 32 kHz (12,5 ms di suono, il pacchetto 'AU').

| Voce | Interprete WASM | Per campione | Nativo stimato |
|---|---|---|---|
| float | 1,49 ms per blocco | 3,7 us, ~1500 cicli a 400 MHz | ~25-30 cicli |
| interi Q16 | 1,25 ms per blocco | 3,1 us, ~1250 cicli | ~20 cicli |

- L'interprete e' circa **50 volte piu' lento del nativo**: 8 voci banali riempiono un core intero.
- Le voci di `arc_suono` costano 95-420 cicli nativi (PCM ~95, FM4 ~170, supersaw ~420, organo ~390): nell'interprete
  sarebbero 5.000-20.000 cicli per campione, cioe' **da mezza a due voci per core**. Il motore pesante nell'interprete
  non e' praticabile.
- **AOT** (WAMR `wamrc`, codice RISC-V nativo, gia' supportato da NucleoOS: `app.aot` accanto ad `app.wasm`, firmato dal
  negozio, con ripiego automatico su `app.wasm`): la letteratura dice ~50% del nativo su RISC-V embedded (CoreMark).
  Stima: 200-850 cicli per voce, cioe' **12-50 voci** all'80% di un core (10.000 cicli per campione). Va misurato.

### Il motore VERO sulla P4 (15 dicembre, `test/banco_motore.cpp`, app temporanea poi cancellata)

Per ogni chip 1 e 8 tracce a note fitte, blocchi da 400 campioni (12,5 ms di suono): costo di una traccia in piu' e costo
fisso della catena master (eco, riverbero, limitatore). Tracce all'80% di un core = (10 000 us - fisso) / traccia; il
motore ne ha al massimo 16.

| Chip | AOT us/blocco a traccia | Tracce all'80% |
|---|---|---|
| GB quadra/onda, NES quadra/triangolo, PSG rumore, POKEY | 198-210 | 16 (37-38) |
| AY, SID, NES rumore, corda, TIA, macro | 224-326 | 16 (23-34) |
| fiato, fase | 444-479 | 15-17 |
| FM4, wavetable, GB rumore | 548-588 | 13-14 |
| analogico, FM6 | 696-750 | 10 |
| organo, voce, modale, PSG quadra | 822-939 | 8-9 |
| supersaw | 1000 | 7 |
| batteria (modo rack) | 1213 | 6 |

- **Costo fisso** della catena master: 2,2 ms a blocco (18% di un core), qualunque sia il chip.
- **Interpretato** (`app.wasm` senza AOT): ~5,5 ms a blocco per traccia comprese le parti fisse; ~7 volte piu' lento
  dell'AOT. Non regge nemmeno la catena master in tempo reale: senza AOT il P4 NON deve annunciarsi come scheda che calcola
  (`am_misura` all'avvio).
- **Memoria**: 704 KB di memoria lineare per motore, brano ed eco (su 16 MB permessi; la PSRAM libera all'avvio era 6,5 MB
  con ARCADIA Band chiusa). `app.aot` del motore: 534 KB.
- L'AOT gira: "app.aot not signed, run natively (developer mode)" con l'interruttore `store_unsigned` acceso.
- **Wi-Fi mentre suona**: non ancora misurato (serve l'app vera che manda gli 'AU'). Durante le prove la P4 e' sparita
  dalla rete per ~20 s una volta (con le Impostazioni aperte, senza riavviarsi): stessi blocchi del Wi-Fi gia' visti.

## 2. La scelta: compilare `arc_suono` cosi' com'e' (C++ in WASI, poi AOT)

| Strada | Pro | Contro |
|---|---|---|
| **A. `arc_suono` + `arc_band` + `arc_rete` C++ compilati in WASI, poi AOT** (scelta) | suono identico alle altre schede (stesso codice), lettore replicato identico, blocchi affidabili per ricevere il brano gia' fatti, `flusso.h` pronto | serve wasi-sdk 34 (sysroot + builtins) e un `wamrc` compatibile; l'AOT va firmato dal negozio |
| B. Motore riscritto in C freestanding nell'app di oggi | nessuno strumento nuovo | suono diverso, ore di riscrittura, e nell'interprete non regge comunque il carico |
| C. Componente nativo nel firmware NucleoOS | velocita' piena, secondo core | cambia il firmware (flash: decisione dell'utente), lega NucleoOS ad ARCADIA |

Perche' A:
- Il bilanciatore (`Band::bilancia`) sposta le tracce fra schede: se il P4 le suonasse con un motore diverso, una traccia
  cambierebbe timbro spostandosi. Con lo stesso codice no.
- Il P4 per suonare deve **ricevere il brano** (EV_IMPRONTA / EV_RICHIESTA e i blocchi affidabili di `arc_rete`) e tenere un
  **lettore replicato** (EV_PARTENZA, EV_COMANDO, EV_CELLE, EV_PARTI). La mia porta in C (`rete.c`) non riceve blocchi:
  rifarla sarebbe un secondo protocollo da tenere allineato. `arc_rete.cpp` e' gia' portabile (lo compila
  `test/genera_vettori.cpp` sul PC): basta un trasporto UDP sopra `nv_net_*`.
- `arc_suono` e' portabile: dipende solo da `math.h`/`string.h`/`stdio` (fopen per kit e `.str`), da `memGrande` (diventa
  `malloc`) e da blocchi `#if defined(ESP_PLATFORM)` che in WASI restano spenti; `suono_dac.cpp` non si compila.
- La UI di oggi (C freestanding, `rete.c`) resta: in WASI diventa un modulo C dello stesso programma.

## 3. Come gira (un solo programma WASM)

- **Ciclo**: ogni giro di interfaccia (~30 ms) calcola i blocchi da 400 campioni che mancano per stare avanti di
  `latenza = calibrata + ANTICIPO_US` (`Band::latenzaCalibrata` / `impostaAnticipo`; si salva solo la calibrata), li passa a
  `flusso::Mandante::blocco` (o `bloccoMono`) con l'ora di rete `oraRete(adesso + latenza)` e spedisce i pacchetti 'AU'
  (223 byte, mono 32 kHz IMA ADPCM, 80 al secondo, massimo 250 byte; formato invariato nel `flusso.h` riscritto).
- **Dove vanno gli 'AU'**: UDP **unicast** all'IP del nodo `CAP_PONTE` (quello da cui arrivano i suoi pacchetti sulla 8770),
  mai in broadcast. Il ponte (`rete_ponte.h`) li passa subito in unicast ESP-NOW al master, che decide la regia
  (`Band::masterUscita()`: nomina dell'utente, se no `RU_MASTER` in EV_QUADRO; non piu' "HIFI con l'id piu' basso").
- **Formato 'AU'** (dalla sessione principale, `flusso.h` e `rete_ponte.h`): un datagramma UDP di 20-250 byte verso la
  porta 8770 del ponte. Little endian, senza imbottitura: `'A' 'U'`, versione u8 = 1, canali u8 (1 mono, 2 stereo),
  mittente u32 (id di sessione), seq u16, ora i64 (us di RETE in cui il primo campione esce dall'altoparlante del
  master), n u16 (campioni per canale, pari, al massimo 400 mono / 216 stereo): testa di 20 byte. Poi per canale:
  predittore i16, indice u8 (0..88), n/2 byte IMA ADPCM (campione pari nel nibble basso). Il ponte scarta gli 'AU' che
  arrivano dal suo stesso IP; il master accetta fino a 4 sorgenti. Si usa `band::flusso::Mandante` cosi' com'e'
  (`spedisci` = sendto al ponte): conta i campioni da solo (`OraContata`), quindi il tremolio dell'orologio non fa clic.
- **Lettore replicato** (da `arc_band`, non da riscrivere): EV_PARTI elenca anche le schede perse da poco con 0 tracce;
  un'espansione che non si vede in EV_PARTI per 6 s lascia le sue tracce. Se il P4 ha il brano ed e' fermo mentre la regia
  suona, la regia manda una **partenza di rientro** (EV_PARTENZA con 5 byte dopo le clip: u32 `tickRiga`, u8 velocita'):
  la riga comincia al battito `battitoZero + tickRiga * 1e6 / 24` e il lettore parte con `tickTot = tickRiga`
  (`Motore::tickPartenza` / `velPartenza`).
- **Orologio** (fatto in `rete.c`): M_RISPOSTA ha in coda l'id u32 di chi ha chiesto; quelle per un'altra scheda si
  scartano (il ponte le fa sentire a tutti). Prova: `test/conformita.py`, controllo "risposte".
- **Memoria**: `ram_budget` fino a 16 MB (limite di NucleoOS): motore, code e un kit intero in memoria lineare (un kit di
  8-16 suoni a 16 bit occupa 2-6 MB). I kit `.kit` / `.wav` stanno nella cartella dati dell'app (permesso `fs`).
- **Annuncio**: `CAP_SUONA | CAP_CALCOLA | CAP_PSRAM` solo se il motore e' davvero veloce: all'avvio l'app misura per
  ~50 ms una voce di riferimento; se gira l'`app.wasm` interpretato (AOT rifiutato o non firmato) annuncia solo
  `CAP_COMANDA | CAP_SCHERMO`, come oggi. EV_CARICO di 24 byte con i costi misurati per traccia (`Motore::costoPct`) e
  il byte 23 = stato del lettore (0 fermo o fuori tempo, 1 allineato entro 80 ms alla regia); uscita `QU_NESSUNA`
  (nessun jack); risorse RS_MOTORE / RS_KIT in EV_RISORSE.
- **Uscita locale facoltativa**: se c'e' l'altoparlante, `nv_audio_open` (ABI 10) per ascoltare in cuffia le tracce del P4.
- **Rischio noto**: il Wi-Fi del P4 si ferma 2-3 s quando la SD scrive (misurato con gli screenshot). Con 150 ms di
  anticipo quei buchi diventano silenzi al master: durante il suono l'app non deve scrivere sulla SD, e il master
  maschera i pacchetti persi (lavoro gia' elencato in BAND.md).

## 4. Ricerca (fonti principali)

- WAMR: guida alle prestazioni e CoreMark/PolyBench (AOT vicino al nativo, interprete lento);
  articolo "Potential of WebAssembly for Embedded Systems" (arXiv 2405.09213): AOT ~50% del nativo su RISC-V embedded.
- Campionatori su ESP32-S3 (copych/ESP32_S3_Sampler, Samplotron): 15-32 voci, il limite e' la lettura da SD; col P4 i kit
  stanno interi in memoria, quindi il limite resta la CPU. Furto delle voci con dissolvenza breve, altrimenti clic.
- ESP32Synth (2026): 80 voci semplici su S3 in nativo, conferma che il nativo regge molto piu' di quanto serva.
- PIE / SIMD del P4: documentazione ufficiale incompleta, usabile solo da codice nativo (esp-dsp), non da WASM.
- Riferimenti di codice con licenza compatibile per un progetto non GPL: Mutable Instruments (MIT), DaisySP (MIT),
  Teensy Audio (MIT), Freeverb (pubblico dominio). Attenzione: `arc_suono` usa reSID (GPL-2): compilato nell'app ARCADIA
  Band rende l'app GPL; va bene se l'app e' pubblicata come GPL, altrimenti si esclude il SID esatto (`suono_sid`).

## 5. Stato (15 dicembre)

Decisioni dell'utente (dalla sessione principale): scaricare sysroot, builtins e wamrc; prova locale sulla P4 e negozio
dopo; app MIT, quindi **P4 senza le onde combinate del SID di reSID**.

- **Strumenti** in `C:\esp\wasi-sdk-34\` (il disco D: di `build_app.ps1` qui non c'e': passare `-WasiSysroot` e
  `-WasiBuiltins`): `wasi-sysroot-34.0` (con libc++ senza eccezioni in `lib/wasm32-wasip1/noeh`), `libclang_rt-34.0`,
  `wamrc\wamrc.exe` 2.4.6. Impronte SHA-256 uguali a quelle delle release; gli archivi restano in `dl-*`.
- **wamrc**: il 2.4.6 delle release fa il formato AOT 5, il firmware (WAMR `5ee03eaf`) accetta solo il 6
  (`aot_loader.c`, `version == AOT_CURRENT_VERSION`). Con l'ok dell'utente e' stato compilato in WSL dallo stesso WAMR del
  firmware (`/root/wamr-src`, LLVM 18 solo RISCV e X86, ~15 minuti): `/root/wamrc-build/wamrc`, dove lo cercano
  `build_app.ps1 -Aot` e `ports/build.sh`. Fa il formato 6 (verificato sull'intestazione: motore vero = 547 KB di app.aot).
- **SID senza reSID**: `-DSUONO_SENZA_RESID` (guardia aggiunta in `arc_suono/suono_voci.cpp`, scritta in
  `arc_suono/CREDITI.md`): le onde combinate (triangolo+sega, impulso+triangolo, ...) diventano l'AND delle uscite a 8
  bit, il modello logico del chip, codice nostro; tutto il resto del SID e' identico. Scelta: il P4 **annuncia comunque
  il SID** (le onde combinate sono rare nei brani e restano riconoscibili, solo piu' forti); se una traccia SID usa le
  combinate e suona diversa, il bilanciatore puo' lasciarla a una scheda GPL. Senza `suono_dac.cpp` (FabGL) nel motore
  della P4 non resta codice o dato GPL.
- **Build WASI riuscita senza toccare il codice**: i 14 sorgenti di `arc_suono` (meno `suono_dac.cpp`), `band.cpp` e
  `arc_rete.cpp` compilano con il clang 24 di emsdk, `--target=wasm32-wasip1 -O2 -std=gnu++17 -fno-exceptions
  -fno-rtti -DSUONO_SENZA_RESID`, libc++ `noeh`. Banco `test/banco_motore.cpp` (25 chip, note fitte): gira uguale nativo
  e in WASI sotto node (`node:wasi`), app di 179 KB.

## 6. Il modulo del motore (`motore/am.h`, `motore/am.cpp`) e la sua prova

- **Un secondo nodo** "P4 SUONO" (id suo, `CAP_SUONA | CAP_CALCOLA | CAP_PSRAM`) accanto al nodo dell'interfaccia (`rete.c`,
  "P4", `CAP_COMANDA | CAP_SCHERMO`): stessa presa UDP, ogni datagramma 'AR' va a tutti e due. Cosi' la UI di oggi resta
  com'e' e il nodo che suona e' il codice di ARCADIA 32 senza modifiche (`Sessione`, `Band` espansione, `Motore`,
  `flusso::Mandante`). API C: `am_avvia`, `am_ricevi`, `am_passo`, `am_info`, `am_ascolta`, `am_misura`, `am_lascia`.
- **Il ritmo lo da' l'orologio** (il P4 non ha un DAC che chiede campioni): il blocco k esce dal motore a t0 + k x 12,5 ms;
  a ogni giro del loop si fanno i blocchi maturati. Due dettagli trovati con la prova: il Motore legge `oraMicro` alla
  FINE del blocco (quindi l'ora del motore e' t_k + 12,5 ms), e la Band deve vedere come "adesso" l'ora del prossimo
  blocco, non l'ora vera (se no la partenza sbaglia di qualche ms e l'inseguitore ci mette secondi a recuperare).
- **Gli 'AU' vanno all'IP del nodo `CAP_PONTE`**; l'ora la si chiede al ponte (`chiediOraA`). `Band::masterUscita()` dice
  il master; `AmInfo` da' tracce, carico, blocchi in ritardo (meta' anticipo consumata), pacchetti, errore del lettore.
- **Prova sul PC** `test/prova_motore.cpp`: una regia VERA (Band regia, ponte e master col `flusso::Ricevente`) e il modulo
  su una rete simulata (2-15 ms, picchi di 80 ms, 3% persi, quarzi +50/-35 ppm); due giri, la regia da sola e con il P4.
  Il P4 riceve il brano, prende le 3 tracce date dalla regia, manda ~80 pacchetti al secondo, il master li usa (3% persi
  coperti). Livello del flusso = 0,99 della parte che manca alla regia. Note isolate: gli attacchi al master coincidono
  con quelli della regia sola entro 2,4 ms a regime (5,7 ms mentre l'inseguitore converge), inviluppi uguali a 0,986, su
  7 semi della rete. Il margine viene dall'orologio di rete: lettore e ora dei pacchetti seguono la stessa ora con costanti
  di tempo diverse (inseguitore ~2 s, `OraContata` del Mandante ~3 s). `DENSO=1`: brano a 7 tracce, inviluppi 0,85.
  Compilazione: vedi l'intestazione del file (g++ con `-DSUONO_SENZA_RESID`).

### Due trappole per chi genera audio senza un DAC che chiede campioni (valgono per ogni scheda)

1. **`Motore::oraMicro` e' l'ora della FINE del blocco.** `posBattiti()` la legge alla fine di `genera()` e la Band ci somma
   la latenza: se le si da' l'inizio del blocco, il lettore suona in ritardo di un blocco (12,5 ms coi blocchi da 400).
2. **`Band::adesso` deve dare l'ora del prossimo blocco del motore, non l'ora vera.** Alla partenza la Band calcola dove far
   cominciare il lettore "al prossimo blocco" con `adesso() + latenza`; se i blocchi si fanno a scatti (il loop del P4,
   ogni ~30 ms) il prossimo blocco e' indietro rispetto all'ora vera, la partenza sbaglia di quella distanza e
   l'inseguitore la recupera in secondi. Con le due correzioni: partenza a 35 us, attacchi entro 2,4 ms a regime.
3. (Corretto dalla sessione principale in ARCADIA 32) l'ora di un blocco nel flusso e' quella del PRIMO campione:
   `oraRete(adesso + latenza) - nb * 1e6 / fs` quando `adesso` e' preso subito dopo `genera()`.

**Interruttore sviluppatore `store_unsigned` sulla P4**: acceso il 15 dicembre (con l'ok dell'utente) per far girare
l'`app.aot` non firmato nelle prove; resta acceso per la prova a 4 schede. **Va spento prima di pubblicare sul negozio**
(Impostazioni > Sicurezza, ultima riga: "Consenti app dello store non firmate").

## 7. L'app vera (1.4) e le prove sulla P4

- **Build**: `python apps/arcband/costruisci.py` (main.c + rete.c in C con `-DARC_MOTORE`, `motore/am.cpp` e il codice di
  ARCADIA 32 in C++, reactor WASI che esporta `run`; poi `app.aot` col wamrc del firmware, formato 6 controllato). Il
  codice di ARCADIA 32 non e' copiato qui: lo prende dal checkout `ARCADIA32` (di serie `~/Documents/arcadia32`) e
  stampa il commit usato. ARCADIA 32 non dichiara una licenza; arc_band/arc_rete/arc_suono (senza reSID e FabGL) sono
  codice dello stesso autore (`LICENZE_PRODOTTO.md` di ARCADIA 32): l'app resta MIT, da confermare con l'utente prima del
  negozio. La build senza motore (`sdk/build_app.ps1`) resta e da' la superficie di controllo di prima; attenzione: scrive lo
  stesso `app.wasm` e cancella `app.aot`, quindi dopo va rifatto `costruisci.py`.
- **All'avvio** `am_misura` (una traccia FM): AOT 2,6-2,9 ms a blocco -> motore acceso; interpretato -> spento, e la
  pagina RETE lo dice ("SUONO spento: senza AOT il P4 e' troppo lento"). Sulla P4 il manifest serve con `ram_budget` 4 MB
  (il lanciatore legge i manifest all'avvio: dopo averlo cambiato la P4 va riavviata).
- **Registro** (`/api/logs`): "motore: ..." ogni 2 s e "motore CAMBIA: ..." appena cambiano tracce, regia o stato della
  Band; "rete: nessun pacchetto per N ms" quando il Wi-Fi tace oltre 3 s.
- **Prova sulla rete di casa** con una regia VERA sul PC (`test/regia_pc.py` + `regia_pc.cpp`: Band regia, ponte e master,
  gruppo 9, separata dalla band vera), 6 giri da 100-120 s. Correzioni nate dalle prove:
  1. i blocchi arretrati si recuperano invece di saltarli (saltarli faceva perdere tempo al lettore: errore 100-300 ms);
  2. niente 'AU' prima dell'ora di rete e del brano (prima: ore sbagliate di secondi);
  3. **i broadcast del P4 partono anche in unicast al ponte**: nel Wi-Fi il broadcast non ha conferma ne' ripetizioni, e
     mentre il P4 manda 80 'AU' al secondo i suoi EV_CARICO sparivano per 6 s di fila (la regia lo dava per perso ogni
     10-20 s). Dopo: una perdita in 2 minuti invece di otto;
  4. disegni dell'interfaccia al massimo 5 al secondo mentre il P4 suona tracce (10 mentre la band suona): un disegno
     della vista costa fino a ~70 ms;
  5. il motore lavora 20 ms avanti (scorta contro i disegni lunghi; di piu' la coda del master non lo regge).
- **Ultimo giro** (3 tracce synthwave al P4): lettore allineato alla regia entro ~0,2-2 ms, costo per traccia misurato e
  ricevuto dalla regia (6-9 mezzi %), carico del motore 65-68% di un core (35-43% senza tracce: catena master e
  lettore), il mescolatore del master ha usato 10 263 pezzi; **ma il 41-48% dei pacchetti arriva tardi** (margine medio
  da -116 a -52 ms) e alla regia arriva circa la meta' degli 'AU' fatti. In quei momenti la P4 non risponde nemmeno
  all'HTTP per 8 s: **un core solo non basta** per motore (3 tracce pesanti), interfaccia e rete insieme.

- **Su richiesta della sessione principale** (prima della prova a 4): (1) in EV_CARICO va il carico del core INTERO
  (frazione di tempo in cui il giro dell'app non dorme: motore, disegni, rete e i compiti dell'OS che tolgono il core;
  senza misura: motore + 30); (2) col ponte noto i pacchetti 'AR' vanno SOLO a lui in unicast (lui li passa in ESP-NOW a
  tutti), il broadcast resta finche' il ponte non c'e'. Prova col bilanciatore VERO (`regia_pc.py --auto`): con la band
  che suona e 0 tracce il P4 e' al 76-81% del core (motore 36%: catena master e lettore; il resto interfaccia e rete), con
  1 traccia all'85-89%; il bilanciatore gliene da' una e se la riprende (obiettivo 80%). Col core solo il P4 regge al
  piu' una traccia leggera.

- **Interfaccia piu' leggera col motore acceso**: 1 disegno al secondo se nessuno tocca da 20 s, 2 al secondo mentre il P4
  suona tracce (5 subito dopo un tocco), 10 mentre la band suona. Misure (regia del PC, nessuno tocca, 60 s a giro):
  0 tracce: motore 34%, giro medio 65% (60-79); 1 traccia: motore ~49-62%, giro ~84%; 2 tracce: motore ~68%, giro 87-95%;
  bilanciatore automatico: giro medio 79%, gli da' 1-2 tracce e se le riprende. In ogni giro con tracce la regia ha perso
  il P4 4-5 volte (6 s senza il suo carico) e il 48-54% dei pacchetti e' arrivato tardi.

## 8. Cosa manca

1. **Il motore su un altro core.** Il WAMR del firmware non ha i thread (`CONFIG_WAMR_ENABLE_LIB_PTHREAD` spento): o si
   accendono (wasi-threads, firmware nuovo: decisione dell'utente) e il motore va in un thread suo, o il P4 suona meno
   tracce (il bilanciatore della regia gia' vede carico e costi veri e gliene dara' meno).
2. Prova a 4 schede con la sessione principale (la P4 e' rimessa nel gruppo 0, app chiusa).
3. Prima del negozio: spegnere `store_unsigned`, confermare la licenza, aggiornare GUIDE.md/GUIDE.en.md (pagina CREA,
   riga SUONO della pagina RETE).

## 9. Piano: il motore in un thread suo, sul secondo core (da fare solo col si' dell'utente: firmware nuovo e flash)

Oggi l'app e' un solo thread WASM (`wasm_worker`, priorita' 2, senza core fisso, sotto i disegnatori di LVGL che hanno
priorita' 3): motore, interfaccia e rete si dividono quel tempo. Col motore in un thread suo, fissato al secondo core e a
priorita' piu' alta, i disegni (fino a ~65 ms) e la rete non lo fermano piu', e la regia puo' dare al P4 le tracce che
il secondo core regge (con 2-3 ms fissi e 0,2-1,2 ms a traccia per blocco da 12,5 ms: 6-16 tracce, vedi par. 1).

### La catena e' gia' provata sul PC (15 dicembre)

`clang --target=wasm32-wasip1-threads -pthread` con la sysroot di wasi-sdk 34 (c'e' anche libc++ senza eccezioni in
`lib/wasm32-wasip1-threads/noeh`) e `-Wl,--import-memory,--export-memory,--shared-memory,--max-memory=4194304`: un
reactor con un `pthread_create` che riempie una coda SPSC e un `nanosleep`. Il modulo importa `env.memory` (condivisa,
2..64 pagine) e `wasi.thread-spawn`; il wamrc del firmware (in WSL, `--enable-multi-thread`) ne fa l'AOT senza errori.
Da provare sulla scheda: che WAMR di NucleoOS crei da se' la memoria importata condivisa.

### Firmware NucleoOS (decisione dell'utente, poi build e flash della P4)

1. **WAMR con i thread WASI**: in `reference/.../build-scripts/esp-idf/wamr/CMakeLists.txt` (o nella patch
   `tools/patches/wamr-nucleov2.patch`) `WAMR_BUILD_LIB_WASI_THREADS=1` e `WAMR_BUILD_SHARED_MEMORY=1`
   (`CONFIG_WAMR_ENABLE_SHARED_MEMORY=y` in `sdkconfig.defaults`); `WAMR_BUILD_THREAD_MGR` c'e' gia' (serve anche per
   fermare un'app bloccata: col cluster si fermano tutti i suoi thread). **Non** `CONFIG_WAMR_ENABLE_LIB_PTHREAD`: e' il
   pthread "proprio" di WAMR (import `env.pthread_create`), incompatibile con la libc di wasi-sdk.
2. **Dove e come girano i thread delle app**: WAMR li crea con `pthread_create` dal thread dell'app
   (`espidf_thread.c`), che oggi prenderebbe i valori di serie (priorita' 5, pila nella RAM interna, nessun core). In
   `run_worker` (`nv_wasm.cpp`), prima di far partire l'app, `esp_pthread_set_cfg` per i figli: pila in PSRAM (come
   `worker_stack_to_psram`, 32 KB), priorita' 4 (sopra i disegnatori LVGL a 3 e sotto il task LVGL a 6 e il Wi-Fi),
   `pin_to_core = 1`. Facoltativo: un campo del manifest ("threads": 1) per darli solo a chi li chiede.
3. **Le nv_* restano del thread principale**: `req_of(env)` legge i dati del thread che chiama; il thread del motore non
   chiama nessuna nv_* (solo `clock_gettime` e `nanosleep` di WASI: `__wrap_nanosleep` dorme a pezzi di 1 tick = 1 ms;
   l'interruzione dell'app arriva col cluster di WAMR).
4. **Memoria condivisa = tutta subito**: WAMR non puo' spostare una memoria condivisa, quindi la alloca intera al
   via (il `ram_budget` del manifest, 4 MB, in PSRAM: oggi l'app ne usa ~1-1,5 MB e cresce a richiesta).

### L'app

- **Build** (`costruisci.py`): target `wasm32-wasip1-threads`, `-pthread -matomics -mbulk-memory`, la sysroot e le
  builtins `-threads`, link con memoria importata e condivisa (`--max-memory` = `ram_budget`). main.c e rete.c non cambiano.
- **am.cpp**: un thread `motore` (avviato in `am_avvia`, fermato in `am_lascia` con un flag e `pthread_join`):
  ```
  while (vivo) {
      ora = clock();
      if (!regia) { dormi 5 ms; continue; }                 // come oggi
      if (g_prossimo <= ora + AVANTI_US) {
          g_ora_motore = g_prossimo + BLOCCO_US;
          M.genera(buf, 400);
          if (si manda) F.bloccoMono(buf, 400, S.oraRete(g_prossimo + latenza), FS);   // spedisci -> coda AU
          g_prossimo += BLOCCO_US;
      } else dormi 1 ms;
  }
  ```
  e nel thread principale `am_passo` fa sessione e Band (come oggi), poi **svuota la coda AU** (32 posti da 224 byte,
  ~7 KB, un produttore e un consumatore con `std::atomic` testa/coda, come la coda dei comandi del Motore) con
  `nv_net_send` verso il ponte. Fra i thread passano solo: i comandi Band -> Motore (la coda dei comandi che il Motore ha
  gia' per il "task dell'audio", come sulle schede ESP32), `posBattiti()` letto dalla Band (come sulle schede),
  `S.oraRete()` (gia' protetta da seqlock in arc_rete per il task dell'audio), `g_prossimo` e `g_ora_motore`
  (`std::atomic<int64_t>`: con `-matomics` le letture a 64 bit sono intere).
- **Carico per la regia**: quello del core del motore (tempo in `genera` / tempo vero), non piu' il giro dell'app; il
  disegno meno frequente (par. 7) si puo' allentare.
- **Prove**: `prova_motore.cpp` con il thread vero (sul PC `std::thread`), le stesse soglie; poi `regia_pc.py` sulla P4
  con 0, 1, 2, 4 tracce e col bilanciatore.

### Costi stimati

- **Flash del firmware**: `lib-wasi-threads` e la memoria condivisa in WAMR, ~15-30 KB (da misurare col build).
- **RAM**: pila nativa del thread 32 KB in PSRAM; exec env ~4 KB; pila WASM del thread (wasi-libc, `pthread_attr`)
  64 KB dentro la memoria lineare; coda AU ~7 KB. La memoria condivisa occupa subito tutto il `ram_budget` (4 MB in
  PSRAM invece di ~1,5 MB a richiesta): con 19-24 MB di PSRAM libera sulla P4 e' sostenibile.
- **CPU**: le operazioni atomiche costano poco; il motore smette di dividere il core con disegni e rete.
- **Rischi**: memoria importata condivisa da verificare con l'AOT di NucleoOS; i disegnatori LVGL sul core 1 rallentano
  quando il motore lavora (l'interfaccia disegna di piu' sul core 0); un'app che non chiude il suo thread la ferma il
  cluster di WAMR.

## 10. Il firmware coi thread e l'app 1.5 (in corso, con il si' dell'utente)

- **Firmware** (ramo `claude/arcadia-band-0c1b36`, base 1.2.198, niente commit): `NV_WASM_ABI` 21; `sdkconfig.defaults`
  `CONFIG_WAMR_ENABLE_SHARED_MEMORY=y`; in WAMR (`tools/patches/wamr-nucleov2.patch`, rigenerata) la memoria condivisa
  accende anche `WAMR_BUILD_LIB_WASI_THREADS` e `espidf_thread.c` tiene la configurazione pthread di chi crea il thread
  (con `CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM=y` la rimetteva ai valori di serie, priorita' 5 e nessun core) spostando
  solo la pila in PSRAM; `run_worker` (`nv_wasm.cpp`) da' ai thread delle app core 1, priorita' 4, pila 32 KB in PSRAM.
  Build ESP-IDF v5.5.2 riuscito: `nucleos-anima.bin` 6 361 984 byte (partizione `system` 10 MB), `lib_wasi_threads` dentro.
- **App 1.5** (`"abi": 21`): `costruisci.py` di serie col motore nel suo thread (`-DAM_FILO`, wasm32-wasip1-threads,
  memoria importata condivisa fino al `ram_budget`; `--senza-filo` = il build di prima). Il thread del motore fa i blocchi
  (scorta 5 ms) e mette gli 'AU' in una coda SPSC di 32; il thread principale tiene sessione, Band, nv_* e svuota la coda.
  Prove sul PC: `prova_motore` col passo del motore guidato dalla prova (`-DAM_FILO -DAM_FILO_MANUALE`): 7 semi e brano
  denso verdi; prova.py con e senza motore e conformita' verdi.
- **Caricamento**: la P4 oggi non e' collegata al PC (COM3 = VGA32, COM4 = Cardputer, COM6 = StickS3). Serve il cavo sulla
  porta USB-C **FS** (USB-Serial/JTAG). Prima la copia intera della flash (16 MB) in
  `C:\Users\niki0\Documents\Nucleo-P4\backup-flash-p4\` (fuori da ogni repository), riletta e confrontata; poi solo la
  partizione `system` (0x120000) col firmware nuovo: NVS, recovery, `assets` (copia di sicurezza) restano.
- **Caricato il 15 dicembre** (P4 su COM5, ESP32-P4 rev 1.3, MAC 30:ed:a0:ea:c2:53): copia intera della flash letta due
  volte, SHA-256 uguali (963c2f69...cedfae), tabella delle partizioni e versioni (system 1.2.198, recovery 2.0.2)
  controllate, istruzioni in `backup-flash-p4\LEGGIMI.txt` (fuori dal repository). Scritta solo `system` (0x120000,
  6 361 984 byte, hash verificato). NucleoOS riparte (ABI 21, "WAMR runtime up"), nessun periodo di prova (la scrittura
  via USB non tocca otadata); app native (File) e WASM (zstd, Lua, MicroPython) vanno. ARCADIA Band 1.5: manifest e
  `app.wasm` caricati, **`app.aot` (1,1 MB) no**.
- **Wi-Fi della P4 vicino al PC**: -78/-85 dBm (prima -66), collegata al quarto tentativo, ping 1,2-2,4 s: l'HTTP non
  regge 1,1 MB (tre tentativi da 4 minuti falliti). Non c'e' un modo di scrivere file dalla seriale USB (la seriale porta
  solo il registro) ne' un upload a pezzi con ripresa (`/api/fs/write` scrive il file intero). Per la prova a 4 schede la
  P4 deve stare dove il segnale e' buono: 80 pacchetti al secondo non passano a -80 dBm.
- **Primo avvio di ARCADIA Band 1.5 sulla P4**: l'`app.aot` e' stato rifiutato ("resolve symbol __atomic_store_8
  failed"): due `std::atomic<int64_t>` del modulo diventavano, su RISC-V a 32 bit, chiamate a funzioni che il runtime non
  ha. Ora sono un seqlock a 32 bit (`Ora64` in `am.cpp`) e l'AOT non ha piu' chiamate `__atomic_*`. Il ripiego
  sull'`app.wasm` interpretato invece **si e' bloccato** (schermo nero, la richiesta di chiusura ripetuta ogni 8 s senza
  effetto, P4 riavviata via `/api/reboot`): da capire con l'app di prova `arcfilo` (un thread, una coda) interpretata e
  AOT, appena il Wi-Fi lo permette.
- **Il blocco della memoria condivisa**: sulla P4 `memory.grow` su una memoria condivisa resta bloccato nel runtime (app
  minima `arcfilo`: stampa "pagine 2" e si ferma, AOT e interpretata; la richiesta di chiusura non la ferma, serve
  riavviare). Su Linux lo stesso WAMR (iwasm compilato in WSL con thread WASI e memoria condivisa) cresce senza problemi:
  e' un difetto della piattaforma ESP-IDF / dell'integrazione NucleoOS, da cercare con diagnostica nel firmware (serve il
  cavo). **Aggiramento** nell'app: la memoria nasce intera (`--initial-memory` = `--max-memory` = `ram_budget`), la malloc
  di wasi-libc usa lo spazio iniziale e non la fa mai crescere (provato sulla P4, AOT e interpretata). Un'app coi thread
  che fa crescere la memoria blocca ancora il motore WASM di NucleoOS fino al riavvio.
- **Misure con la P4 vicino al router** (-68 dBm), regia del PC nel gruppo 9, nessuno tocca lo schermo, 60 s a giro:

  | Tracce al P4 | Core del motore | Core dell'app | Blocco piu' lento | AU tardi | Regia perde il P4 |
  |---|---|---|---|---|---|
  | 0 | 43% (40-47) | 45% (40-48) | 23 ms | - | 0 |
  | 2 (0x60) | 67% (63-73) | 55% (51-59) | 29 ms | 34% | 0 |
  | 4 (0x78) | 90% (83-95) | 59% (54-62) | 34 ms | 31% | 0 |
  | bilanciatore, 90 s | 73% (48-80), si ferma a 3 tracce (0x68) | 56% | 47 ms | 23% | 0 |

  Rispetto al core solo: niente perdite del P4 e l'HTTP risponde sempre. Restano gli AU tardi: li manda il thread
  principale (le nv_* le puo' chiamare solo lui), che si ferma sui disegni; e il blocco del motore arriva a 23-47 ms
  (il thread del motore, priorita' 4 sul core 1, viene interrotto da compiti di priorita' piu' alta, Wi-Fi/SDIO).
- **Prossimi passi possibili (firmware, col cavo)**: (1) i thread delle app ereditano i dati dell'app (`user_data`
  dell'exec env in `lib_wasi_threads_wrapper.c`), cosi' il thread del motore manda da se' gli 'AU' (nv_net va reso
  sicuro fra thread); (2) priorita' del thread del motore e core lontano da Wi-Fi/SDIO; (3) la causa del blocco di
  `memory.grow`.

## 11. Firmware 2 (pronto, da scrivere col cavo) e app 1.6 (sulla P4)

- **Perche' i blocchi lenti**: `taskLVGL` di NucleoOS e' fissato al **core 1** con priorita' 6 (`nv_hal.cpp`), `nv_touch`
  al core 1 con priorita' 7: il motore (core 1, priorita' 4) si fermava per un disegno intero (blocchi di 23-47 ms). I
  compiti SDIO di esp_hosted (priorita' 23) e lwIP non hanno core fisso: da loro non ci si allontana fissando un core.
- **Firmware 2** (build ESP-IDF v5.5.2, `nucleos-anima.bin` 6 361 984 byte): i thread delle app vanno sul **core 0, priorita'
  5** (`run_worker`); ereditano i dati dell'app (`thread_manager.c`: `new_exec_env->user_data = exec_env->user_data`,
  patch rigenerata), quindi possono chiamare le nv_* permesse all'app: il thread del motore manda da se' gli 'AU' con
  `nv_net_send` (una `sendto` sulla presa dell'app: lwIP la regge da due thread). La causa di `memory.grow` resta da
  cercare con diagnostica sulla scheda (rimandata: c'e' l'aggiramento).
- **App 1.6** (gia' sulla P4): il thread del motore prova DA SE' se le nv_* gli rispondono (`nv_net_ip() != 0`): col
  firmware 2 manda gli 'AU' direttamente, col firmware attuale li mette nella coda per il thread principale (come la 1.5).
  Nel registro: "motore: ... diretto 0/1". Campioni: `"fs"` nel manifest (l'app vede la sua cartella dati come "/"),
  libreria in `/sdcard/apps/arcband/data/campioni/` (274 file, 7,2 MB, CC0, con `CREDITI.txt`: copiati e controllati),
  `am_cartella_campioni("/campioni/")`; `ram_budget` 8 MB (memoria condivisa intera: i campioni del brano stanno li').
  Prova sul PC con la trap vera (`BRANO=.../trap_notte_di_vetro.ars CAMPIONI=.../campioni/ TRACCE=0x3ff`): il P4 carica
  per nome 6 strumenti a campioni e suona le 10 tracce, livello del flusso 8825 contro 8599 della parte mancante.
- Per la distribuzione dal negozio la libreria non puo' stare nella cartella dati dell'utente: da decidere (pacchetto di
  contenuti o download al primo avvio).
- **Firmware 2 scritto il 15 dicembre** (nuova copia intera prima: `backup-flash-p4\p4_30eda0eac253_firmware-thread1_2026-12-15.bin`,
  SHA-256 3e2ec138...598acb, letta due volte). NucleoOS riparte; l'app 1.6 dice "diretto 1" (il thread del motore manda gli
  'AU' da se').
- **Misure col firmware 2** (regia del PC, gruppo 9, P4 a -67 dBm), 60-90 s a giro:

  | Giro | Core motore | Core app | Blocco piu' lento | AU tardi | Regia perde il P4 |
  |---|---|---|---|---|---|
  | 0 tracce | 35% | 42% | 10 ms | - | 0 |
  | 2 tracce | 65% | 49% | 19 ms | 44% | 0 |
  | 4 tracce | 85% | 73% | 25 ms | 40% | 0 |
  | bilanciatore (3 tracce) | 71% | 57% | 19 ms | 46% | 0 |
  | trap coi campioni, bilanciatore (4-5 tracce a campioni, 6 strumenti caricati) | 42-69% | 55-61% | 11 ms | 75% a regime, ~9 AU/s arrivati | 2 |

  I blocchi lenti sono spariti (prima 23-47 ms): il motore sul core 0 non viene piu' fermato dall'interfaccia. Le prime
  righe dei giri sono sporche (ogni giro riavvia la regia del PC con un orologio nuovo: i primi secondi la P4 marca gli 'AU'
  con l'ora vecchia); ora `regia_pc` conta anche "a regime" (dal 15esimo secondo dopo il primo 'AU').
- **Il collo di bottiglia ora e' il Wi-Fi della P4**: ping 22-584 ms (medio 260) anche con l'app CHIUSA, mentre il PC
  arriva al router in 1-3 ms (stamattina la P4 faceva 6-50 ms a -66 dBm). Nessuna disconnessione nel registro. Con la trap
  arrivano ~9 'AU' al secondo su 80. Da capire: il collegamento P4-C6 (esp_hosted SDIO) o la radio del C6 in questo punto.
- **Segnale da guardare**: al primo giro con la trap `irqwatch` ha visto il **core 0 fermo** (tick perso per 50 ms, due
  volte, con l'interrupt SDIO_HOST in attesa); subito dopo il sistema ha fermato l'app. Il motore ora sta sul core 0:
  da capire se i suoi accessi alla PSRAM (campioni, memoria condivisa) ritardano l'SDIO del Wi-Fi.

## 12. Il Wi-Fi lento della P4: risparmio energetico? (firmware 3 pronto, non scritto)

- NucleoOS spegne il modem sleep (`WIFI_PS_NONE`) a ogni associazione e lo rilegge dal C6 ("ps=0" nel registro), ma non
  lo ricontrolla mai dopo; non c'e' un'API o un comando per leggerlo o cambiarlo a caldo (`wifi status` dice solo SSID,
  IP e dBm).
- Ping (15 colpi): router 2-6 ms; StickS3 ponte 4-323 ms (medio 42); P4 9-711 ms (medio 204). Il canale e' un po'
  affollato per tutti (la band in ESP-NOW a 1 Mbit/s occupa aria), ma la P4 e' molto peggio. Anche subito dopo un riavvio,
  con "ps=0" appena letto, il ping era 267-1201 ms: l'ipotesi del risparmio va provata, non e' sicura.
- **Firmware 3** (pronto, 6 362 560 byte): il supervisore del Wi-Fi (ogni 10 s) rilegge il modo dal C6 e, se il C6 l'ha
  cambiato da se', lo rimette e lo scrive nel registro ("modem sleep was N on the C6, set back to 0"); `wifi status` mostra
  `ps=`; `wifi ps none|min|max` lo cambia (per la prova A/B dalla console remota `/api/term/run`). Il risparmio resta spento
  per tutto il sistema come gia' oggi (la scheda e' alimentata): non serve legarlo all'app.
- **Firmware 3 scritto** (copia intera prima: `p4_30eda0eac253_firmware2_2026-12-15.bin`, SHA-256 5ae4ea3a...1a7650).
  Prova A/B a -69 dBm, app chiuse, 30 ping: risparmio spento 15/462/3087 ms (min/medio/max), `min` 43/237/793, di nuovo
  spento 13/320/1599; dalla P4 al router 5/188/719 (5% persi). **Il risparmio non e' la causa** (il C6 non lo cambia da
  se': `fixed 0`). Il Bluetooth (2 dispositivi abbinati spenti cercati in sottofondo) pesa: acceso 506 ms medi, spento
  246, ma anche spento ci sono picchi oltre il secondo. Sospettati rimasti: il **C6 con esp-hosted 2.3.2** (host 2.12.9)
  e il difetto dell'host esp-hosted-mcu #271. Seguito in `docs/ESPNOW.md` (sezione 2 e passo C1).

## 13. Wi-Fi della P4 e flusso (firmware 4, 15 dicembre)

- **Firmware 4** = firmware 3 + patch di esp-hosted #271 (`tools/patches/esp_hosted-2.12.9-sdio-tx-wait.patch`) + campo
  del manifesto `"net_realtime": true` (con l'app aperta la ricerca Bluetooth dei dispositivi abbinati spenti va 5 s
  ogni 60). Contatori `sdio tx` in `wifi status`: in tutte le prove l'invio SDIO non ha mai aspettato il C6.
- **A/B col sistema originale 1.2.198** nello stesso posto (P4 sul cavo, -75/-78 dBm): lento uguale. Il fattore
  misurato e' la ricerca Bluetooth: acceso 220-320 ms medi, spento 60-145.
- **Anticipo per sorgente** (`ANTICIPO_P4_US`, dichiarato al master con `Mandante::anticipoDecimi`): 150 ms -> 15% di AU
  tardi a regime; 400 ms -> 1,9-3,6%; 800 ms -> 0 tardi e 0,42% di buchi coperti nel tratto stabile.
- **Copia degli AU** (`Mandante::doppio`, poi `copiaDopo`): subito dopo non recupera nulla (perdite a raffica); 200 ms
  dopo recupera i persi (unici da 57 a 75/s su 80) ma raddoppia l'aria (ping persi dall'11 al 20%) senza calare i buchi,
  che sono ritardi oltre il secondo. Spenta (`copiaDopo = 0`).
- **Tastiera Logi K950 e mouse MX Master 2S dimenticati** sulla P4 (15/12/2026, scelta dell'utente): erano abbinati ma
  spenti e la P4 li cercava di continuo sulla stessa radio del Wi-Fi. **Per riusarli vanno riabbinati** (Impostazioni >
  Bluetooth, oppure `POST /api/bt` con `connect`).

## 14. Band vera a 4 schede (15-16 dicembre, sera): cosa e' cambiato nella P4

- **Il Wi-Fi era il problema principale**: la P4 al PC riceveva il router a **-84 dBm** (5-10% di perdite in aria, ping
  150-250 ms, picchi di secondi, una volta 77 s senza rete). Collegata al punto d'accesso ARCADIA-BAND dello StickS3
  (stesso canale 6, 192.168.4.x) riceve a **-37 dBm**. Per tornare a casa: Impostazioni > Wi-Fi > nonnoBob.
- **Motore (motore/am.cpp)**: anticipo 800 ms dichiarato al master; protezione (niente 'AU' finche' il lettore non e' a
  tempo da 2 s, stop sopra l'anticipo); limite "pieno" sul solo motore (85/75); costo per traccia tarato (scala dal 25esimo
  percentile delle durate, tetto 6, salvata nel file "scala"); carico a vuoto dopo 5 s senza tracce; grappoli 'AM'
  (3 'AU' nuovi + 3 di riserva per datagramma); EV_CARICO mandato due volte (100 ms); comando "chiedi" (file dati, maschera
  -> TC_TRACCE); libreria dei brani per impronta (cartella /brani, Band::cartellaBrani).
- **App (main.c)**: coda con precedenza per i messaggi della band (EV_CARICO, orologio, conferme) e pausa degli 'AU';
  ripristino del socket UDP dopo 50 invii falliti di fila o 2 s; righe di registro "motore flusso", "motore stato".
- **Corretti in ARCADIA (sessione principale)**: catena del master saltata se tutte le tracce sono altrove (a vuoto dal 45%
  al 2-4%); EV_PARTENZA che parte avanti se in ritardo (con 800 ms di anticipo la P4 suonava 0,8 s indietro); impronta
  anticipata e libreria dei brani; coda del master in pezzi (Cardputer senza PSRAM); ponte con priorita' e riprova.
- **Banchi sul PC**: test/banco_vuoto.cpp (motore a vuoto per brano), test/banco_tracce.cpp (costo di ogni traccia),
  test/prova_motore.cpp aggiornata (protezione: si contano i pacchetti dopo i 2 s di allineamento).
- **Da fare**: prova completa sulla rete ARCADIA-BAND (ascolto); prova_motore e regia_pc non capiscono ancora i grappoli
  'AM'; la catena del master sul master invece che su ogni scheda (scelta d'ascolto); spegnere store_unsigned prima dello
  store.

