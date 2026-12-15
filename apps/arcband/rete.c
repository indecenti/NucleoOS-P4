// rete.c - la sessione musicale di ARCADIA 32 in C (vedi rete.h). Interi a 64 bit; i double solo nella retta
// dell'orologio, due volte al secondo.
#include "rete.h"
#include <stddef.h>

void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);

#define VERSIONE 1
#define TESTA 12                       // 'A' 'R' versione tipo gruppo flag mittente(4) seq(2)
#define ANNUNCIO_US 500000LL           // ogni mezzo secondo (+ un po' a caso)
#define SCADENZA_US 2500000LL          // nodo perso dopo 2,5 s di silenzio
#define ASCOLTO_US 1200000LL           // all'avvio si ascolta prima di scegliere il capo
#define DOMANDA_SVELTA_US 150000LL
#define DOMANDA_US 500000LL
#define SALTO_US 20000LL               // oltre questo scarto l'ora si rimette di colpo
#define SCIVOLA_US 500LL               // altrimenti si sposta al massimo di tanto per risposta
#define F_SINCRO 1

// ---------------------------------------------------------------- scrittura e lettura little endian
typedef struct { uint8_t *p; int n; } Scrivi;
static void w8(Scrivi *s, uint8_t v) { s->p[s->n++] = v; }
static void w16(Scrivi *s, uint16_t v) { w8(s, (uint8_t)(v & 0xFF)); w8(s, (uint8_t)(v >> 8)); }
static void w32(Scrivi *s, uint32_t v) { w16(s, (uint16_t)(v & 0xFFFF)); w16(s, (uint16_t)(v >> 16)); }
static void w64(Scrivi *s, int64_t v) { w32(s, (uint32_t)((uint64_t)v & 0xFFFFFFFFu)); w32(s, (uint32_t)((uint64_t)v >> 32)); }
static void wdati(Scrivi *s, const void *d, int k) { memcpy(s->p + s->n, d, (size_t)k); s->n += k; }

typedef struct { const uint8_t *p; int lun, n, ok; } Leggi;
static int lc(Leggi *r, int k) { if (r->n + k > r->lun) { r->ok = 0; return 0; } return 1; }
static uint8_t r8(Leggi *r) { if (!lc(r, 1)) return 0; return r->p[r->n++]; }
static uint16_t r16(Leggi *r) { uint16_t a = r8(r); return (uint16_t)(a | (uint16_t)(r8(r) << 8)); }
static uint32_t r32(Leggi *r) { uint32_t a = r16(r); return a | ((uint32_t)r16(r) << 16); }
static int64_t r64(Leggi *r) { uint64_t a = r32(r); return (int64_t)(a | ((uint64_t)r32(r) << 32)); }
static void rdati(Leggi *r, void *d, int k) { if (!lc(r, k)) { memset(d, 0, (size_t)k); return; } memcpy(d, r->p + r->n, (size_t)k); r->n += k; }

static void scrivi_linea(Scrivi *s, const RtLinea *l) { w32(s, l->gen); w32(s, l->autore); w32(s, l->milli_bpm); w64(s, l->battito_rif); w64(s, l->tempo_rif); }
static RtLinea leggi_linea(Leggi *r) { RtLinea l; l.gen = r32(r); l.autore = r32(r); l.milli_bpm = r32(r); l.battito_rif = r64(r); l.tempo_rif = r64(r); return l; }
static void scrivi_tr(Scrivi *s, const RtTrasporto *t) { w32(s, t->gen); w32(s, t->autore); w8(s, t->suona); w64(s, t->battito); }
static RtTrasporto leggi_tr(Leggi *r) { RtTrasporto t; t.gen = r32(r); t.autore = r32(r); t.suona = r8(r); t.battito = r64(r); return t; }
static void scrivi_nom(Scrivi *s, const RtNomina *m) { w32(s, m->gen); w32(s, m->autore); w32(s, m->capo); w32(s, m->uscita); w8(s, m->modo); }
static RtNomina leggi_nom(Leggi *r) { RtNomina m; m.gen = r32(r); m.autore = r32(r); m.capo = r32(r); m.uscita = r32(r); m.modo = r8(r); return m; }

static int64_t div_giu(int64_t a, int64_t b) { int64_t q = a / b; if ((a % b) != 0 && ((a < 0) != (b < 0))) q--; return q; }

