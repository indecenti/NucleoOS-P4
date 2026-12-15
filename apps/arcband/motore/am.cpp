// am.cpp - il motore audio di ARCADIA Band sul P4 (vedi am.h e AUDIO.md). Solo colla: tutto il lavoro lo fa il codice di
// ARCADIA 32. Il P4 non ha un DAC che chiede campioni al suo ritmo: il ritmo lo da' l'orologio. Il blocco k "esce dal
// motore" all'ora locale t0 + k * 12,5 ms e all'altoparlante del master all'ora di rete oraRete(t_k + latenza), dove la
// latenza e' l'anticipo del flusso (il P4 non ha altoparlante: niente parte calibrata). Il loop dell'interfaccia gira ogni
// ~30 ms, quindi ogni passo fa i 2-3 blocchi maturati; l'anticipo di 150 ms copre questo ritardo e la rete.
//
// Con AM_FILO (firmware con i thread delle app, ABI 21) il motore gira in un thread suo, sul secondo core: quel thread fa
// solo i blocchi (genera + Mandante) e mette gli 'AU' in una coda a un produttore e un consumatore; il thread principale
// (interfaccia e rete) tiene sessione e Band e svuota la coda verso il ponte. Il thread del motore non chiama nessuna nv_*
// (NucleoOS le permette solo al thread principale dell'app). Fra i due passano solo: la coda dei comandi del Motore (fatta
// per il "task dell'audio" delle schede ESP32), posBattiti, oraRete (seqlock in arc_rete), g_prossimo e g_ora_motore
// (atomici). AM_FILO_MANUALE: niente pthread, il passo del motore lo chiama chi prova (am_motore_passo, tempo simulato).
#include <algorithm>
#include <cstdio>
#include "am.h"
#include "band.h"
#include "flusso.h"
#include <string.h>
#include <atomic>
#if defined(AM_FILO) && !defined(AM_FILO_MANUALE)
#include <pthread.h>
#include <time.h>
#endif

