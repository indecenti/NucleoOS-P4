// rete.h - la sessione musicale di ARCADIA 32 (arc_rete) in C, per un nodo che non guida l'orologio.
//
// Porting fedele di firmware/lib/arc_rete/arc_rete.{h,cpp} del repository ARCADIA 32 (protocollo in RETE.md la'):
// pacchetti 'A' 'R' versione 1, little endian, al massimo 128 byte; annunci ogni 0,5 s, orologio di rete stile NTP
// verso il capo (16 campioni, giro vicino al minimo, retta per la deriva, scivola di 0,5 ms per risposta, salto oltre
// 20 ms, agganciato dopo 4 risposte), linea del tempo, trasporto, nomina, eventi con doppioni scartati.
// Differenze volute: sopra i 40 ms di giro l'ora salta solo oltre meta' del giro minimo (UDP + ponte); questo nodo non fa mai da capo (niente CAP_GUIDA: sul P4 la rete passa da UDP e da un ponte,
// troppo lenta per dare l'ora agli altri) e non riceve blocchi (i brani vanno solo alle espansioni che suonano).
// Niente nv_*: l'ora locale (microsecondi, monotona) la passa il chiamante, i pacchetti escono da `invia`, cosi' gira
// uguale sul P4 (WASM) e sul PC (apps/arcband/test).
#pragma once
#include <stdint.h>

#define RT_PORTA 8770                  // porta UDP di serie della band
#define RT_NODI 8                      // nodi ricordati (oltre a se')
#define RT_DATI_EVENTO 32
#define RT_PACCHETTO 128
#define RT_MICRO 1000000LL             // battiti e secondi in milionesimi

enum { RT_CAP_SUONA = 1, RT_CAP_COMANDA = 2, RT_CAP_SCHERMO = 4, RT_CAP_GUIDA = 8, RT_CAP_CALCOLA = 16, RT_CAP_PSRAM = 32,
       RT_CAP_PONTE = 64 };
enum { RT_MODO_TUTTE = 0, RT_MODO_UNA_USCITA = 1 };
// tipi di pacchetto
enum { RT_M_ANNUNCIO = 1, RT_M_DOMANDA, RT_M_RISPOSTA, RT_M_LINEA, RT_M_TRASPORTO, RT_M_EVENTO, RT_M_ADDIO,
       RT_M_PEZZO, RT_M_CONFERMA, RT_M_NOMINA };

typedef struct { uint32_t gen, autore, milli_bpm; int64_t battito_rif, tempo_rif; } RtLinea;
typedef struct { uint32_t gen, autore; uint8_t suona; int64_t battito; } RtTrasporto;
typedef struct { uint32_t gen, autore, capo, uscita; uint8_t modo; } RtNomina;

typedef struct {
    uint32_t id;
    uint32_t indirizzo;                // per `invia` (sul P4: il gettone IPv4 di nv_net_from_ip); 0 = sconosciuto
    char nome[16];
    uint8_t capacita;
    uint8_t sincro;                    // l'ultimo pacchetto aveva il flag "agganciato all'orologio"
    uint8_t attivo;
    uint32_t vita_ms;                  // da quanto e' in sessione
    int64_t visto, vita_rif;
    uint32_t capo;                     // il capo che dice di seguire
} RtNodo;

typedef struct {
    uint32_t da;
    uint8_t tipo;
    int64_t battito;                   // milionesimi di battito (< 0 = subito)
    uint8_t n;
    uint8_t dati[RT_DATI_EVENTO];
} RtEvento;

typedef int (*RtInvia)(void *ctx, uint32_t indirizzo, const uint8_t *p, int n);   // indirizzo 0 = a tutti
typedef void (*RtSuEvento)(void *ctx, const RtEvento *e);

#define RT_CAMPIONI 16

typedef struct {
    uint32_t id, id_capo;
    uint32_t fonte, fonte_usata;       // a chi chiedere l'ora (0 = il capo) e a chi la si e' chiesta l'ultima volta
    char nome[16];
    uint8_t cap, gruppo;
    RtInvia invia; void *ctx;
    RtSuEvento su_evento; void *ctx_evento;
    int64_t nato, prossimo_annuncio, prossima_domanda;
    int64_t offset;                    // ora di rete = ora locale + offset
    int offset_ok;
    uint16_t seq;
    RtLinea linea;
    RtTrasporto tr;
    RtNomina nom;
    RtNodo nd[RT_NODI];
    int64_t camp_off[RT_CAMPIONI], camp_giro[RT_CAMPIONI], camp_t[RT_CAMPIONI];
    double deriva;
    int n_camp, pos_camp, domande_fatte;
    uint32_t visti[32]; uint16_t visti_seq[32]; int pos_visti;
    int64_t ultima_domanda;            // ora locale dell'ultima domanda all'orologio (0 = nessuna in volo)
    // statistiche
    uint32_t inviati, ricevuti, scartati, doppioni, domande, risposte, cambi_capo, salti;
    int64_t giro_min, giro_ultimo;     // giro (rtt) delle domande all'orologio, microsecondi
    int64_t dispersione;               // quanto si scostano dalla stima i campioni buoni (us): la precisione misurata
                                       // (il limite garantito e' giro_min / 2: l'asimmetria della rete non si vede)
} Rete;

void rete_avvia(Rete *r, uint32_t id, const char *nome, uint8_t capacita, uint8_t gruppo, RtInvia invia, void *ctx, int64_t ora);
void rete_lascia(Rete *r);             // saluta (gli altri non aspettano lo scadere)
void rete_ricevi(Rete *r, const uint8_t *p, int n, uint32_t indirizzo, int64_t ora);
void rete_passo(Rete *r, int64_t ora); // spesso: annunci, domande, scadenze

static inline int rete_sincronizzato(const Rete *r) { return r->id_capo == r->id || r->offset_ok; }
static inline int64_t rete_ora(const Rete *r, int64_t ora) { return ora + r->offset; }
int64_t rete_micro_battito(const Rete *r, int64_t ora);
static inline uint32_t rete_milli_bpm(const Rete *r) { return r->linea.milli_bpm; }

void rete_nomina(Rete *r, uint32_t capo, uint32_t uscita, uint8_t modo);   // vale per tutta la sessione
// A chi chiedere l'ora (arc_rete: Sessione::chiediOraA / fonteOra): di serie il capo; un nodo UDP la chiede al PONTE
// (CAP_PONTE), che e' agganciato al capo e sta a un solo passaggio di Wi-Fi. La DOMANDA porta l'id a cui e' rivolta.
void rete_chiedi_ora_a(Rete *r, uint32_t id);
uint32_t rete_fonte_ora(const Rete *r);
// eventi: a = id del nodo (0 = tutti), battito < 0 = subito, ripeti = copie (1..4) con lo stesso numero di sequenza
int rete_manda(Rete *r, uint32_t a, uint8_t tipo, int64_t battito, const void *dati, int n, int ripeti);

int rete_nodi(const Rete *r);                      // nodi attivi oltre a me
const RtNodo *rete_nodo(const Rete *r, int i);     // i-esimo attivo (0 se non c'e')
const RtNodo *rete_trova(const Rete *r, uint32_t id);

int64_t rete_prossima_battuta(int64_t b, int quanto, int64_t margine);
