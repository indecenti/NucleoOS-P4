// banco_vuoto.cpp - costo del motore A VUOTO (tutte le tracce suonate altrove, come la P4 senza tracce) per ogni brano:
// effetti del brano come sono, poi senza la catena del master (fx[]), poi senza eco e riverbero. Nativo sul PC: contano i rapporti.
#include "arc_suono.h"
#include <cstdio>
#include <cstdlib>
#include <ctime>
using namespace suono;
static int64_t us() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000; }
static Brano B;
static int64_t misura(int modo, int blocchi, uint16_t altrove = 0xFFFF) {
  static int16_t buf[400];
  Brano C = B;                                 // copia superficiale: si cambiano solo i campi del master
  if (modo >= 1) for (int k = 0; k < POSTI_EFFETTI; k++) C.fx[k].tipo = FX_NESSUNO;
  if (modo >= 2) { C.ecoMix = 0; C.rivMix = 0; }
  Motore m; if (!m.avvia(32000)) return -1;
  m.brano(&C); m.altrove = altrove; m.suona();
  for (int b = 0; b < 4; b++) m.genera(buf, 400);
  const int64_t t0 = us();
  for (int b = 0; b < blocchi; b++) m.genera(buf, 400);
  return (us() - t0) * 1000 / blocchi;         // ns per blocco
}
int main(int argc, char** argv) {
  for (int i = 1; i < argc; i++) {
    branoNuovo(B);
    if (!carica(B, argv[i])) { printf("%s: non carico\n", argv[i]); continue; }
    char fx[64] = ""; int o = 0;
    for (int k = 0; k < POSTI_EFFETTI; k++) if (B.fx[k].tipo) o += snprintf(fx + o, sizeof fx - o, "%d/%d ", B.fx[k].tipo, B.fx[k].mix);
    const int64_t a = misura(0, 400), b = misura(1, 400), c = misura(2, 400);
    const int64_t t1 = misura(0, 400, (uint16_t)~1u), t2 = misura(0, 400, (uint16_t)~3u);   // 1 e 2 tracce proprie (1 e 1-2)
    const char* n = argv[i]; for (const char* p = n; *p; p++) if (*p == '/' || *p == '\\') n = p + 1;
    printf("%-28s tr %2d eco %3d riv %3d fx[%-12s] vuoto %6lld | senza fx %6lld | senza fx/eco/riv %6lld | 1 traccia %6lld | 2 tracce %6lld ns\n",
           n, B.tracce, B.ecoMix, B.rivMix, fx, (long long)a, (long long)b, (long long)c, (long long)t1, (long long)t2);
  }
  return 0;
}