int64_t rete_prossima_battuta(int64_t b, int quanto, int64_t margine) {
    const int64_t x = b + margine;
    if (quanto <= 0) return x;
    const int64_t q = (int64_t)quanto * RT_MICRO;
    return (div_giu(x - 1, q) + 1) * q;
}

static uint32_t vita_ms(const Rete *r, int64_t ora) { return (uint32_t)((ora - r->nato) / 1000); }

// ---------------------------------------------------------------- avvio e invio
void rete_avvia(Rete *r, uint32_t id, const char *nome, uint8_t capacita, uint8_t gruppo, RtInvia invia, void *ctx, int64_t ora) {
    memset(r, 0, sizeof *r);
    r->id = id ? id : 1;
    int i = 0;
    for (; nome && nome[i] && i < 15; i++) r->nome[i] = nome[i];
    r->nome[i] = 0;
    r->cap = capacita; r->gruppo = gruppo; r->invia = invia; r->ctx = ctx;
    r->nato = ora;
    r->linea.gen = 0; r->linea.autore = r->id; r->linea.milli_bpm = 120000; r->linea.battito_rif = 0; r->linea.tempo_rif = ora;
    r->tr.gen = 0; r->tr.autore = r->id; r->tr.suona = 0; r->tr.battito = 0;
    r->nom.modo = RT_MODO_TUTTE;
    r->prossimo_annuncio = ora; r->prossima_domanda = ora;
}

static void invia(Rete *r, uint32_t indirizzo, uint8_t tipo, const uint8_t *corpo, int n) {
    if (!r->invia) return;
    uint8_t b[RT_PACCHETTO];
    Scrivi s = { b, 0 };
    w8(&s, 'A'); w8(&s, 'R'); w8(&s, VERSIONE); w8(&s, tipo); w8(&s, r->gruppo); w8(&s, rete_sincronizzato(r) ? F_SINCRO : 0);
    w32(&s, r->id); w16(&s, ++r->seq);
    if (n > RT_PACCHETTO - TESTA) n = RT_PACCHETTO - TESTA;
    if (n > 0) wdati(&s, corpo, n);
    if (r->invia(r->ctx, indirizzo, b, s.n)) r->inviati++;
}

static void annuncia(Rete *r, int64_t ora) {
    uint8_t c[RT_PACCHETTO];
    Scrivi s = { c, 0 };
    wdati(&s, r->nome, 16); w8(&s, r->cap); w32(&s, vita_ms(r, ora)); w32(&s, r->id_capo);
    scrivi_linea(&s, &r->linea); scrivi_tr(&s, &r->tr); scrivi_nom(&s, &r->nom);
    invia(r, 0, RT_M_ANNUNCIO, c, s.n);
    r->prossimo_annuncio = ora + ANNUNCIO_US + (int64_t)((r->id * 2654435761u + r->inviati * 40503u) % 50000u);
}

void rete_lascia(Rete *r) {
    invia(r, 0, RT_M_ADDIO, 0, 0);
    invia(r, 0, RT_M_ADDIO, 0, 0);
}

// ---------------------------------------------------------------- nodi
static RtNodo *trova(Rete *r, uint32_t id, int crea, int64_t ora) {
    RtNodo *libero = 0, *vecchio = 0;
    for (int i = 0; i < RT_NODI; i++) {
        RtNodo *n = &r->nd[i];
        if (n->id == id && n->id) return n;
        if (!n->attivo && !libero) libero = n;
        if (!vecchio || n->visto < vecchio->visto) vecchio = n;
    }
    if (!crea) return 0;
    RtNodo *n = libero ? libero : vecchio;
    memset(n, 0, sizeof *n);
    n->id = id; n->visto = ora; n->vita_rif = ora;
    return n;
}

int rete_nodi(const Rete *r) { int k = 0; for (int i = 0; i < RT_NODI; i++) if (r->nd[i].attivo) k++; return k; }
const RtNodo *rete_nodo(const Rete *r, int i) {
    for (int k = 0; k < RT_NODI; k++) if (r->nd[k].attivo && i-- == 0) return &r->nd[k];
    return 0;
}
const RtNodo *rete_trova(const Rete *r, uint32_t id) {
    for (int k = 0; k < RT_NODI; k++) if (r->nd[k].attivo && r->nd[k].id == id) return &r->nd[k];
    return 0;
}