namespace {

constexpr uint32_t FS = 32000;
constexpr int BLOCCO = band::flusso::CAMPIONI;                       // 400 campioni = un pacchetto 'AU'
constexpr int64_t BLOCCO_US = (int64_t)BLOCCO * 1000000 / FS;        // 12500 us
// Indietro si RECUPERA (si fanno tutti i blocchi arretrati): saltarli farebbe perdere tempo al lettore, e l'inseguitore
// della Band lo rincorre al 4% (secondi). I pacchetti arretrati arrivano tardi e il master li scarta, ma il lettore resta
// giusto. Oltre 1 s (Wi-Fi o app ferma) si salta: la regia fa rientrare il P4 (partenza di rientro)
constexpr int64_t INDIETRO_MAX_US = 1000000;
// AVANTI: i blocchi si fanno fino a 20 ms prima della loro ora (il blocco ha comunque la sua ora: il contenuto non cambia, e
// la Band vede come "adesso" il prossimo blocco). Sulla scheda un disegno dell'interfaccia blocca il ciclo fino a ~70 ms:
// senza scorta il pacchetto partiva quando meta' dell'anticipo era gia' passata. Non di piu': la coda del master tiene
// 200 ms (16 pacchetti) e l'anticipo e' gia' 150 ms
#ifdef AM_FILO
constexpr int64_t AVANTI_US = 5000;     // col thread suo il motore non aspetta i disegni: basta poco
#else
constexpr int64_t AVANTI_US = 20000;
#endif

rete::Sessione S;
band::Band Bd;
suono::Motore M;
suono::Brano Br;
band::flusso::Mandante F;
// Anticipo del flusso della P4: 400 ms invece dei 150 di serie. Il Wi-Fi della P4 (attraverso il C6) ha picchi rari ma
// lunghi (centinaia di ms): il master dimensiona la coda di questa sorgente su anticipo + 60 ms (Mandante::anticipoDecimi
// nel pacchetto 'AU'). Nel brano non si sente (tutto e' a tempo di rete); si sente solo nella risposta ai comandi dal vivo
// delle tracce della P4.
constexpr int64_t ANTICIPO_P4_US = 800000;   // prova "Wi-Fi debole": 400 ms lasciava ~1% di buchi coperti
am_invia_fn g_invia = nullptr;
void *g_ctx = nullptr;
int64_t (*g_adesso)() = nullptr;
// Un'ora a 64 bit letta da un thread e scritta da un altro, SENZA atomiche a 64 bit: sul P4 (RISC-V a 32 bit) wamrc le
// trasforma in chiamate __atomic_load_8 / __atomic_store_8 che il runtime di NucleoOS non ha (l'app.aot veniva rifiutato).
// Seqlock con un contatore a 32 bit (come oraRete in arc_rete): dispari = scrittura in corso, chi legge riprova.
struct Ora64 {
    std::atomic<uint32_t> seq{0};
    volatile uint32_t lo = 0, hi = 0;
    void store(int64_t x, std::memory_order = std::memory_order_seq_cst) {
        const uint32_t s = seq.load(std::memory_order_relaxed);
        seq.store(s + 1, std::memory_order_relaxed); std::atomic_thread_fence(std::memory_order_release);
        lo = (uint32_t)(uint64_t)x; hi = (uint32_t)((uint64_t)x >> 32);
        std::atomic_thread_fence(std::memory_order_release); seq.store(s + 2, std::memory_order_relaxed);
    }
    int64_t load(std::memory_order = std::memory_order_seq_cst) const {
        for (;;) {
            const uint32_t a = seq.load(std::memory_order_acquire);
            const uint32_t l = lo, h = hi;
            std::atomic_thread_fence(std::memory_order_acquire);
            if (!(a & 1) && seq.load(std::memory_order_relaxed) == a) return (int64_t)((uint64_t)h << 32 | l);
        }
    }
    Ora64 &operator=(int64_t x) { store(x); return *this; }
};
Ora64 g_ora_motore;                     // l'ora del blocco che il motore sta facendo (oraMicro)
Ora64 g_prossimo;                       // ora locale di uscita dal motore del prossimo blocco
uint32_t g_ponte = 0, g_ponte_ip = 0;
uint32_t g_blocchi = 0, g_ritardo = 0, g_saltati = 0;
int64_t g_calcolo_us = 0, g_finestra = 0; int32_t g_max_us = 0, g_max_ora = 0;
std::atomic<uint8_t> g_carico{0};       // % del tempo vero passato a fare blocchi (il core del motore, col thread)
// % del core che i blocchi costano DAVVERO: il 25esimo percentile delle durate dell'ultimo secondo x i blocchi fatti.
// Il tempo vero conta anche le interruzioni (compiti SDIO e lwIP a priorita' 23 e 18, che col Wi-Fi in difficolta' lavorano
// molto) e gonfiava la scala del costo fino a 7,9; il tempo di CPU del thread non c'e' (WASI CLOCK_THREAD_CPUTIME_ID ->
// clock_gettime di ESP-IDF, solo REALTIME e MONOTONIC). Un'interruzione allunga solo qualche blocco: il percentile basso no.
std::atomic<uint8_t> g_carico_cpu{0};
uint16_t g_durate[128]; int g_ndurate = 0;
std::atomic<bool> g_avviato{false};
int g_carico_giro = -1;
char g_cartella_brani[96] = "";         // i brani gia' pronti, per impronta (am_cartella_brani): niente trasferimento
char g_cartella[96] = "";               // la libreria dei campioni (am_cartella_campioni); vuota = nessuna                 // dall'app (am_carico_giro); -1 = non detto: motore + 30
void (*g_ascolta)(const int16_t *, int, int64_t) = nullptr;

// EV_CARICO DOPPIO: una seconda copia identica (stesso numero di sequenza: la regia scarta il doppione) 100 ms dopo. Col
// Wi-Fi debole della P4 un EV_CARICO perso ogni tanto bastava, insieme agli altri, a farla dare per sparita (6 s) e a farle
// togliere le tracce. Intestazione 'AR': A R ver tipo gruppo flags id(4) seq(2), poi l'evento: a(4) tipoEvento(1) ...
struct CopiaCarico { uint8_t p[rete::PACCHETTO_MAX]; int n; uint32_t ind; int64_t quando; } g_copia_carico;
std::atomic<uint32_t> g_copie_carico{0};
bool porta(void *, uint32_t ind, const uint8_t *p, int n) {
    if (n > 16 && n <= rete::PACCHETTO_MAX && p[0] == 'A' && p[1] == 'R' && p[3] == 6 /* M_EVENTO in arc_rete.cpp (ANNUNCIO 1 ... EVENTO 6) */ && p[16] == band::EV_CARICO) {
        memcpy(g_copia_carico.p, p, (size_t)n); g_copia_carico.n = n; g_copia_carico.ind = ind;
        g_copia_carico.quando = (g_adesso ? g_adesso() : 0) + 100000;
    }
    return g_invia && g_invia(g_ctx, ind, p, n) > 0;
}
static void copia_carico(int64_t ora) {
    if (g_copia_carico.n && ora >= g_copia_carico.quando) {
        if (g_invia) g_invia(g_ctx, g_copia_carico.ind, g_copia_carico.p, g_copia_carico.n);
        g_copia_carico.n = 0; g_copie_carico++;
    }
}
#ifdef AM_FILO
// la coda degli 'AU' fra il thread del motore (produttore) e il thread principale (consumatore, nv_net_send)
constexpr int CODA_AU = 32;
struct CodaAU { uint8_t p[CODA_AU][band::flusso::PACCHETTO]; uint16_t n[CODA_AU]; std::atomic<uint32_t> testa{0}, coda{0}; uint32_t piena = 0; };
CodaAU g_au;
int (*g_au_manda)(uint32_t, const uint8_t *, int) = nullptr;
int (*g_au_prova)(void) = nullptr;
std::atomic<int> g_au_diretto{0};       // 0 = da provare, 1 = il thread del motore manda da se', -1 = coda
// perche' un 'AU' non parte (registro, "motore flusso"): ponte sconosciuto, sendto < 0 (di solito ENOMEM di lwIP: coda
// verso il Wi-Fi piena), sendto == 0
std::atomic<uint32_t> g_no_ponte{0}, g_no_send{0}, g_no_zero{0}, g_no_pausa{0};
// PRIORITA' ai messaggi della band: quando un messaggio di controllo (EV_CARICO, orologio, conferme dei blocchi) non parte,
// il thread principale ferma gli 'AU' per 50 ms (am_au_pausa); quando un 'AU' non parte, si aspettano 25 ms invece di
// ritentare a raffica. Gli 'AU' fermi restano nei SOSPESI del Mandante, che butta il piu' vecchio: si perde un 'AU' vecchio,
// mai un EV_CARICO (senza EV_CARICO per 6 s la regia toglie le tracce: VIVA_US).
std::atomic<uint32_t> g_au_pausa_ms{0};
// PROTEZIONE: niente 'AU' finche' il lettore non e' a tempo con la regia (|errore| < 100 ms da almeno 2 s), stop subito se
// l'errore supera l'anticipo. Un lettore fuori tempo suona una traccia che intanto la regia suona da se' (per lei la P4 e'
// "ferma" sopra gli 80 ms, LT_FERMO, e la tiene fuori da altrove): stessa traccia due volte e il master che copre i buchi
// (l'utente sentiva gracchiare). Calcolato dal thread principale (controlla_tempo), letto dal thread del motore.
std::atomic<bool> g_au_a_tempo{false};
std::atomic<uint32_t> g_no_tempo{0};
static inline uint32_t ora_ms() { return g_adesso ? (uint32_t)(g_adesso() / 1000) : 0; }
// GRAPPOLI 'AM' (il ponte li accetta: 'A','M',conteggio, poi per ogni pacchetto [lunghezza u8][pacchetto 'AU' intero]; le
// copie le scarta lui per (id, ora)). Col Wi-Fi debole della P4 (-84 dBm, 5-10% di perdite in aria) ogni 3 'AU' nuovi
// (37,5 ms) parte UN datagramma con quei 3 e i 3 del grappolo prima come riserva: 6 x 243 + 3 = 1461 byte <= 1472. Meta'
// dei datagrammi di prima e ogni 'AU' viaggia due volte. Solo dal thread del motore.
constexpr int GR_N = 3;
struct Grappolo { uint8_t p[GR_N][band::flusso::PACCHETTO]; uint8_t n[GR_N]; int k; uint32_t primo_ms; };
Grappolo g_gr_nuovi, g_gr_prec;
std::atomic<uint32_t> g_grappoli{0};
bool g_usa_grappoli = true;
static int manda_grappolo(uint32_t ip) {
    uint8_t d[1472]; int pos = 3, cnt = 0;
    const Grappolo *gs[2] = {&g_gr_nuovi, &g_gr_prec};
    for (const Grappolo *g : gs)
        for (int i = 0; i < g->k; i++) {
            if (pos + 1 + g->n[i] > (int)sizeof d) break;
            d[pos++] = g->n[i]; memcpy(d + pos, g->p[i], g->n[i]); pos += g->n[i]; cnt++;
        }
    d[0] = 'A'; d[1] = 'M'; d[2] = (uint8_t)cnt;
    const int r = g_au_manda(ip, d, pos);
    g_gr_prec = g_gr_nuovi; g_gr_nuovi.k = 0;
    if (r > 0) g_grappoli++;
    return r;
}
bool spedisci_au(const uint8_t *p, int n) {
    if (g_au_diretto.load(std::memory_order_relaxed) > 0 && g_usa_grappoli) {
        const uint32_t ip = g_ponte_ip;
        if (!ip) { g_no_ponte++; return false; }
        if (n > band::flusso::PACCHETTO) return false;
        const uint32_t adesso = ora_ms();
        if (g_gr_nuovi.k && adesso - g_gr_nuovi.primo_ms > 60) g_gr_nuovi.k = 0;   // fermi da troppo: vecchi, via
        if (!g_gr_nuovi.k) g_gr_nuovi.primo_ms = adesso;
        memcpy(g_gr_nuovi.p[g_gr_nuovi.k], p, (size_t)n); g_gr_nuovi.n[g_gr_nuovi.k] = (uint8_t)n; g_gr_nuovi.k++;
        if (g_gr_nuovi.k < GR_N) return true;          // accodato: parte col prossimo
        if ((int32_t)(adesso - g_au_pausa_ms.load(std::memory_order_relaxed)) < 0) { g_no_pausa++; g_gr_prec = g_gr_nuovi; g_gr_nuovi.k = 0; return true; }
        const int r = manda_grappolo(ip);
        if (r < 0) { g_no_send++; g_au_pausa_ms = adesso + 25; } else if (r == 0) g_no_zero++;
        return true;                                    // anche se non e' partito: viaggia come riserva col prossimo
    }
    if (g_au_diretto.load(std::memory_order_relaxed) > 0) {
        const uint32_t ip = g_ponte_ip;                 // scritto dal thread principale (cerca_ponte): un intero a 32 bit
        if (!ip) { g_no_ponte++; return false; }
        const uint32_t adesso = ora_ms();
        if ((int32_t)(adesso - g_au_pausa_ms.load(std::memory_order_relaxed)) < 0) { g_no_pausa++; return false; }
        const int r = g_au_manda(ip, p, n);
        if (r < 0) { g_no_send++; g_au_pausa_ms = adesso + 25; } else if (r == 0) g_no_zero++;
        return r > 0;
    }
    const uint32_t t = g_au.testa.load(std::memory_order_relaxed);
    if (n > band::flusso::PACCHETTO || t - g_au.coda.load(std::memory_order_acquire) >= (uint32_t)CODA_AU) { g_au.piena++; return false; }
    memcpy(g_au.p[t % CODA_AU], p, (size_t)n); g_au.n[t % CODA_AU] = (uint16_t)n;
    g_au.testa.store(t + 1, std::memory_order_release);
    return true;
}
void svuota_au() {
    uint32_t c = g_au.coda.load(std::memory_order_relaxed);
    while (c != g_au.testa.load(std::memory_order_acquire)) {
        if (g_ponte_ip && g_invia) g_invia(g_ctx, g_ponte_ip, g_au.p[c % CODA_AU], g_au.n[c % CODA_AU]);
        g_au.coda.store(++c, std::memory_order_release);
    }
}
#else
bool spedisci_au(const uint8_t *p, int n) { return g_ponte_ip && g_invia && g_invia(g_ctx, g_ponte_ip, p, n) > 0; }
#endif
int64_t ora_motore() { return g_ora_motore.load(std::memory_order_relaxed); }
// l'orologio delle misure del motore (costo di ogni traccia, Motore::costoPct, letto dal bilanciatore della regia):
// costoPct conta in cicli di un ESP32 a 240 MHz (240 milioni = un core); qui us x 240 = la frazione di un core del P4
//
// Il costo della voce sottostima la traccia vera (misurato col brano trance: 5-6% dichiarato a traccia, ~20% vero: il
// mescolatore, gli effetti e la codifica ADPCM del Mandante non stanno nella voce). L'orologio delle misure si scala di
// g_scala_costo = (carico del motore - carico a vuoto) / costo della voce, ricalcolato ogni secondo (carico_alla_regia):
// cosi' costoPct, e quindi EV_CARICO, dichiarano il costo vero. Il cambio di scala si applica a pezzi (base + tempo dal
// cambio): le misure in corso (differenze di orologio) non saltano. Lo legge solo il thread del motore (M.genera).
std::atomic<uint32_t> g_scala_costo{256};               // x256
std::atomic<uint8_t> g_vuoto{16}, g_pieno{0};
uint32_t orologio_p4() {
    if (!g_adesso) return 0;
    static int64_t t_base = 0; static uint64_t c_base = 0; static uint32_t scala = 256;
    const int64_t t = g_adesso();
    const uint32_t v = g_scala_costo.load(std::memory_order_relaxed);
    if (v != scala) { c_base += (uint64_t)(t - t_base) * 240u * scala / 256u; t_base = t; scala = v; }
    return (uint32_t)(c_base + (uint64_t)(t - t_base) * 240u * scala / 256u);
}
// l'"adesso" della Band: l'ora del prossimo blocco del motore. La Band calcola dove far partire il lettore "al prossimo
// blocco" con adesso() + latenza; i blocchi pero' si fanno a scatti (ogni giro del loop, ~30 ms) e il prossimo puo' essere
// indietro rispetto all'ora vera: con l'ora vera la partenza sbaglierebbe di qualche ms e l'inseguitore ci metterebbe secondi
int64_t adesso_band() { const int64_t p = g_prossimo.load(std::memory_order_relaxed); return p ? p : (g_adesso ? g_adesso() : 0); }

void cerca_ponte() {                    // gli 'AU' vanno all'IP del nodo CAP_PONTE (da cui arrivano i suoi pacchetti)
    g_ponte = 0; g_ponte_ip = 0;
    for (int i = 0; i < S.nodi(); i++) {
        const rete::Nodo *x = S.nodo(i);
        if (x && (x->capacita & rete::CAP_PONTE) && x->indirizzo) { g_ponte = x->id; g_ponte_ip = x->indirizzo; return; }
    }
}

int suono_passo(int64_t ora) {
    int fatti = 0;
    int64_t prossimo = g_prossimo.load(std::memory_order_relaxed);
    if (!prossimo || ora - prossimo > INDIETRO_MAX_US) {             // all'avvio, o troppo indietro: si riparte da adesso
        if (prossimo) g_saltati += (uint32_t)((ora - prossimo) / BLOCCO_US);
        g_prossimo = prossimo = ora;
    }
    static int16_t buf[BLOCCO];
    // senza regia una Band espansione suona TUTTO da sola (per le schede con altoparlante): il P4 non ne ha, quindi si
    // sta fermi (il lettore riparte con la partenza di rientro quando la regia torna)
    if (!Bd.idRegia()) { g_prossimo = ora + BLOCCO_US; return 0; }
    while ((prossimo = g_prossimo.load(std::memory_order_relaxed)) <= ora + AVANTI_US) {
        if (ora - prossimo > ANTICIPO_P4_US / 2) g_ritardo++;                // meta' dell'anticipo gia' consumata
        const int64_t t0 = g_adesso ? g_adesso() : ora;
        // il motore legge oraMicro alla FINE del blocco (posBattiti: il campione dopo l'ultimo), la Band ci somma la latenza:
        // quindi l'ora del motore e' la fine del blocco, e il primo campione esce a prossimo + latenza
        g_ora_motore = prossimo + BLOCCO_US;
        M.genera(buf, BLOCCO);
        // le tracce non nostre le tace il motore (Band); senza tracce nostre non si manda niente
        const int64_t oraNet = S.oraRete(prossimo + Bd.latenza());
        // si manda solo con l'ora di rete (senza, l'ora dei pacchetti sarebbe sbagliata di secondi), col brano e mentre suona
        if (Bd.mie() && S.sincronizzato() && Bd.branoPronto() && M.suonando()) {
            if (g_au_a_tempo.load(std::memory_order_relaxed)) F.bloccoMono(buf, BLOCCO, oraNet, FS);
            else g_no_tempo++;
        }
        if (g_ascolta) g_ascolta(buf, BLOCCO, oraNet);
        g_blocchi++; fatti++;
        g_prossimo = prossimo + BLOCCO_US;
        const int64_t dt = (g_adesso ? g_adesso() : ora) - t0;
        g_calcolo_us += dt;
        if (dt > g_max_us) g_max_us = (int32_t)dt;
        if (g_ndurate < 128) g_durate[g_ndurate++] = (uint16_t)(dt > 65535 ? 65535 : dt);
    }
    if (ora - g_finestra >= 1000000) {                                 // ogni secondo: il carico del motore
        const int64_t w = g_finestra ? ora - g_finestra : 1000000;
        g_carico = (uint8_t)(g_calcolo_us * 100 / w > 100 ? 100 : g_calcolo_us * 100 / w);
        if (g_ndurate) {
            std::sort(g_durate, g_durate + g_ndurate);
            const int64_t p25 = g_durate[g_ndurate / 4], c = p25 * g_ndurate * 100 / w;
            g_carico_cpu = (uint8_t)(c > 100 ? 100 : c);
        } else g_carico_cpu = 0;
        g_ndurate = 0;
        g_max_ora = g_max_us; g_max_us = 0; g_calcolo_us = 0; g_finestra = ora;
    }
    return fatti;
}

// dal thread principale, ogni secondo: il carico per il bilanciatore della regia. Un core solo: il core intero (motore,
// interfaccia, rete; senza misura motore + 30). Col thread: il peggiore fra il core del motore e il giro dell'app
int64_t g_carico_t = 0;
void controlla_tempo(int64_t ora) {
    static int64_t a_tempo_da = 0;
    const float e = Bd.ins.errore < 0 ? -Bd.ins.errore : Bd.ins.errore;   // secondi
    const bool suona = Bd.mie() && Bd.branoPronto() && M.suonando();
    if (!suona || e * 1e6f > (float)ANTICIPO_P4_US) { g_au_a_tempo = false; a_tempo_da = 0; return; }
    if (e < 0.1f) {
        if (!a_tempo_da) a_tempo_da = ora;
        if (ora - a_tempo_da >= 2000000) g_au_a_tempo = true;
    } else a_tempo_da = 0;                              // fra 100 ms e l'anticipo: chi manda continua, chi aspetta aspetta
}

void carico_alla_regia(int64_t ora) {
    if (ora - g_carico_t < 1000000) return;
    g_carico_t = ora;
    const int m = g_carico.load(std::memory_order_relaxed);
#ifdef AM_FILO
    // col thread il motore ha il suo core e manda gli 'AU' da se': conta solo lui (tempo vero, interruzioni comprese).
    // Il ciclo dell'app al 100% e' per lo piu' il caricamento dei campioni, una volta sola: non deve far dichiarare la P4
    // piena (lo faceva per decine di secondi dopo ogni brano nuovo)
    int tot = m;
#else
    int tot = g_carico_giro >= 0 ? g_carico_giro : m + 30;
    if (tot < m) tot = m;
#endif
    // il costo vero delle tracce: (motore - a vuoto) / costo della voce dichiarato
    // il vuoto solo dopo 5 s di fila senza tracce (subito dopo una rimozione il motore e' ancora carico: code delle voci,
    // misura sull'ultimo secondo; senza attesa era salito da 27 a 46%), e scende piu' in fretta di quanto salga
    const uint32_t mie = Bd.mie();
    const int mc = g_carico_cpu.load(std::memory_order_relaxed);   // costo vero (senza le interruzioni della rete)
    static int64_t senza_da = 0;
    if (!mie) {
        if (!senza_da) senza_da = ora;
        if (Bd.branoPronto() && ora - senza_da >= 5000000) {
            const int v = g_vuoto.load();
            g_vuoto = (uint8_t)(mc < v ? (v + mc) / 2 : (v * 7 + mc) / 8);
        }
    } else {
        senza_da = 0;
        int somma = 0; for (int t = 0; t < suono::TRACCE; t++) if (mie >> t & 1) somma += M.costoPct(t);   // 1/200 di core, gia' scalato
        const uint32_t k = g_scala_costo.load();
        const int grezzo = (int)((uint32_t)somma * 256u / k), vero = (mc - g_vuoto.load()) * 2;
        if (grezzo >= 4 && vero > 0) {
            uint32_t kn = (uint32_t)vero * 256u / (uint32_t)grezzo;
            kn = kn < 256 ? 256 : kn > 1536 ? 1536 : kn;   // tetto 6: rete di sicurezza
            g_scala_costo = (k * 3 + kn) / 4;
        }
    }
    // protezione: oltre l'85% si dichiara pieno (100%): il bilanciatore non da' altro e la regia rende subito le tracce
    // chieste col telecomando; si torna al vero sotto il 75%. (Al 75% due tracce del brano trance gia' lo facevano
    // scattare; l'arresto dell'app si e' visto al 92-98%, coi blocchi a 18 ms; a 76% i blocchi erano 11 ms.)
    if (tot > 85) g_pieno = 1; else if (tot < 75) g_pieno = 0;
    Bd.caricoLocale((uint8_t)(g_pieno.load() ? 100 : tot > 100 ? 100 : tot), 0);
}

#if defined(AM_FILO) && !defined(AM_FILO_MANUALE)
pthread_t g_filo;
std::atomic<bool> g_filo_vivo{false};
void *filo(void *) {
    // la prova si fa da QUESTO thread: col firmware che non passa i dati dell'app ai thread le nv_* rispondono "niente"
    g_au_diretto = (g_au_manda && g_au_prova && g_au_prova()) ? 1 : -1;
    while (g_filo_vivo.load()) {
        const int fatti = am_motore_passo(g_adesso());
        if (!fatti) { timespec d = {0, 1000000}; nanosleep(&d, nullptr); }   // il prossimo blocco fra al piu' 12,5 ms
    }
    return nullptr;
}
void filo_ferma() { if (g_filo_vivo.exchange(false)) pthread_join(g_filo, nullptr); }
bool filo_avvia() { if (g_filo_vivo.load()) return true; g_filo_vivo = true; if (pthread_create(&g_filo, nullptr, filo, nullptr)) { g_filo_vivo = false; return false; } return true; }
#else
void filo_ferma() {}
bool filo_avvia() { return true; }
#endif

}  // namespace

