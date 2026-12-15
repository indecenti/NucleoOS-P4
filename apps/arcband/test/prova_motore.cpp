// prova_motore.cpp - il motore del P4 (motore/am.cpp) contro una regia VERA di ARCADIA 32 (arc_band + arc_rete + arc_suono,
// come lo Studio), su una rete simulata (2-15 ms, picchi di 80 ms, 3% persi) con quarzi diversi (+50 / -35 ppm). La regia
// fa anche da ponte e da master: riceve gli 'AU' del P4 e li mescola (band::flusso::Ricevente) all'ora di rete giusta.
// Due giri con lo stesso brano e gli stessi comandi:
//   B: la regia da sola suona tutte le tracce (riferimento);
//   A: il P4 entra, riceve il brano, la regia gli da' 3 tracce (pad, arpeggio, melodia), il P4 le suona e le manda.
// Si controlla che il P4 abbia il brano e le tracce, che mandi ~80 pacchetti al secondo, che il master li usi, e che il
// suono arrivato dal P4 sia proprio la parte che manca alla regia: allineato (ritardo stimato per correlazione) e
// somigliante (segnale/rumore) alla differenza fra B e la regia di A senza il flusso.
//   g++ -O2 -std=gnu++17 -DSUONO_SENZA_RESID -I<arcadia32>/firmware/lib/{arc_rete,arc_suono,arc_band} -I../motore
//       prova_motore.cpp ../motore/am.cpp band.cpp arc_rete.cpp suono_*.cpp (meno suono_dac.cpp)
#include "band.h"
#include "flusso.h"
#include "arc_genera.h"
#include "am.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <vector>
#include <algorithm>

static int fallite = 0;
#define PROVA(c, ...) do { if (!(c)) { fallite++; printf("  FALLITA: "); } else printf("  ok: "); printf(__VA_ARGS__); printf("\n"); } while (0)

constexpr int FS = 32000;
constexpr int64_t LATENZA = 30000;                // della regia: dal blocco all'altoparlante
constexpr uint32_t IP_REGIA = 1, IP_P4 = 2, ID_REGIA = 0x100, ID_P4 = 0x5034AAAA;
constexpr uint16_t TRACCE_P4 = 0x70;
constexpr int64_t SUONA_T = 8000000, REG_DA = 12000000, REG_A = 24000000;

static uint32_t rnd;
static double caso() { rnd = rnd * 1664525u + 1013904223u; return (rnd >> 8) / 16777216.0; }
struct Pacchetto { int64_t quando; uint32_t a, da; std::vector<uint8_t> d; };
static std::vector<Pacchetto> rete_;
static int64_t T = 0;
static int64_t locR(int64_t t) { return 7000000 + (int64_t)llround(t * (1.0 + 50e-6)); }
static int64_t locP(int64_t t) { return 123456789 + (int64_t)llround(t * (1.0 - 35e-6)); }
static int64_t oraR = 0, oraP = 0;
static int64_t adessoR() { return oraR; }
static int64_t adessoP() { return oraP; }

static void metti(uint32_t da, uint32_t a, const uint8_t* p, int n) {
  if (caso() < 0.03) return;
  const int64_t r = caso() < 0.03 ? 80000 : 2000 + (int64_t)(caso() * caso() * 13000);
  rete_.push_back({T + r, a, da, std::vector<uint8_t>(p, p + n)});
}
static bool p4vivo = false;
static bool inviaR(void*, uint32_t ind, const uint8_t* p, int n) { if (p4vivo && (ind == 0 || ind == IP_P4)) metti(IP_REGIA, IP_P4, p, n); return true; }
static int inviaP(void*, uint32_t ind, const uint8_t* p, int n) { if (ind == 0 || ind == IP_REGIA) metti(IP_P4, IP_REGIA, p, n); return n; }

struct Regia {
  rete::Sessione s; band::Band band; suono::Motore m; suono::Brano b; band::flusso::Ricevente rx; double debito = 0;
  std::vector<float> pre, flusso;                 // mono, dalla prima registrazione: la regia (senza il flusso) e il flusso
};

