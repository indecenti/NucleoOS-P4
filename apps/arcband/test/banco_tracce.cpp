// banco_tracce.cpp - costo di ogni traccia di un brano quando e' l'UNICA propria (le altre suonate altrove, come la P4
// in band), con la catena del master del brano e senza (fx[], eco, riverbero spenti): la differenza e' la parte fissa.
// Nativo sul PC: contano i rapporti fra tracce (una traccia FM contro una a campioni). Uso: banco_tracce brano.ars [blocchi]
#include "arc_suono.h"
#include <cstdio>
#include <cstdlib>
#include <ctime>
using namespace suono;
static int64_t us() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000; }
static Brano B;
static int64_t misura(uint16_t mie, bool senzaMaster, int blocchi) {
  static int16_t buf[400];
  Brano C = B;
  if (senzaMaster) { for (int k = 0; k < POSTI_EFFETTI; k++) C.fx[k].tipo = FX_NESSUNO; C.ecoMix = 0; C.rivMix = 0; }
  Motore m; if (!m.avvia(32000)) return -1;
  m.brano(&C); m.altrove = (uint16_t)~mie; m.suona();
  for (int b = 0; b < 8; b++) m.genera(buf, 400);
  const int64_t t0 = us();
  for (int b = 0; b < blocchi; b++) m.genera(buf, 400);
  return (us() - t0) * 1000 / blocchi;
}
int main(int argc, char** argv) {
  if (argc < 2 || !carica(B, argv[1])) { printf("uso: banco_tracce brano.ars [blocchi]\n"); return 1; }
  const int blocchi = argc > 2 ? atoi(argv[2]) : 2000;
  printf("%s: %d tracce, %d blocchi da 400 campioni (%.1f s di brano), ns per blocco\n", argv[1], B.tracce, blocchi, blocchi * 0.0125);
  printf("a vuoto: %lld\n", (long long)misura(0, false, blocchi));
  for (int t = 0; t < B.tracce; t++) {
    const Strumento& s = B.str[B.tr[t].vol ? 0 : 0]; (void)s;
    printf("traccia %2d sola: %7lld con master | %7lld senza master\n", t + 1, (long long)misura((uint16_t)(1u << t), false, blocchi),
           (long long)misura((uint16_t)(1u << t), true, blocchi));
  }
  const uint16_t combo[] = {0x0406, 0x0007, 0x0400, 0x0048, 0x07FF};
  for (uint16_t c : combo)
    printf("tracce %04x: %7lld con master | %7lld senza master\n", c, (long long)misura(c, false, blocchi), (long long)misura(c, true, blocchi));
  return 0;
}