extern "C" int am_avvia(uint32_t id, const char *nome, uint8_t gruppo, am_invia_fn invia, void *ctx, int64_t (*adesso)(void)) {
    g_invia = invia; g_ctx = ctx; g_adesso = adesso;
    const int64_t ora = adesso();
    filo_ferma();                                       // il thread del motore non tocca Band e sessione mentre si cambiano
    if (g_avviato) { S.lascia(ora); Bd.ferma(); g_avviato = false; }   // di nuovo (cambio di gruppo): il motore resta
    static bool motore = false;
    if (!motore) {
        suono::branoNuovo(Br);
        M.oraMicro = ora_motore;
        M.orologio = orologio_p4;
        if (!M.avvia(FS)) return 0;
        M.brano(&Br); M.frequenzaVera((float)FS);
        motore = true;
    }
    rete::Porta po; po.invia = porta; po.ctx = nullptr;
    S.avvia(id, nome, rete::CAP_SUONA | rete::CAP_CALCOLA | rete::CAP_PSRAM, gruppo, po, ora, 120);
    Bd.adesso = adesso_band;
    Bd.qualitaUscita = band::QU_NESSUNA;                // niente jack: il suono esce dal master
    Bd.tieniVecchioBrano = true;
    Bd.cartellaCampioni = g_cartella[0] ? g_cartella : nullptr;
    Bd.cartellaBrani = g_cartella_brani[0] ? g_cartella_brani : nullptr;   // <cartella>/<impronta>.ars: il brano senza rete   // i campioni dalla libreria locale: sulla rete solo i nomi                        // c'e' memoria: si suona il vecchio finche' il nuovo non e' tutto qui
    Bd.avvia(&S, &M, &Br, false, 0, FS);
    Bd.impostaAnticipo(ANTICIPO_P4_US);                 // chi manda il flusso suona prima
    F.id = id; F.spedisci = spedisci_au;
    F.anticipoDecimi = (uint8_t)(ANTICIPO_P4_US / 100000);   // lo dichiara al master: coda di anticipo + 60 ms
    // niente copie (Mandante::copiaDopo = 0): sul Wi-Fi della P4 la copia 200 ms dopo recuperava i persi (unici da 57 a
    // 75/s su 80) ma raddoppiava l'aria (ping persi dall'11 al 20%) senza calare i buchi, che sono ritardi oltre il
    // secondo, non perdite (A/B del 15/12/2026)
    F.copiaDopo = 0;
    g_prossimo = 0; g_finestra = 0;
    g_avviato = true;
    if (!filo_avvia()) { g_avviato = false; return 0; }
    return 1;
}