static std::vector<float> grezzo;                 // il P4 prima della compressione, messo all'ora di rete (campioni dall'origine)
static int64_t origine = 0;                       // ora di rete del primo campione registrato della regia
static void ascolta(const int16_t* m, int n, int64_t oraNet) {
  if (!origine) return;
  const int64_t k0 = (oraNet - origine) * FS / 1000000;
  for (int i = 0; i < n; i++) { const int64_t k = k0 + i; if (k >= 0 && k < (int64_t)grezzo.size()) grezzo[(size_t)k] = m[i]; }
}

static void giro(bool conP4, Regia& R) {
  rnd = getenv("SEME") ? (uint32_t)atoi(getenv("SEME")) : 4242; rete_.clear(); T = 0; p4vivo = conP4;
  oraR = locR(0);
  suono::branoNuovo(R.b);
  if (getenv("BRANO")) {                         // un brano vero con la libreria dei campioni (la regia li ha; il P4 per nome)
    suono::cartellaCampioni = getenv("CAMPIONI");
    if (!suono::carica(R.b, getenv("BRANO"))) { printf("non carico %s\n", getenv("BRANO")); exit(1); }
    suono::cartellaCampioni = nullptr;
  } else {
  // un brano semplice e lineare (niente eco, riverbero ne' limitatore al lavoro): B - A e' esattamente cio' che manca alla
  // regia quando le tracce del P4 le suona il P4. 7 tracce, una famiglia di sintesi l'una, ritmi diversi
  static const uint8_t CHIP[7] = {suono::CH_FM, suono::CH_ORGANO, suono::CH_NES_QUADRA, suono::CH_AY, suono::CH_WAVETABLE, suono::CH_ANALOGICO, suono::CH_FM6};
  R.b.tracce = 7; R.b.righe = 64; R.b.bpm = 112; R.b.velocita = 6; R.b.nOrdine = 2; R.b.ordine[0] = 0; R.b.ordine[1] = 0;
  R.b.volume = 32; R.b.ecoMix = 0; R.b.rivMix = 0;
  for (int t = 0; t < 7; t++) {
    suono::strumentoPredefinito(R.b.str[t + 1], CHIP[t]);
    R.b.tr[t].vol = 40; R.b.tr[t].pan = 128; R.b.tr[t].eco = 0;
    if (!getenv("DENSO")) {                       // di serie: solo la traccia 4 (del P4), una nota isolata ogni 16 righe
      if (t == 4) for (int r = 0; r < 64; r += 16) { suono::Cella* c = suono::cella(R.b, 0, r, t, true); c->nota = 48; c->str = 5; c->vol = 0xC0;
        suono::Cella* f = suono::cella(R.b, 0, r + 2, t, true); f->nota = suono::NOTA_TAGLIO; }
      continue;
    }
    // note brevi con silenzi (taglio una riga dopo): attacchi netti, che gli inviluppi possono allineare
    const int passo = 3 + (t % 4);
    for (int r = t % 3; r + 1 < 64; r += passo) {
      suono::Cella* c = suono::cella(R.b, 0, r, t, true); c->nota = (uint8_t)(36 + t * 3 + (r * 5) % 12); c->str = (uint8_t)(t + 1); c->vol = 0xC0;
      suono::Cella* f = suono::cella(R.b, 0, r + 1, t, true); f->nota = suono::NOTA_TAGLIO;
    }
  }
  }
  R.m.oraMicro = adessoR;
  R.m.avvia(FS, true); R.m.brano(&R.b); R.m.frequenzaVera((float)FS);
  rete::Porta po; po.invia = inviaR;
  R.s.avvia(ID_REGIA, "studio", rete::CAP_SUONA | rete::CAP_GUIDA | rete::CAP_PSRAM | rete::CAP_PONTE | rete::CAP_HIFI, 9, po, oraR, 120);
  R.band.adesso = adessoR;
  R.band.qualitaUscita = band::QU_JACK_16BIT;
  R.band.avvia(&R.s, &R.m, &R.b, true, LATENZA, FS);
  R.band.autoBilancia = false;
  bool p4partito = false, assegnato = false, partito = false, nominato = false;
  static int16_t buf[2 * 128], fl[2 * 128];
  for (; T < REG_A; T += 1000) {
    oraR = locR(T); oraP = locP(T);
    std::sort(rete_.begin(), rete_.end(), [](const Pacchetto& a, const Pacchetto& b) { return a.quando > b.quando; });
    while (!rete_.empty() && rete_.back().quando <= T) {
      Pacchetto q = std::move(rete_.back()); rete_.pop_back();
      const uint8_t* d = q.d.data(); const int n = (int)q.d.size();
      if (q.a == IP_REGIA) {
        if (n >= 2 && d[0] == 'A' && d[1] == 'U') R.rx.ricevi(d, n);     // il ponte/master: subito al mescolatore
        else R.s.ricevi(d, n, q.da, oraR);
      } else if (p4vivo) am_ricevi(d, n, q.da, oraP, oraP);
    }
    if (conP4 && !p4partito && T >= 500000) { if (getenv("CAMPIONI")) am_cartella_campioni(getenv("CAMPIONI")); am_avvia(ID_P4, "P4 SUONO", 9, inviaP, nullptr, adessoP); am_ascolta(ascolta); p4partito = true; }
    if (conP4 && !origine && T >= REG_DA) { origine = R.s.oraRete(oraR + LATENZA - 128 * 1000000 / FS); grezzo.assign((size_t)((REG_A - REG_DA) * FS / 1000000), 0.f); }
    if (!nominato && T >= 4000000) { R.s.nomina(0, ID_REGIA, rete::MODO_UNA_USCITA); nominato = true; }
    if (conP4 && !assegnato && T >= 5000000) { R.band.assegna(ID_P4, getenv("TRACCE") ? (uint16_t)strtol(getenv("TRACCE"), nullptr, 0) : TRACCE_P4); assegnato = true; }
    if (!partito && T >= SUONA_T) { R.m.suona(0, 0); partito = true; }
    R.s.passo(oraR);
    if (T % 4000 == 0) R.band.passo(oraR);
    if (p4partito && am_filo() == 2) am_motore_passo(oraP);           // AM_FILO_MANUALE: il "thread" del motore, ogni ms
    if (p4partito && T % 30000 == 0) am_passo(oraP);                  // il loop dell'interfaccia del P4: ~33 volte al secondo
    if (p4partito && T % 1000000 == 0) { AmInfo x; am_info(&x); printf("  t %2lld s: tracce %04x errore %d us stato %s\n", (long long)(T / 1000000), x.tracce, x.errore_us, x.stato); }
    R.debito += FS * (1.0 + 50e-6) / 1000.0;
    while (R.debito >= 128) {
      R.m.genera(buf, 128);
      memset(fl, 0, sizeof fl);
      // il motore della regia ha letto oraR alla fine del blocco: il primo campione esce a oraR + LATENZA - 128 campioni
      R.rx.mescola(fl, 128, R.s.oraRete(oraR + LATENZA - 128 * 1000000 / FS));
      R.debito -= 128;
      if (T >= REG_DA)
        for (int i = 0; i < 128; i++) { R.pre.push_back((buf[2 * i] + buf[2 * i + 1]) * 0.5f); R.flusso.push_back((fl[2 * i] + fl[2 * i + 1]) * 0.5f); }
    }
  }
}

