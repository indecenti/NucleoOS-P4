// am.h - il motore audio di ARCADIA Band sul P4, visto dal C. Dentro c'e' il codice VERO di ARCADIA 32 (arc_rete, arc_band,
// arc_suono, compilati senza toccarli, arc_suono con -DSUONO_SENZA_RESID): un secondo nodo della band ("P4 SUONO", id suo)
// che riceve il brano, segue la regia con un lettore replicato, suona le tracce che la regia gli da' e le manda al master
// come flusso 'AU' (IMA ADPCM mono 32 kHz, 400 campioni a pacchetto) attraverso il ponte, in anticipo di ANTICIPO_US.
// Il nodo dell'interfaccia (rete.c, "P4") resta com'e': i due nodi condividono la presa UDP, ogni pacchetto va a tutti e due.
// Vedi AUDIO.md.
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

// manda un datagramma: ip 0 = a tutti (broadcast sulla 8770), altrimenti unicast a quell'IP (u32 come arriva in am_ricevi)
typedef int (*am_invia_fn)(void *ctx, uint32_t ip, const uint8_t *p, int n);

typedef struct {
    uint32_t id, regia, ponte, master;  // id dei nodi (0 = non ancora visto)
    uint32_t ponte_ip;                  // dove vanno gli 'AU' (0 = nessun ponte: non si manda niente)
    uint16_t tracce;                    // tracce che suona questa scheda (bit)
    uint8_t  brano_ok, sincro;          // brano arrivato e uguale a quello della regia; orologio agganciato
    uint8_t  carico;                    // % di tempo passato a calcolare il suono (rispetto al suono prodotto)
    uint8_t  au_diretto;                // 1 = gli 'AU' li manda il thread del motore (firmware che lo permette)
    uint8_t  filo;                      // 0 = tutto nel thread dell'app; 1 = il motore nel suo thread (AM_FILO); 2 = prova
    uint8_t  carico_giro;               // % del core occupata dal giro intero dell'app (motore + interfaccia + rete)
    uint8_t  costo;
    uint8_t  campioni;                  // strumenti a campioni pronti (tutti i loro WAV caricati e identici a quelli della regia)                     // somma dei costi delle tracce suonate (Motore::costoPct, mezzi %): va alla regia
    uint32_t blocchi, in_ritardo, saltati;   // blocchi da 400 campioni fatti; fatti con meta' dell'anticipo gia' consumata;
                                             // saltati (oltre 100 ms indietro: il master copre il buco)
    uint32_t au_mandati, au_rimandati, au_buttati;   // pacchetti 'AU': fatti; partiti al secondo tentativo; persi qui
    int32_t  max_blocco_us;             // il blocco piu' lento (us) dell'ultimo secondo
    int32_t  errore_us;                 // quanto il lettore e' indietro rispetto alla regia (us, positivo = indietro)
    const char *stato;                  // una riga della Band ("brano 21 KB ricevuto", ...)
    uint16_t scala_costo;               // x256: costo vero / costo della voce (orologio delle misure, vedi am.cpp)
    uint8_t  vuoto;                     // % del motore col brano e senza tracce (la parte fissa)
    uint8_t  pieno;
    uint8_t  carico_cpu;
    uint32_t no_ponte, no_send, no_zero;  // 'AU' non partiti: ponte sconosciuto, sendto < 0, sendto == 0
    uint32_t no_pausa;
    uint32_t brani_locali;
    uint32_t provato_locale;
    uint32_t no_tempo;                   // blocchi NON mandati perche' il lettore non era a tempo (protezione)
    uint32_t grappoli;                   // datagrammi 'AM' spediti (3 'AU' nuovi + 3 di riserva)
    uint8_t  a_tempo;                    // 1 = il lettore e' a tempo da 2 s: si mandano gli 'AU'              // l'impronta per cui la Band ha provato la libreria (0 = mai)               // brani presi dalla libreria per impronta (Band::cartellaBrani)                   // 'AU' fermati dalla pausa (precedenza ai messaggi della band)
    uint32_t ctrl_falliti, ctrl_ripresi, ctrl_persi;   // messaggi della band (dal motore): non partiti, ripartiti, persi                // % del core dei blocchi senza le interruzioni (25esimo percentile x blocchi)                     // 1 = alla regia si dichiara carico 100% (oltre l'85%, fino a sotto il 75%)
} AmInfo;