static int doppione(Rete *r, uint32_t da, uint16_t s) {
    for (int i = 0; i < 32; i++) if (r->visti[i] == da && r->visti_seq[i] == s) return 1;
    r->visti[r->pos_visti] = da; r->visti_seq[r->pos_visti] = s; r->pos_visti = (r->pos_visti + 1) & 31;
    return 0;
}

// una linea o un trasporto ricevuti vincono se di generazione piu' alta; a pari, chi e' il capo, poi l'id piu' basso
static int vince(uint32_t gen, uint32_t autore, uint32_t gen_mia, uint32_t autore_mio, uint32_t capo) {
    if (gen != gen_mia) return gen > gen_mia;
    if (autore == autore_mio) return 0;
    if (autore == capo) return 1;
    if (autore_mio == capo) return 0;
    return autore < autore_mio;
}

static void adotta_linea(Rete *r, const RtLinea *l) {
    if (l->milli_bpm < 1000) return;
    if (!vince(l->gen, l->autore, r->linea.gen, r->linea.autore, r->id_capo)) {
        if (l->gen == r->linea.gen && l->autore == r->linea.autore) r->linea = *l;   // la stessa (anche ripetuta)
        return;
    }
    r->linea = *l;
}

static void adotta_trasporto(Rete *r, const RtTrasporto *t) {
    if (!vince(t->gen, t->autore, r->tr.gen, r->tr.autore, r->id_capo)) return;
    r->tr = *t;
}

static void adotta_nomina(Rete *r, const RtNomina *m) {
    if (m->gen > r->nom.gen || (m->gen == r->nom.gen && m->gen && m->autore < r->nom.autore)) r->nom = *m;
}

int64_t rete_micro_battito(const Rete *r, int64_t ora) {
    const int64_t dt = rete_ora(r, ora) - r->linea.tempo_rif;
    return r->linea.battito_rif + div_giu(dt * (int64_t)r->linea.milli_bpm, 60000);
}

void rete_nomina(Rete *r, uint32_t capo, uint32_t uscita, uint8_t modo) {
    r->nom.gen++; r->nom.autore = r->id; r->nom.capo = capo; r->nom.uscita = uscita; r->nom.modo = modo;
    uint8_t c[24]; Scrivi s = { c, 0 }; scrivi_nom(&s, &r->nom);
    invia(r, 0, RT_M_NOMINA, c, s.n); invia(r, 0, RT_M_NOMINA, c, s.n);
}

int rete_manda(Rete *r, uint32_t a, uint8_t tipo, int64_t battito, const void *dati, int n, int ripeti) {
    if (n < 0 || n > RT_DATI_EVENTO) return 0;
    if (ripeti < 1) ripeti = 1;
    if (ripeti > 4) ripeti = 4;
    uint8_t c[RT_PACCHETTO]; Scrivi s = { c, 0 };
    w32(&s, a); w8(&s, tipo); w64(&s, battito); w8(&s, (uint8_t)n); if (n) wdati(&s, dati, n);
    uint32_t ind = 0;
    if (a) for (int i = 0; i < RT_NODI; i++) if (r->nd[i].attivo && r->nd[i].id == a) ind = r->nd[i].indirizzo;
    // le copie hanno lo stesso numero di sequenza: chi riceve scarta i doppioni
    const uint16_t s0 = r->seq;
    for (int i = 0; i < ripeti; i++) { r->seq = s0; invia(r, ind, RT_M_EVENTO, c, s.n); }
    return 1;
}

void rete_chiedi_ora_a(Rete *r, uint32_t id) { if (id != r->fonte) { r->fonte = id; r->n_camp = r->pos_camp = 0; } }
uint32_t rete_fonte_ora(const Rete *r) {
    if (r->fonte) for (int i = 0; i < RT_NODI; i++) if (r->nd[i].attivo && r->nd[i].id == r->fonte) return r->fonte;
    return r->id_capo;
}