// un passo del motore: i blocchi maturati (col thread lo chiama il thread del motore; senza, am_passo)
extern "C" int am_motore_passo(int64_t ora) { return g_avviato.load() ? suono_passo(ora) : 0; }

extern "C" void am_ricevi(const uint8_t *p, int n, uint32_t ip, int64_t ora_arrivo, int64_t adesso) {
    if (!g_avviato || n < 12 || p[0] != 'A' || p[1] != 'R') return;
    S.ricevi(p, n, ip, ora_arrivo, adesso);
}

extern "C" void am_passo(int64_t ora) {
    if (!g_avviato) return;
    S.passo(ora);
    cerca_ponte();
    if (g_ponte && S.fonteOra() != g_ponte) S.chiediOraA(g_ponte);   // l'ora dal ponte: un passaggio Wi-Fi invece di due
#ifdef AM_FILO
    Bd.passo(ora);
    svuota_au();                                        // gli 'AU' fatti dal thread del motore, al ponte
#else
    suono_passo(ora);                                   // prima i blocchi maturati: la Band vede il motore aggiornato
    Bd.passo(ora);
#endif
    controlla_tempo(ora);
    carico_alla_regia(ora);
    copia_carico(ora);
}

extern "C" void am_au_pausa(uint32_t ms) {
    const uint32_t fino = ora_ms() + ms;
    if ((int32_t)(fino - g_au_pausa_ms.load()) > 0) g_au_pausa_ms = fino;
}