// la libreria dei campioni (WAV) di questa scheda, con la barra finale (es. "/campioni/"): l'espansione carica per nome,
// uno per giro, i campioni del brano e li usa solo se lunghezza e CRC coincidono con quelli della regia. Prima di am_avvia
void am_cartella_campioni(const char *cartella);
// avvia il nodo. adesso = orologio locale in us (lo stesso che si passa alle altre funzioni). 1 = ok
int  am_avvia(uint32_t id, const char *nome, uint8_t gruppo, am_invia_fn invia, void *ctx, int64_t (*adesso)(void));
// un datagramma 'AR' arrivato (gli 'AU' no): ip del mittente, ora d'arrivo (presa appena letto), ora di adesso
void am_ricevi(const uint8_t *p, int n, uint32_t ip, int64_t ora_arrivo, int64_t adesso);
// nel loop, spesso: sessione, band e suono (calcola i blocchi che mancano per stare avanti dell'anticipo)
void am_passo(int64_t ora);
// telecomando TC_TRACCE alla regia dal nodo che suona (il motore): la regia da' le tracce `maschera` (bit 0 = traccia 1)
// a questo nodo. Niente se manca la regia.
// scala del costo (x256, 256..2048): si legge per salvarla fra un'apertura e l'altra e si rimette all'avvio, cosi' la P4
// dichiara subito il costo vero invece di ripartire da 1 (il bilanciatore le dava 5-7 tracce insieme e lei le rendeva)
// ferma gli 'AU' per `ms` (il thread principale, quando un messaggio della band non parte: precedenza al controllo)
// la cartella dei brani pronti (<cartella>/<impronta in esadecimale>.ars): con la stessa impronta della regia il brano si
// carica da qui invece di riceverlo (minuti col Wi-Fi della P4). Prima di am_avvia
// dimensione di un file (fopen come la Band), -1 se non si apre: diagnosi della libreria dei brani
long am_prova_file(const char *percorso);
void am_cartella_brani(const char *cartella);
void am_au_pausa(uint32_t ms);
uint32_t am_scala_costo(void);   // x256, 256..1536 (tetto 6)
void am_imposta_scala_costo(uint32_t scala);
void am_chiedi_tracce(uint32_t maschera);
void am_info(AmInfo *out);
// il carico VERO del core (0..100), misurato dall'app sul suo giro intero: va alla regia in EV_CARICO (il bilanciatore da'
// tracce finche' sta sotto l'obiettivo; col solo motore crederebbe che ci stia altro). Di serie: carico del motore + 30
void am_carico_giro(int pct);
// AM_FILO: un passo del thread del motore (i blocchi maturati; ritorna quanti). Lo chiama il thread del motore; nelle prove
// (AM_FILO_MANUALE) chi prova, col suo tempo. 0 / 1 / 2 come AmInfo.filo
int  am_motore_passo(int64_t ora);
// AM_FILO: il thread del motore manda da se' gli 'AU' (senza aspettare il thread principale, che si ferma sui disegni) se il
// firmware glielo permette: `prova` chiamata DAL thread del motore dice se le nv_* rispondono anche li' (firmware coi thread
// che ereditano i dati dell'app); `manda` spedisce un datagramma all'ip. Senza, o se la prova fallisce: la coda e am_passo
void am_au_diretto(int (*manda)(uint32_t ip, const uint8_t *p, int n), int (*prova)(void));
int  am_filo(void);
// facoltativo: ogni blocco del motore (mono, prima della compressione) con l'ora di RETE del suo primo campione
// all'altoparlante del master. Per l'altoparlante del P4 (se c'e') e per le prove.
void am_ascolta(void (*f)(const int16_t *m, int n, int64_t ora_rete));
void am_lascia(int64_t ora);
// misura all'avvio: us per blocco da 400 campioni di una traccia di riferimento (FM a 4 operatori). Dice se annunciarsi
// come scheda che calcola: nell'interprete WASM e' troppo lento.
// adesso = l'orologio in us. Si chiama prima di am_avvia; AM_VELOCE = soglia sotto cui il P4 puo' suonare per la band
// (AOT: ~2900 us; interpretato: ~19 000 us, troppo lento anche solo per la catena master)
#define AM_VELOCE 8000
int32_t am_misura(int64_t (*adesso)(void));

#ifdef __cplusplus
}
#endif