static void domanda(Rete *r, int64_t ora) {
    uint32_t ind = 0;
    const uint32_t f = rete_fonte_ora(r);
    // differenza voluta da arc_rete: se la fonte cambia (il ponte sparisce, si torna al capo) si riparte dai campioni nuovi,
    // perche' le misure di due nodi diversi non si mescolano (l'ora di prima resta: le nuove la rifiniscono)
    if (f != r->fonte_usata) { r->fonte_usata = f; r->n_camp = r->pos_camp = 0; r->domande_fatte = 0; }
    for (int i = 0; i < RT_NODI; i++) if (r->nd[i].attivo && r->nd[i].id == f) ind = r->nd[i].indirizzo;
    uint8_t c[12]; Scrivi s = { c, 0 }; w64(&s, ora); w32(&s, f);   // a chi si chiede (le schede vecchie leggono solo l'ora)
    invia(r, ind, RT_M_DOMANDA, c, s.n);
    r->domande++;
    r->domande_fatte++;
    r->ultima_domanda = ora;
    r->prossima_domanda = ora + (r->domande_fatte < RT_CAMPIONI ? DOMANDA_SVELTA_US : DOMANDA_US);
}

// ---------------------------------------------------------------- il capo (l'orologio di tutti)
static int attivo_id(const Rete *r, uint32_t id) {
    if (id == r->id) return 1;
    for (int i = 0; i < RT_NODI; i++) if (r->nd[i].attivo && r->nd[i].id == id) return 1;
    return 0;
}
static int guida_id(const Rete *r, uint32_t id) {
    if (id == r->id) return (r->cap & RT_CAP_GUIDA) != 0;
    for (int i = 0; i < RT_NODI; i++) if (r->nd[i].attivo && r->nd[i].id == id) return (r->nd[i].capacita & RT_CAP_GUIDA) != 0;
    return 0;
}
static uint32_t piu_basso(const Rete *r) {
    uint32_t m = (r->cap & RT_CAP_GUIDA) ? r->id : 0;
    for (int i = 0; i < RT_NODI; i++) {
        const RtNodo *x = &r->nd[i];
        if (x->attivo && (x->capacita & RT_CAP_GUIDA) && (!m || x->id < m)) m = x->id;
    }
    return m;
}

static void scegli_capo(Rete *r, int64_t ora) {
    // il capo piu' basso fra quelli annunciati dai nodi attivi (e ancora attivi)
    uint32_t annunciato = 0;
    for (int i = 0; i < RT_NODI; i++) {
        const RtNodo *x = &r->nd[i];
        if (x->attivo && x->capo && attivo_id(r, x->capo) && guida_id(r, x->capo) && (!annunciato || x->capo < annunciato)) annunciato = x->capo;
    }
    const uint32_t prima = r->id_capo;
    if (r->nom.capo && attivo_id(r, r->nom.capo) && guida_id(r, r->nom.capo)) {
        r->id_capo = r->nom.capo;                        // scelto da qualcuno: vale per tutti finche' c'e'
    } else if (!r->id_capo) {
        if (annunciato) r->id_capo = annunciato;
        else if (ora - r->nato >= ASCOLTO_US) r->id_capo = piu_basso(r);
    } else if (!attivo_id(r, r->id_capo) || !guida_id(r, r->id_capo)) {
        r->id_capo = piu_basso(r);                       // il capo se n'e' andato: il piu' basso fra chi resta
    } else if (annunciato && annunciato < r->id_capo && !(r->nom.capo && r->nom.capo == r->id_capo)) {
        r->id_capo = annunciato;                         // due sessioni che si incontrano: resta quella del capo piu' basso
    }
    if (r->id_capo != prima && prima) {
        r->cambi_capo++;
        r->n_camp = r->pos_camp = 0; r->domande_fatte = 0; r->deriva = 0;   // l'ora di prima resta: le misure nuove la rifiniscono
        r->prossima_domanda = ora;
    }
    if (r->id_capo == r->id) r->offset_ok = 1;
}

void rete_passo(Rete *r, int64_t ora) {
    for (int i = 0; i < RT_NODI; i++) if (r->nd[i].attivo && ora - r->nd[i].visto > SCADENZA_US) r->nd[i].attivo = 0;
    scegli_capo(r, ora);
    if (ora >= r->prossimo_annuncio) annuncia(r, ora);
    if (r->id_capo && r->id_capo != r->id && ora >= r->prossima_domanda) domanda(r, ora);
    if (r->ultima_domanda && ora - r->ultima_domanda > 200000) r->ultima_domanda = 0;   // risposta persa
}