int main() {
  printf("Motore del P4 contro una regia vera (arc_band), rete simulata, quarzi +50/-35 ppm\n");
  Regia* B = new Regia(); giro(false, *B);
  Regia* A = new Regia(); giro(true, *A);

  AmInfo in; am_info(&in);
  printf("P4: %s | brano %d sincro %d tracce %04x | ponte %x master %x | blocchi %u ritardo %u saltati %u | AU %u persi qui %u\n",
         in.stato, in.brano_ok, in.sincro, in.tracce, in.ponte, in.master, in.blocchi, in.in_ritardo, in.saltati, in.au_mandati, in.au_buttati);
  PROVA(in.brano_ok, "il P4 ha il brano della regia");
  if (getenv("CAMPIONI")) { printf("strumenti a campioni pronti sul P4: %d\n", in.campioni); PROVA(in.campioni > 0, "il P4 ha caricato i campioni per nome dalla sua libreria"); }
  const uint16_t chieste = getenv("TRACCE") ? (uint16_t)strtol(getenv("TRACCE"), nullptr, 0) : TRACCE_P4;
  PROVA(in.tracce == chieste, "il P4 suona le tracce che gli da' la regia (%04x)", in.tracce);
  PROVA(in.ponte == ID_REGIA && in.master == ID_REGIA, "il P4 ha trovato il ponte e il master");
  // si manda solo mentre il brano suona, e solo col lettore a tempo da 2 s (protezione in am.cpp: niente 'AU' fuori tempo)
  const double sec = (REG_A - SUONA_T) / 1e6 - 2.0;
  PROVA(in.au_mandati > 70 * sec && in.au_buttati == 0, "il P4 manda il flusso: %u pacchetti in ~%.0f s (a tempo)", in.au_mandati, sec);
  PROVA(in.no_tempo < 80 * 4, "la protezione trattiene solo l'allineamento iniziale (%u blocchi fuori tempo)", in.no_tempo);
  // (il costo di ogni traccia, Motore::costoPct, sul PC non si misura: qui l'orologio del P4 e' simulato e fermo dentro
  // ogni passo. Sulla P4 lo dice il registro dell'app: "motore: ... costo")
  const band::flusso::Ricevente::Sorgente& so = A->rx.s[0];
  PROVA(so.id == ID_P4 && so.usati > 0, "il master usa il flusso del P4 (ricevuti %u, usati %u, coperti %u, rifiutati %u)", so.ricevuti, so.usati, so.coperti, so.rifiutati);

  // ---- il suono. Rf = B - (A senza flusso) = cio' che manca alla regia di A; F = il flusso arrivato al master; G = il P4
  // prima della compressione, messo all'ora di rete che dichiara. Due motori indipendenti non sono mai in fase al campione
  // (basta un decimo di ms fra le partenze delle note e le onde ricche di armoniche non si somigliano piu'): si confrontano
  // gli INVILUPPI (energia in finestre di 1 ms), cioe' quando partono e finiscono le note. Picco della correlazione su
  // +-200 ms = ritardo; valore del picco = quanto e' la stessa musica.
  const size_t n = std::min(std::min(A->pre.size(), B->pre.size()), std::min(A->flusso.size(), grezzo.size()));
  constexpr int W1 = FS / 1000;                   // 1 ms
  auto inv = [&](auto&& x) { std::vector<double> e(n / W1); for (size_t k = 0; k < e.size(); k++) { double a = 0; for (int i = 0; i < W1; i++) { const double v = x(k * W1 + i); a += v * v; } e[k] = sqrt(a / W1); } return e; };
  const std::vector<double> eR = inv([&](size_t i) { return (double)B->pre[i] - A->pre[i]; });
  const std::vector<double> eF = inv([&](size_t i) { return (double)A->flusso[i]; });
  const std::vector<double> eG = inv([&](size_t i) { return (double)grezzo[i]; });
  auto picco = [&](const std::vector<double>& a, const std::vector<double>& b, int& lag) {
    auto media = [](const std::vector<double>& v) { double m = 0; for (double x : v) m += x; return m / v.size(); };
    const double ma = media(a), mb = media(b); double best = -2; lag = 0;
    for (int L = -200; L <= 200; L++) {
      double ab = 0, aa = 0, bb = 0;
      for (size_t k = 300; k + 300 < a.size(); k++) { const double x = a[k] - ma, y = b[k + L] - mb; ab += x * y; aa += x * x; bb += y * y; }
      const double c = ab / sqrt(aa * bb + 1e-9); if (c > best) { best = c; lag = L; }
    }
    return best;
  };
  int lagF = 0, lagG = 0; const double cF = picco(eR, eF, lagF), cG = picco(eR, eG, lagG);
  double eRt = 0, eFt = 0; for (size_t k = 0; k < eR.size(); k++) { eRt += eR[k] * eR[k]; eFt += eF[k] * eF[k]; }
  printf("suono: %.1f s; livello della parte del P4 %.0f, del flusso %.0f\n", n / (double)FS, sqrt(eRt / eR.size()), sqrt(eFt / eF.size()));
  printf("inviluppi: flusso contro parte mancante %.3f a %+d ms; P4 grezzo contro parte mancante %.3f a %+d ms\n", cF, lagF, cG, lagG);
  const bool denso = getenv("DENSO") != nullptr;
  PROVA(eRt > 1e3 * eR.size() && eFt > 1e3 * eF.size(), "le tracce del P4 suonano e il flusso porta suono");
  PROVA(sqrt(eFt / eRt) > 0.7 && sqrt(eFt / eRt) < 1.4, "il flusso ha il livello giusto (%.2f)", sqrt(eFt / eRt));
  if (denso) {
    // piu' tracce sovrapposte: la correlazione degli inviluppi misura la somiglianza, non il ritardo fine
    PROVA(cF > 0.8, "il flusso e' la musica di quelle tracce (inviluppi: %.3f)", cF);
  } else {
    // note isolate: l'attacco di ogni nota al master (flusso) contro lo stesso attacco nella regia sola, al campione
    auto attacchi = [&](auto&& x) { std::vector<long> v; long zitto = 0; for (size_t i = 0; i < n; i++) { const double a = fabs(x(i)); if (a > 300) { if (zitto > 640) v.push_back((long)i); zitto = 0; } else zitto++; } return v; };
    const auto aB = attacchi([&](size_t i) { return (double)B->pre[i]; });
    const auto aF = attacchi([&](size_t i) { return (double)A->flusso[i]; });
    printf("attacchi (campioni del flusso meno quelli della regia sola):");
    long peggio = 0, peggioFine = 0;
    for (size_t k = 0; k < aB.size() && k < aF.size(); k++) {
      const long d = aF[k] - aB[k]; printf(" %+ld", d);
      if (labs(d) > peggio) peggio = labs(d);
      if (k + 3 >= aB.size() && labs(d) > peggioFine) peggioFine = labs(d);
    }
    printf("\n");
    PROVA(aB.size() >= 5 && aF.size() == aB.size(), "una nota del flusso per ogni nota della regia (%zu e %zu)", aF.size(), aB.size());
    // margini misurati su 6 semi della rete (SEME=1,7,99,2024,31337,777): attacchi a regime entro 2,4 ms, in convergenza
    // fino a 5,7 ms. Vengono dall'orologio di rete, non dal lettore del P4 (che suona e marca con la stessa ora): quando
    // l'orologio corregge lo scarto, l'inseguitore del lettore lo assorbe in ~2 s e il Mandante liscia l'ora dei pacchetti
    // in ~3 s (err/256 a blocco): per un attimo i due non coincidono
    PROVA(cF > 0.95 && lagF >= -2 && lagF <= 2, "gli inviluppi coincidono (%.3f a %+d ms)", cF, lagF);
    PROVA(peggio <= 192, "ogni attacco entro 6 ms (peggiore %.2f ms, mentre l'inseguitore converge)", peggio * 1000.0 / FS);
    // a regime il margine e' quello dell'orologio di rete (il P4 chiede l'ora al ponte su una rete con 2-15 ms casuali):
    // il lettore del P4 resta entro ~0,2 ms dalla regia (errore dell'inseguitore), l'ora dei pacchetti entro ~1-2 ms
    PROVA(peggioFine <= 80, "a regime ogni attacco entro 2,5 ms (ultimi tre: peggiore %.2f ms)", peggioFine * 1000.0 / FS);
  }
  printf(fallite ? "\nFALLITE: %d\n" : "\ntutto bene\n", fallite);
  return fallite ? 1 : 0;
}
