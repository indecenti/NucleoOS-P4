// regia_pc.cpp - una regia VERA di ARCADIA 32 (arc_band + arc_rete + arc_suono) sul PC, che fa anche da ponte e da master:
// per provare il motore del P4 sulla rete di casa senza toccare la band vera (gruppo diverso, di serie 9). E' una DLL: la
// rete la fa regia_pc.py (Python, gia' lasciato passare dal firewall), qui solo la logica.
//   g++ -O2 -std=gnu++17 -shared -DSUONO_SENZA_RESID -I<lib>/arc_rete -I<lib>/arc_suono -I<lib>/arc_band regia_pc.cpp
//       <lib>/arc_band/band.cpp <lib>/arc_rete/arc_rete.cpp <lib>/arc_suono/suono_*.cpp (meno suono_dac) -o regia_pc.dll
// La regia: brano generato (synthwave, seme fisso), nomina se stessa uscita in modo "un'uscita sola", da' al primo nodo
// che si annuncia CAP_CALCOLA le tracce `tracce` e fa partire il brano quando quel nodo ha il brano. Mescola gli 'AU' col
// flusso::Ricevente all'ora di rete giusta e misura: pacchetti, margine fra arrivo e uscita, coperti, rifiutati.
#include "band.h"
#include "flusso.h"
#include "arc_genera.h"
#include <stdio.h>
#include <string.h>

#define ESPORTA extern "C" __declspec(dllexport)

namespace {
constexpr uint32_t FS = 32000;
constexpr int64_t LATENZA = 30000;
rete::Sessione S; band::Band Bd; suono::Motore M; suono::Brano Br; band::flusso::Ricevente Rx;
bool (*g_manda)(uint32_t ip, const uint8_t* p, int n) = nullptr;
int64_t g_ora = 0;
int64_t adesso() { return g_ora; }
uint32_t g_p4 = 0; uint16_t g_tracce = 0x70; bool g_assegnato = false, g_partito = false; uint32_t g_ridate = 0; bool g_auto = false;
int64_t g_debito_t = 0;
// misure
uint32_t au = 0, au_tardi = 0; int64_t margine_min = 1 << 30, margine_somma = 0;
// a regime: dal 15esimo secondo dopo il primo 'AU' (prima il P4 puo' ancora tenere l'orologio della regia di prima)
int64_t au_primo = 0; uint32_t r_au = 0, r_tardi = 0; int64_t r_min = 1 << 30, r_somma = 0;
FILE* g_wav = nullptr; uint32_t g_wav_n = 0;
bool porta(void*, uint32_t ind, const uint8_t* p, int n) { return g_manda && g_manda(ind, p, n); }
void wav_testa(FILE* f, uint32_t n) {
  const uint32_t dati = n * 2, tot = 36 + dati, fs = FS, br = FS * 2; const uint16_t a = 1, c = 1, b = 2, bit = 16; const uint32_t f16 = 16;
  fseek(f, 0, SEEK_SET);
  fwrite("RIFF", 1, 4, f); fwrite(&tot, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f); fwrite(&f16, 4, 1, f); fwrite(&a, 2, 1, f);
  fwrite(&c, 2, 1, f); fwrite(&fs, 4, 1, f); fwrite(&br, 4, 1, f); fwrite(&b, 2, 1, f); fwrite(&bit, 2, 1, f); fwrite("data", 1, 4, f); fwrite(&dati, 4, 1, f);
}
}  // namespace

// un brano vero (.ars) con la libreria dei campioni della regia, invece di quello generato. Prima di regia_avvia
const char* g_brano = nullptr; const char* g_cartella = nullptr;
ESPORTA void regia_brano(const char* ars, const char* cartella) { g_brano = ars && *ars ? ars : nullptr; g_cartella = cartella && *cartella ? cartella : nullptr; }

ESPORTA int regia_avvia(uint32_t id, int gruppo, uint32_t tracce, int64_t ora, bool (*manda)(uint32_t, const uint8_t*, int), const char* wav) {
  g_manda = manda; g_ora = ora; g_tracce = (uint16_t)tracce;
  suono::branoNuovo(Br);
  if (g_brano) {
    suono::cartellaCampioni = g_cartella;                  // come lo Studio: i campioni dalla sua SD
    if (!suono::carica(Br, g_brano)) return 0;
    suono::cartellaCampioni = nullptr;
  } else {
    suono::ParamGenera p = {}; p.seme = 31337; p.genere = suono::GG_SYNTHWAVE; p.umore = 255; p.energia = 3; p.tonica = 255; p.durata = 1;
    p.versione = suono::VERSIONE_GENERA;
    suono::generaBrano(Br, p);
  }
  M.oraMicro = adesso;
  if (!M.avvia(FS, true)) return 0;
  M.brano(&Br); M.frequenzaVera((float)FS);
  rete::Porta po; po.invia = porta;
  S.avvia(id, "PC REGIA", rete::CAP_SUONA | rete::CAP_GUIDA | rete::CAP_PSRAM | rete::CAP_PONTE | rete::CAP_HIFI, (uint8_t)gruppo, po, ora, 120);
  Bd.adesso = adesso; Bd.qualitaUscita = band::QU_JACK_16BIT;
  Bd.avvia(&S, &M, &Br, true, LATENZA, FS);
  Bd.autoBilancia = false;
  g_debito_t = ora;
  if (wav && *wav) { g_wav = fopen(wav, "wb"); if (g_wav) wav_testa(g_wav, 0); }
  return 1;
}

// il bilanciatore automatico della Band (come lo Studio) al posto delle tracce fisse
ESPORTA void regia_auto(int si) { g_auto = si != 0; Bd.autoBilancia = g_auto; }