// ---------------------------------------------------------------- l'orologio: una risposta del capo
static void risposta(Rete *r, int64_t t1, int64_t t2, int64_t t3, int64_t ora) {
    const int64_t giro = (ora - t1) - (t3 - t2);
    if (giro < 0 || giro > 2000000) return;
    const int64_t off = ((t2 - t1) + (t3 - ora)) / 2;
    r->camp_off[r->pos_camp] = off; r->camp_giro[r->pos_camp] = giro; r->camp_t[r->pos_camp] = ora;
    r->pos_camp = (r->pos_camp + 1) % RT_CAMPIONI;
    if (r->n_camp < RT_CAMPIONI) r->n_camp++;
    int m = 0;
    for (int i = 1; i < r->n_camp; i++) if (r->camp_giro[i] < r->camp_giro[m]) m = i;
    r->giro_min = r->camp_giro[m]; r->giro_ultimo = giro;
    // campioni buoni: giro vicino al minimo
    const int64_t soglia = r->camp_giro[m] + 1000 + r->camp_giro[m] / 4;
    int k = 0; double st = 0, so = 0; int64_t t_min = INT64_MAX, t_max = INT64_MIN;
    for (int i = 0; i < r->n_camp; i++) if (r->camp_giro[i] <= soglia) {
        k++; st += (double)(r->camp_t[i] - ora); so += (double)(r->camp_off[i] - r->camp_off[m]);
        if (r->camp_t[i] < t_min) t_min = r->camp_t[i];
        if (r->camp_t[i] > t_max) t_max = r->camp_t[i];
    }
    // deriva fra i quarzi: pendenza della retta dei campioni buoni (se coprono almeno 3 s), levigata
    if (k >= 3 && t_max - t_min >= 3000000) {
        const double mt = st / k, mo = so / k;
        double sxy = 0, sxx = 0;
        for (int i = 0; i < r->n_camp; i++) if (r->camp_giro[i] <= soglia) {
            const double x = (double)(r->camp_t[i] - ora) - mt, y = (double)(r->camp_off[i] - r->camp_off[m]) - mo;
            sxy += x * y; sxx += x * x;
        }
        double p = sxx > 0 ? sxy / sxx : 0;
        if (p > 3e-4) p = 3e-4;
        if (p < -3e-4) p = -3e-4;
        r->deriva += 0.15 * (p - r->deriva);
    }
    // scarto di adesso: media dei campioni buoni, ognuno portato ad adesso con la deriva
    double somma = 0;
    for (int i = 0; i < r->n_camp; i++) if (r->camp_giro[i] <= soglia)
        somma += (double)(r->camp_off[i] - r->camp_off[m]) + r->deriva * (double)(ora - r->camp_t[i]);
    const int64_t obiettivo = r->camp_off[m] + (int64_t)(somma / k);
    int64_t disp = 0;                                   // la dispersione dei campioni buoni attorno alla stima
    for (int i = 0; i < r->n_camp; i++) if (r->camp_giro[i] <= soglia) {
        int64_t e = r->camp_off[i] + (int64_t)(r->deriva * (double)(ora - r->camp_t[i])) - obiettivo;
        if (e < 0) e = -e;
        if (e > disp) disp = e;
    }
    r->dispersione = disp;
    if (r->n_camp < 4) return;                          // servono almeno 4 risposte
    if (!r->offset_ok) { r->offset = obiettivo; r->offset_ok = 1; }
    else {
        int64_t d = obiettivo - r->offset;
        // su un collegamento lento (UDP e ponte: giro di 100-200 ms) l'incertezza di una misura e' meta' del giro: si
        // salta solo oltre quella, se no l'ora rimbalzerebbe a ogni risposta; per il resto scivola come in arc_rete
        const int64_t salto = r->giro_min / 2 > SALTO_US ? r->giro_min / 2 : SALTO_US;
        if (d > salto || d < -salto) { r->offset = obiettivo; r->salti++; }
        else { if (d > SCIVOLA_US) d = SCIVOLA_US; if (d < -SCIVOLA_US) d = -SCIVOLA_US; r->offset += d; }
    }
}

