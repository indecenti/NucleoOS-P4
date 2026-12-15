// genera_vettori.cpp - vettori di prova scritti dall'arc_rete VERO di ARCADIA 32 (C++), per test/conformita.py.
//
// Cinque sessioni arc_rete (un capo, uno "Studio", un "Cardputer", un "PONTE" e una in un altro gruppo) in una rete finta
// senza perdite: annunci, domande e risposte dell'orologio (anche rivolte al ponte: il Cardputer chiede l'ora a lui, con
// Sessione::chiediOraA), cambio di tempo, partenza e fermata, nomina, eventi a tutti e a uno solo (anche ripetuti:
// doppioni), un blocco affidabile (pezzi e conferme), gruppi diversi, addio. Ogni pacchetto esce come una riga JSON nel formato di
// strumenti/rete_ascolta.py --registra: {"t", "mittente", "tipo", "gruppo", "hex"}.
//
//   g++ -O1 -std=c++17 -I <arcadia32>/firmware/lib/arc_rete apps/arcband/test/genera_vettori.cpp
//       <arcadia32>/firmware/lib/arc_rete/arc_rete.cpp -o genera_vettori && genera_vettori > test/vettori/arc_rete_pc.jsonl
// (test/conformita.py --rigenera lo fa da solo se trova il repository arcadia32 accanto)
#include <cstdio>
#include <cstring>
#include <vector>
#include "arc_rete.h"

struct Pacchetto { int da; std::vector<uint8_t> b; uint32_t a; };
static std::vector<Pacchetto> coda;
static int64_t T = 1000000;

static bool invia(void* ctx, uint32_t ind, const uint8_t* p, int n) {
  coda.push_back({(int)(intptr_t)ctx, std::vector<uint8_t>(p, p + n), ind});
  return true;
}
static void stampa(const std::vector<uint8_t>& b) {
  if (b.size() < 12) return;
  const uint32_t m = b[6] | b[7] << 8 | b[8] << 16 | (uint32_t)b[9] << 24;
  printf("{\"t\": %.4f, \"mittente\": \"%08x\", \"tipo\": %d, \"gruppo\": %d, \"hex\": \"", T / 1e6, m, b[3], b[4]);
  for (uint8_t x : b) printf("%02x", x);
  printf("\"}\n");
}

int main() {
  constexpr int N = 5;
  static rete::Sessione s[N];
  const uint32_t id[N] = {0x10000001, 0x2000beef, 0x3000cafe, 0x40000004, 0x5000b0b0};
  const char* nome[N] = {"CAPO", "STUDIO", "CARDPUTER", "ALTRO GRUPPO", "PONTE"};
  const uint8_t cap[N] = {rete::CAP_GUIDA | rete::CAP_SUONA, rete::CAP_SUONA | rete::CAP_SCHERMO | rete::CAP_GUIDA | rete::CAP_PSRAM,
                          rete::CAP_COMANDA | rete::CAP_SCHERMO | rete::CAP_GUIDA, rete::CAP_SUONA, (uint8_t)(rete::CAP_GUIDA | 64)};
  for (int i = 0; i < N; i++) {
    rete::Porta p; p.invia = invia; p.ctx = (void*)(intptr_t)i;
    s[i].avvia(id[i], nome[i], cap[i], i == 3 ? 7 : 0, p, T + i * 1000, 120.0f + i);
  }
  s[2].chiediOraA(id[4]);                              // il Cardputer chiede l'ora al ponte (DOMANDA con "a chi")
  static uint8_t blocco[300], dentro[300];
  for (int i = 0; i < 300; i++) blocco[i] = (uint8_t)(i * 7 + 3);
  s[2].suBloccoInizio = [](void*, uint32_t, uint8_t, uint32_t n) -> uint8_t* { return n <= sizeof dentro ? dentro : nullptr; };
  // 8 secondi di band, a passi di 2 ms; a certi istanti succede qualcosa
  for (int k = 0; k < 4000; k++) {
    T += 2000;
    for (int i = 0; i < N; i++) s[i].passo(T);
    if (k == 1500) s[1].impostaBpm(138.0f, T);
    if (k == 1700) s[1].avviaTrasporto(T, 4);
    if (k == 1800) { const uint8_t d[28] = {1, 2, 3, 4, 138, 42, 8, 0xd0, 0, 4, 0, 0x60, 0, 200, 180, 160, 140, 120, 100, 80, 60, 40, 20, 10, 5, 1, 0, 0};
                     s[1].manda(0, 73, -1, d, 28, 1); }                                        // EV_STATO a tutti
    if (k == 1850) { const uint8_t d[3] = {5, 3, 0}; s[2].manda(id[1], 72, -1, d, 3, 3); }     // EV_TELECOMANDO alla regia, 3 copie
    if (k == 1900) { const uint8_t d[12] = {1, 2, 3, 4, 2, 0, 3, 0, 255, 1, 3, 0}; s[2].manda(id[1], 77, -1, d, 12, 2); }
    if (k == 1950) { const uint8_t d[4] = {9, 9, 9, 9}; s[1].manda(id[2], 66, 4500000, d, 4, 1); }   // a un nodo preciso, con battito
    if (k == 2000) s[2].nomina(id[2], id[1], 1);
    if (k == 2100) s[1].spedisci(id[2], 1, blocco, sizeof blocco);
    if (k == 2600) s[1].fermaTrasporto(T);
    if (k == 3000) { const uint8_t d[24] = {0, 1, 7, 0, 2, 0, 9, 0, 1, 0, 'E', 'c', 'o', 0}; s[1].manda(0, 78, -1, d, 24, 1); }   // EV_CATALOGO
    if (k == 3900) s[2].lascia(T);
    // la rete: ogni pacchetto arriva a tutti (broadcast) o al destinatario; si stampa una volta sola
    std::vector<Pacchetto> q; q.swap(coda);
    for (auto& p : q) {
      stampa(p.b);
      for (int i = 0; i < N; i++) if (i != p.da && (!p.a || p.a == id[i])) s[i].ricevi(p.b.data(), (int)p.b.size(), id[p.da], T + 300);
    }
  }
  fprintf(stderr, "blocco arrivato %s, capo %08x, fonte dell'ora del Cardputer %08x, linea gen %u\n",
          memcmp(blocco, dentro, sizeof blocco) ? "NO" : "uguale", s[2].idCapo(), s[2].fonteOra(), s[2].linea().gen);
  return 0;
}
