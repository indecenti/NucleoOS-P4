// banco_motore.cpp - quanto costa il motore VERO di ARCADIA 32 (arc_suono, compilato senza toccarlo) dove gira: sul PC
// nativo, sul PC in WASI (node) e sul P4 (app WASI, interpretata o AOT). Per ogni chip: TRACCE tracce con note fitte
// (una ogni due righe, come prova_tetto_chip.cpp di ARCADIA 32), blocchi da 400 campioni a 32 kHz (= un pacchetto 'AU',
// 12,5 ms di suono). Stampa i microsecondi per blocco per traccia e quante tracce di quel chip starebbero nell'80% di un core.
//   argomenti facoltativi: tracce blocchi   (di serie 4 e 25)
#include "arc_suono.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
using namespace suono;

static int64_t us() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000; }

static const char* const NOMI[CH_N] = {
  "nessuno", "SID", "GB quadra", "GB onda", "GB rumore", "NES quadra", "NES triangolo", "NES rumore", "PSG quadra",
  "PSG rumore", "AY", "FM4", "PCM", "wavetable", "analogico", "granulare", "batteria", "corda", "supersaw", "FM6",
  "organo", "macro", "voce", "POKEY", "TIA", "modale", "fiato", "fase" };

static Brano B;
static void brano(uint8_t chip, int tracce) {
  branoLibera(B); branoNuovo(B);
  B.tracce = (uint8_t)tracce; B.righe = 64; B.bpm = 150; B.velocita = 3; B.nOrdine = 1; B.ordine[0] = 0;
  strumentoPredefinito(B.str[1], chip);
  for (int t = 0; t < tracce; t++) {
    for (int r = t & 1; r < 64; r += 2) { Cella* c = cella(B, 0, r, t, true); c->nota = (uint8_t)(30 + t * 2 + (r & 7)); c->str = 1; c->vol = 0xFF; }
    B.tr[t].vol = 48;
  }
}

static int64_t misura(int chip, int tracce, int blocchi) {
  static int16_t buf[400];
  brano((uint8_t)chip, tracce);
  Motore m; if (!m.avvia(32000)) return -1;
  m.brano(&B); m.suona();
  m.genera(buf, 400);                                       // il primo blocco fa partire le note
  const int64_t t0 = us();
  for (int b = 0; b < blocchi; b++) m.genera(buf, 400);
  return (us() - t0) / blocchi;                             // us per blocco
}

int main(int argc, char** argv) {
  // per ogni chip: 1 traccia e 8 tracce -> costo di una traccia in piu' e costo fisso (catena master: eco, riverbero,
  // limitatore). Tracce che stanno nell'80% di un core (10000 us ogni 12500 us di suono) = (10000 - fisso) / traccia
  const int blocchi = argc > 1 ? atoi(argv[1]) : 20;
  printf("banco del motore: 1 e 8 tracce per chip, %d blocchi da 400 campioni (12500 us di suono l'uno)\n", blocchi);
  int64_t fissoTot = 0; int nf = 0;
  for (int chip = CH_SID; chip < CH_N; chip++) {
    if (chip == CH_PCM || chip == CH_GRANULARE) continue;   // servono campioni caricati
    const int64_t u1 = misura(chip, 1, blocchi), u8 = misura(chip, 8, blocchi);
    const int64_t traccia = (u8 - u1) / 7, fisso = u1 - traccia;
    fissoTot += fisso; nf++;
    const int64_t stanno = traccia > 0 ? (10000 - fisso) / traccia : 999;
    printf("%-14s %5lld us/blocco a traccia (fisso %lld)  -> %3lld tracce all'80%% di un core\n", NOMI[chip], (long long)traccia, (long long)fisso, (long long)stanno);
  }
  printf("costo fisso medio (catena master): %lld us a blocco\n", (long long)(fissoTot / nf));
#if defined(__wasm__)
  printf("memoria lineare: %u KB (un motore con eco e riverbero, piu' il brano)\n", (unsigned)(__builtin_wasm_memory_size(0) * 64));
#endif
  return 0;
}
