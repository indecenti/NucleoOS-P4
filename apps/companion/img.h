// img.h - immagini dei tasti: base64, PNG (con il suo inflate) e RGB grezzo, con limiti stretti. Codice nostro, dalle
// specifiche PNG (W3C), RFC 1950 e RFC 1951. Modulo puro.
#pragma once
#include <stdint.h>
#define IMG_LATO 256                   // piu' grande non si accetta: la piu' grande che chiediamo e' 246
extern uint32_t img_rgb[IMG_LATO * IMG_LATO];     // 0x00RRGGBB, righe di *w pixel
int img_base64(char *b, int n);        // sul posto; byte scritti o -1
int img_png(uint8_t *p, int n, int *w, int *h);   // sovrascrive p; 1 = ok, il risultato sta in img_rgb
int img_grezza(const uint8_t *p, int n, int *w, int *h);   // RGB quadrata, il lato si ricava dai byte
void img_scala(uint16_t *o, int lato, int w, int h);       // img_rgb -> lato x lato RGB565