// ---------------------------------------------------------------- ricezione
void rete_ricevi(Rete *r, const uint8_t *p, int n, uint32_t indirizzo, int64_t ora) {
    Leggi L = { p, n, 0, 1 };
    if (n < TESTA || p[0] != 'A' || p[1] != 'R' || p[2] != VERSIONE) { r->scartati++; return; }
    L.n = 3;
    const uint8_t tipo = r8(&L), gruppo = r8(&L), flag = r8(&L);
    const uint32_t da = r32(&L);
    const uint16_t sq = r16(&L);
    if (gruppo != r->gruppo || da == r->id || !da) { r->scartati++; return; }
    r->ricevuti++;
    RtNodo *x = trova(r, da, 1, ora);
    if (indirizzo) x->indirizzo = indirizzo;
    x->visto = ora;
    const int sincro = (flag & F_SINCRO) != 0;
    x->sincro = (uint8_t)sincro;
    if (tipo == RT_M_ADDIO) { x->attivo = 0; return; }
    x->attivo = 1;
    // le linee e i trasporti di chi non e' ancora agganciato non contano, salvo per chi e' appena arrivato
    const int fidato = sincro || !rete_sincronizzato(r);
    switch (tipo) {
    case RT_M_ANNUNCIO: {
        rdati(&L, x->nome, 16); x->nome[15] = 0;
        x->capacita = r8(&L); x->vita_ms = r32(&L); x->vita_rif = ora; x->capo = r32(&L);
        const RtLinea l = leggi_linea(&L);
        const RtTrasporto t = leggi_tr(&L);
        if (!L.ok) { r->scartati++; return; }
        if (fidato) {
            if (!rete_sincronizzato(r) && sincro) { r->linea = l; r->tr = t; }   // appena arrivato: quelle della sessione
            else { adotta_linea(r, &l); adotta_trasporto(r, &t); }
        }
        if (L.n + 17 <= L.lun) { const RtNomina m = leggi_nom(&L); if (L.ok) adotta_nomina(r, &m); }
        break;
    }
    case RT_M_DOMANDA: {                                // risponde il capo, o il nodo a cui e' rivolta se e' agganciato
        const int64_t t1 = r64(&L);
        if (!L.ok) return;
        const uint32_t a = lc(&L, 4) ? r32(&L) : 0;
        const int capo = r->id_capo == r->id;
        if (!(a == 0 || a == r->id_capo ? capo : (a == r->id && rete_sincronizzato(r)))) return;
        uint8_t c[28]; Scrivi s = { c, 0 };
        w64(&s, t1); w64(&s, rete_ora(r, ora)); w64(&s, rete_ora(r, ora));   // arrivo e partenza della risposta
        w32(&s, da);                                    // per chi e' (il ponte la fa sentire a tutti; i vecchi la ignorano)
        invia(r, indirizzo, RT_M_RISPOSTA, c, s.n);
        break;
    }
    case RT_M_RISPOSTA: {
        const int64_t t1 = r64(&L), t2 = r64(&L), t3 = r64(&L);
        if (!L.ok || da != rete_fonte_ora(r) || r->id_capo == r->id) return;   // solo dal nodo a cui si e' chiesto
        if (lc(&L, 4) && r32(&L) != r->id) return;      // la risposta alla domanda di un'altra scheda: il suo t1 non e' il nostro
        if (r->ultima_domanda == t1) r->ultima_domanda = 0;
        risposta(r, t1, t2, t3, ora);
        break;
    }
    case RT_M_LINEA: { const RtLinea l = leggi_linea(&L); if (L.ok && fidato) adotta_linea(r, &l); break; }
    case RT_M_TRASPORTO: { const RtTrasporto t = leggi_tr(&L); if (L.ok && fidato) adotta_trasporto(r, &t); break; }
    case RT_M_NOMINA: { const RtNomina m = leggi_nom(&L); if (L.ok) adotta_nomina(r, &m); break; }
    case RT_M_EVENTO: {
        RtEvento e;
        const uint32_t a = r32(&L);
        e.da = da; e.tipo = r8(&L); e.battito = r64(&L); e.n = r8(&L);
        if (e.n > RT_DATI_EVENTO) e.n = RT_DATI_EVENTO;
        rdati(&L, e.dati, e.n);
        if (!L.ok) { r->scartati++; return; }
        if (a && a != r->id) return;
        if (doppione(r, da, sq)) { r->doppioni++; return; }
        if (r->su_evento) r->su_evento(r->ctx_evento, &e);
        break;
    }
    case RT_M_PEZZO: case RT_M_CONFERMA:
        break;                                          // blocchi (brani, strumenti): solo fra regia ed espansioni
    default:
        r->scartati++;
        break;
    }
}
