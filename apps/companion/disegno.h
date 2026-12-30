// disegno.h - una tavola in memoria per comporre un pezzo di schermo con bordi morbidi e copiarlo in un colpo solo.
// Le coordinate sono sempre quelle dello schermo: tavola(x, y, w, h, fondo) ... mostra().
#pragma once
#include <stdint.h>
#include "font.h"
#define RGB(r, g, b) ((uint32_t)(r) << 16 | (uint32_t)(g) << 8 | (uint32_t)(b))
#define TAVOLA_PX (1024 * 300)
void tavola(int x, int y, int w, int h, uint32_t fondo);
void mostra(void);
void riquadro(int x, int y, int w, int h, int r, uint32_t c);              // pieno, angoli tondi
void bordo(int x, int y, int w, int h, int r, int s, uint32_t c);          // solo contorno, spesso s
void disco(int cx, int cy, int r, uint32_t c);
void quadro(int x, int y, int lato, int r, const uint16_t *px, int parti);  // immagine, luce = parti/256
int  larga(const char *s, int f);
int  scritta(int x, int y, const char *s, int f, uint32_t c);              // y = alto della riga; ritorna la larghezza
void scritta_entro(int x, int y, const char *s, int f, uint32_t c, int max);   // con i puntini se non ci sta
int  scritta_su(int x, int y, int max, int righe, const char *s, int f, uint32_t c);   // va a capo; ritorna le righe
int  impagina(const char *s, int f, int max, int (*inizi)[2], int cap);    // righe {inizio, lunghezza}; -1 = parola troppo larga
void scritta_n(int x, int y, const char *s, int n, int f, uint32_t c);
int  larga_n(const char *s, int n, int f);
void icona(int x, int y, int i, uint32_t c);
int  icona_lato(int i);