extern "C" uint32_t am_scala_costo(void) { return g_scala_costo.load(); }
extern "C" void am_imposta_scala_costo(uint32_t scala) {
    if (scala >= 256) g_scala_costo = scala > 1536 ? 1536 : scala;
}

extern "C" void am_chiedi_tracce(uint32_t maschera) {
    if (g_avviato) Bd.telecomando(band::TC_TRACCE, (uint16_t)maschera);
}

extern "C" void am_info(AmInfo *o) {
    memset(o, 0, sizeof *o);
    if (!g_avviato) { o->stato = "spento"; return; }
    o->filo = am_filo();
#ifdef AM_FILO
    o->au_diretto = g_au_diretto.load() > 0;
#endif
    o->id = S.id(); o->regia = Bd.idRegia(); o->ponte = g_ponte; o->ponte_ip = g_ponte_ip; o->master = Bd.masterUscita();
    o->tracce = Bd.mie(); o->brano_ok = Bd.branoPronto(); o->sincro = S.sincronizzato(); o->carico = g_carico;
    o->blocchi = g_blocchi; o->in_ritardo = g_ritardo; o->saltati = g_saltati;
    o->au_mandati = F.pacchetti; o->au_rimandati = F.falliti; o->au_buttati = F.buttati; o->max_blocco_us = g_max_ora;
    o->stato = Bd.stato();
    o->errore_us = (int32_t)(Bd.ins.errore * 1e6f);
    o->carico_giro = (uint8_t)(g_carico_giro >= 0 ? g_carico_giro : 0);
    int c = 0; for (int t = 0; t < suono::TRACCE; t++) if (Bd.mie() >> t & 1) c += M.costoPct(t);
    o->costo = (uint8_t)(c > 255 ? 255 : c);
    o->campioni = (uint8_t)__builtin_popcountll(Bd.pcmPronti());
    o->scala_costo = (uint16_t)g_scala_costo.load(); o->vuoto = g_vuoto.load(); o->pieno = g_pieno.load();
    o->carico_cpu = g_carico_cpu.load();
    o->no_ponte = g_no_ponte.load(); o->no_send = g_no_send.load(); o->no_zero = g_no_zero.load();
    o->no_pausa = g_no_pausa.load();
    o->brani_locali = Bd.braniLocali; o->provato_locale = Bd.provatoLocale;
    o->no_tempo = g_no_tempo.load(); o->a_tempo = g_au_a_tempo.load();
    o->grappoli = g_grappoli.load();
}