// un datagramma arrivato: 'AU' al mescolatore (come il ponte, subito), 'AR' alla sessione
ESPORTA void regia_ricevi(const uint8_t* p, int n, uint32_t ip, int64_t ora) {
  g_ora = ora;
  if (n >= 20 && p[0] == 'A' && p[1] == 'U') {
    int64_t quando; memcpy(&quando, p + 10, 8);
    const int64_t m = quando - S.oraRete(ora);          // quanto prima dell'uscita e' arrivato
    au++; margine_somma += m; if (m < margine_min) margine_min = m; if (m < 0) au_tardi++;
    if (!au_primo) au_primo = ora;
    if (ora - au_primo > 15000000) { r_au++; r_somma += m; if (m < r_min) r_min = m; if (m < 0) r_tardi++; }
    Rx.ricevi(p, n);
    return;
  }
  S.ricevi(p, n, ip, ora);
}

// nel ciclo: sessione, band, regia automatica e audio (blocchi da 128 campioni fino ad adesso)
ESPORTA void regia_passo(int64_t ora) {
  g_ora = ora;
  S.passo(ora);
  Bd.passo(ora);
  if (!g_p4) for (int i = 0; i < S.nodi(); i++) { const rete::Nodo* x = S.nodo(i); if (x && (x->capacita & rete::CAP_CALCOLA)) g_p4 = x->id; }
  if (g_p4 && !g_assegnato && ora > 0) { S.nomina(0, S.id(), rete::MODO_UNA_USCITA); if (!g_auto) Bd.assegna(g_p4, g_tracce); g_assegnato = true; }
  // dato per perso (6 s senza il suo carico) e poi tornato: gli si ridanno le tracce, come farebbe il bilanciatore
  if (g_assegnato && !g_auto && g_tracce && !Bd.assegnate(g_p4))
    for (int i = 0; i < Bd.espansioni(); i++) { const band::Espansione* e = Bd.espansione(i); if (e->id == g_p4 && e->branoOk) { Bd.assegna(g_p4, g_tracce); g_ridate++; } }
  if (g_assegnato && !g_partito)
    for (int i = 0; i < Bd.espansioni(); i++) { const band::Espansione* e = Bd.espansione(i); if (e->id == g_p4 && e->branoOk) { M.suona(0, 0); g_partito = true; } }
  static int16_t buf[2 * 128], fl[2 * 128];
  while (ora - g_debito_t >= 4000) {                     // 128 campioni = 4 ms
    g_debito_t += 4000;
    g_ora = g_debito_t;
    M.genera(buf, 128);
    memset(fl, 0, sizeof fl);
    Rx.mescola(fl, 128, S.oraRete(g_debito_t + LATENZA - 4000));   // ora del primo campione del blocco
    if (g_wav && g_partito) { int16_t mono[128]; for (int i = 0; i < 128; i++) mono[i] = (int16_t)((fl[2 * i] + fl[2 * i + 1]) / 2); fwrite(mono, 2, 128, g_wav); g_wav_n += 128; }
  }
  g_ora = ora;
}

// le tracce del P4 cambiate dall'ultima chiamata (per una riga subito)
ESPORTA int regia_cambio() {
  static uint32_t prima = 0xFFFFFFFFu;
  uint32_t ora = 0; for (int i = 0; i < Bd.espansioni(); i++) if (Bd.espansione(i)->id == g_p4) ora = Bd.espansione(i)->tracceOra | (Bd.espansione(i)->branoOk ? 0x10000 : 0);
  if (ora == prima) return 0;
  prima = ora; return 1;
}

// una riga di misure (testo)
ESPORTA void regia_misure(char* out, int cap) {
  const band::Espansione* e = nullptr;
  for (int i = 0; i < Bd.espansioni(); i++) if (Bd.espansione(i)->id == g_p4) e = Bd.espansione(i);
  const band::flusso::Ricevente::Sorgente& so = Rx.s[0];
  snprintf(out, cap, "p4 %x tracce %04x (assegnate %04x) brano %d suona %d sentito %lld ms fa | AU %u tardi %u margine min %lld ms medio %lld ms | a regime AU %u tardi %u margine min %lld medio %lld ms | mescolatore: usati %u coperti %u rifiutati %u ricevuti %u doppioni %u sovrascritti %u tardi %u | P4 carico %d%% costo %d %d %d campioni %llx | ridate %u %s| orologio: sincro %d capo %x",
           g_p4, e ? e->tracceOra : 0, Bd.assegnate(g_p4), e ? e->branoOk : 0, M.suonando(), (long long)(e && e->visto > 0 ? (g_ora - e->visto) / 1000 : -1), au, au_tardi, (long long)(au ? margine_min / 1000 : 0),
           (long long)(au ? margine_somma / au / 1000 : 0), r_au, r_tardi, (long long)(r_au ? r_min / 1000 : 0), (long long)(r_au ? r_somma / r_au / 1000 : 0), so.usati, so.coperti, so.rifiutati, so.ricevuti, so.doppioni, so.sovrascritti, so.tardi, e ? e->carico : -1, e ? e->costo[4] : -1,
           e ? e->costo[5] : -1, e ? e->costo[6] : -1, (unsigned long long)(e ? e->pcmOk : 0), g_ridate, g_auto ? Bd.diagBil : "", S.sincronizzato(), S.idCapo());
}

ESPORTA void regia_ferma(int64_t ora) {
  g_ora = ora;
  M.stop();
  S.lascia(ora);
  if (g_wav) { wav_testa(g_wav, g_wav_n); fclose(g_wav); g_wav = nullptr; }
}