extern "C" void am_au_diretto(int (*manda)(uint32_t, const uint8_t *, int), int (*prova)(void)) {
#ifdef AM_FILO
    g_au_manda = manda; g_au_prova = prova;
#else
    (void)manda; (void)prova;
#endif
}

extern "C" void am_cartella_campioni(const char *cartella) {
    strncpy(g_cartella, cartella ? cartella : "", sizeof g_cartella - 1); g_cartella[sizeof g_cartella - 1] = 0;
}

extern "C" long am_prova_file(const char *percorso) {
    FILE *f = fopen(percorso, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END); const long n = ftell(f); fclose(f);
    return n;
}

extern "C" void am_cartella_brani(const char *cartella) {
    strncpy(g_cartella_brani, cartella ? cartella : "", sizeof g_cartella_brani - 1);
    g_cartella_brani[sizeof g_cartella_brani - 1] = 0;
}

extern "C" int am_filo(void) {
#if defined(AM_FILO) && !defined(AM_FILO_MANUALE)
    return 1;
#elif defined(AM_FILO)
    return 2;
#else
    return 0;
#endif
}

extern "C" void am_carico_giro(int pct) { g_carico_giro = pct < 0 ? 0 : pct > 100 ? 100 : pct; }

extern "C" void am_ascolta(void (*f)(const int16_t *, int, int64_t)) { g_ascolta = f; }

extern "C" void am_lascia(int64_t ora) { filo_ferma(); if (g_avviato) { S.lascia(ora); g_avviato = false; } }

extern "C" int32_t am_misura(int64_t (*adesso)(void)) {
    // una traccia FM a 4 operatori con note fitte, in un motore a parte (poi liberato): us per blocco da 400 campioni
    suono::Brano &b = *new suono::Brano(); suono::Motore &m = *new suono::Motore();
    suono::branoNuovo(b);
    b.tracce = 1; b.righe = 64; b.bpm = 150; b.velocita = 3; b.nOrdine = 1; b.ordine[0] = 0;
    suono::strumentoPredefinito(b.str[1], suono::CH_FM);
    for (int r = 0; r < 64; r += 2) { suono::Cella *c = suono::cella(b, 0, r, 0, true); c->nota = (uint8_t)(40 + (r & 7)); c->str = 1; c->vol = 0xFF; }
    m.ecoMaxMs = 50;                                    // solo per misurare: niente linee lunghe
    int32_t r = -1;
    if (m.avvia(FS)) {
        m.brano(&b); m.suona();
        static int16_t buf[BLOCCO];
        m.genera(buf, BLOCCO);
        const int64_t t0 = adesso();
        for (int i = 0; i < 8; i++) m.genera(buf, BLOCCO);
        r = (int32_t)((adesso() - t0) / 8);
        m.ferma();
    }
    delete &m; suono::branoLibera(b); delete &b;
    return r;
}
