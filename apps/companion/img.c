// img.c - vedi img.h.
#include "img.h"
#include <string.h>

uint32_t img_rgb[IMG_LATO * IMG_LATO];
static uint8_t g_scan[IMG_LATO * (1 + IMG_LATO * 4)];      // righe PNG non compresse, con il byte del filtro

int img_base64(char *b, int n) {
    static signed char T[256];
    if (!T['B']) {
        memset(T, -1, sizeof T);
        for (int i = 0; i < 64; i++) T[(unsigned char)"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"[i]] = (signed char)i;
    }
    const unsigned char *s = (const unsigned char *)b;
    unsigned char *o = (unsigned char *)b;
    while (n > 0 && s[n - 1] == '=') n--;
    int i = 0, m = 0;
    for (; i + 4 <= n; i += 4) {
        const int a = T[s[i]], c = T[s[i + 1]], d = T[s[i + 2]], e = T[s[i + 3]];
        if ((a | c | d | e) < 0) return -1;
        const uint32_t v = (uint32_t)a << 18 | (uint32_t)c << 12 | (uint32_t)d << 6 | (uint32_t)e;
        o[m++] = (unsigned char)(v >> 16); o[m++] = (unsigned char)(v >> 8); o[m++] = (unsigned char)v;
    }
    if (n - i == 1) return -1;
    if (n - i >= 2) {
        const int a = T[s[i]], c = T[s[i + 1]], d = n - i == 3 ? T[s[i + 2]] : 0;
        if ((a | c | d) < 0) return -1;
        const int due = n - i == 3;
        o[m++] = (unsigned char)(a << 2 | c >> 4);
        if (due) o[m++] = (unsigned char)(c << 4 | d >> 2);
    }
    return m;
}

// ---- inflate -------------------------------------------------------------------------------------
#define RAPIDI 9
typedef struct { uint16_t rapida[1 << RAPIDI]; uint16_t conta[16], simbolo[288]; } Huff;   // rapida: simbolo << 4 | lunghezza
typedef struct { const uint8_t *p; int n, i, bit; uint32_t b; int finito; } Bit;

static void riempi(Bit *z) {
    while (z->bit <= 24) {
        uint32_t c = 0;
        if (z->i < z->n) c = z->p[z->i++];
        else if (++z->finito > 8) return;                      // oltre la fine: zeri, ma solo pochi
        z->b |= c << z->bit; z->bit += 8;
    }
}
static uint32_t prendi(Bit *z, int k) {
    if (!k) return 0;
    if (z->bit < k) riempi(z);
    if (z->bit < k) return 0;
    const uint32_t v = z->b & ((1u << k) - 1);
    z->b >>= k; z->bit -= k;
    return v;
}
// 0 = lunghezze che non fanno un codice valido
static int costruisci(Huff *h, const uint8_t *l, int n) {
    uint16_t pos[16], cod[16];
    memset(h, 0, sizeof *h);
    for (int i = 0; i < n; i++) h->conta[l[i]]++;
    h->conta[0] = 0;
    int resto = 1;
    for (int k = 1; k < 16; k++) { resto = resto * 2 - h->conta[k]; if (resto < 0) return 0; }
    pos[0] = cod[0] = 0;
    for (int k = 1, c = 0, p = 0; k < 16; k++) { pos[k] = (uint16_t)p; cod[k] = (uint16_t)c; p += h->conta[k]; c = (c + h->conta[k]) << 1; }
    for (int i = 0; i < n; i++) {
        const int k = l[i];
        if (!k) continue;
        h->simbolo[pos[k]++] = (uint16_t)i;
        const int c = cod[k]++;
        if (k <= RAPIDI) {
            int r = 0;
            for (int j = 0; j < k; j++) r |= (c >> j & 1) << (k - 1 - j);
            for (; r < 1 << RAPIDI; r += 1 << k) h->rapida[r] = (uint16_t)(i << 4 | k);
        }
    }
    return 1;
}
static int simbolo(Bit *z, const Huff *h) {
    if (z->bit < 15) riempi(z);
    const int f = h->rapida[z->b & ((1 << RAPIDI) - 1)];
    if (f) { if ((f & 15) > z->bit) return -1; z->b >>= f & 15; z->bit -= f & 15; return f >> 4; }
    int c = 0, primo = 0, idx = 0;
    for (int k = 1; k < 16 && k <= z->bit; k++) {
        c |= (int)(z->b >> (k - 1) & 1);
        const int m = h->conta[k];
        if (c - m < primo) { z->b >>= k; z->bit -= k; return h->simbolo[idx + c - primo]; }
        idx += m; primo = (primo + m) << 1; c <<= 1;
    }
    return -1;
}

// zlib -> esattamente `cap` byte in o. 1 = ok (lunghezza e Adler-32 giusti)
static int gonfia(const uint8_t *p, int n, uint8_t *o, int cap) {
    static const uint16_t LB[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
    static const uint8_t  LE[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
    static const uint16_t DB[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
    static const uint8_t  DE[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };
    static const uint8_t  ORD[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };
    static Huff L, D;
    if (n < 6 || (p[0] & 15) != 8 || (p[0] << 8 | p[1]) % 31 || (p[1] & 32)) return 0;
    Bit z = { p + 2, n - 2, 0, 0, 0, 0 };
    int m = 0, ultimo;
    do {
        ultimo = (int)prendi(&z, 1);
        const int tipo = (int)prendi(&z, 2);
        if (tipo == 3) return 0;
        if (tipo == 0) {
            prendi(&z, z.bit & 7);
            const uint32_t a = prendi(&z, 16), b = prendi(&z, 16);
            if ((a ^ b) != 0xFFFF || (int)a > cap - m) return 0;
            for (uint32_t i = 0; i < a; i++) o[m++] = (uint8_t)prendi(&z, 8);
            if (z.finito > 4) return 0;
            continue;
        }
        uint8_t l[320];
        int nl = 288, nd = 30;
        if (tipo == 1) {
            for (int i = 0; i < 288; i++) l[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
            for (int i = 0; i < 30; i++) l[288 + i] = 5;
        } else {
            nl = (int)prendi(&z, 5) + 257; nd = (int)prendi(&z, 5) + 1;
            const int nc = (int)prendi(&z, 4) + 4;
            if (nl > 286 || nd > 30) return 0;
            uint8_t c[19] = { 0 };
            for (int i = 0; i < nc; i++) c[ORD[i]] = (uint8_t)prendi(&z, 3);
            if (!costruisci(&L, c, 19)) return 0;
            for (int i = 0; i < nl + nd;) {
                const int s = simbolo(&z, &L);
                if (s < 0) return 0;
                if (s < 16) { l[i++] = (uint8_t)s; continue; }
                int v = 0, k;
                if (s == 16) { if (!i) return 0; v = l[i - 1]; k = 3 + (int)prendi(&z, 2); }
                else k = s == 17 ? 3 + (int)prendi(&z, 3) : 11 + (int)prendi(&z, 7);
                if (i + k > nl + nd) return 0;
                while (k--) l[i++] = (uint8_t)v;
            }
        }
        if (!costruisci(&L, l, nl) || !costruisci(&D, l + nl, nd)) return 0;
        for (;;) {
            int s = simbolo(&z, &L);
            if (s < 0 || z.finito > 4) return 0;
            if (s < 256) { if (m >= cap) return 0; o[m++] = (uint8_t)s; continue; }
            if (s == 256) break;
            if ((s -= 257) >= 29) return 0;
            int k = LB[s] + (int)prendi(&z, LE[s]);
            s = simbolo(&z, &D);
            if (s < 0 || s >= 30) return 0;
            const int d = DB[s] + (int)prendi(&z, DE[s]);
            if (d > m || k > cap - m) return 0;
            while (k--) { o[m] = o[m - d]; m++; }
        }
    } while (!ultimo);
    if (m != cap) return 0;
    prendi(&z, z.bit & 7);
    uint32_t vista = 0, a = 1, b = 0;
    for (int i = 0; i < 4; i++) vista = vista << 8 | prendi(&z, 8);
    for (int i = 0; i < m;) {
        const int f = m - i < 5000 ? m : i + 5000;
        for (; i < f; i++) { a += o[i]; b += a; }
        a %= 65521; b %= 65521;
    }
    return vista == (b << 16 | a);
}

// ---- PNG -----------------------------------------------------------------------------------------
static uint32_t b32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint32_t su_nero(uint32_t r, uint32_t g, uint32_t b, uint32_t a) {
    if (a < 255) { r = r * a / 255; g = g * a / 255; b = b * a / 255; }
    return r << 16 | g << 8 | b;
}

int img_png(uint8_t *p, int n, int *W, int *H) {
    static const uint8_t firma[8] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };
    if (n < 8 + 25 + 12 || memcmp(p, firma, 8) || b32(p + 8) != 13 || memcmp(p + 12, "IHDR", 4)) return 0;
    const uint32_t w = b32(p + 16), h = b32(p + 20);
    const int prof = p[24], tipo = p[25];
    if (!w || !h || w > IMG_LATO || h > IMG_LATO || p[26] || p[27] || p[28]) return 0;      // niente interlacciate
    const int canali = tipo == 0 || tipo == 3 ? 1 : tipo == 2 ? 3 : tipo == 4 ? 2 : tipo == 6 ? 4 : 0;
    if (!canali || !(prof == 8 || (canali == 1 && (prof == 1 || prof == 2 || prof == 4)))) return 0;
    uint32_t tav[256];
    uint8_t alfa[256];
    int nt = 0, m = 0;
    memset(alfa, 255, sizeof alfa);
    // i pezzi IDAT si uniscono all'inizio del buffer: scrivono sempre prima di dove si legge
    for (int i = 33; n - i >= 12;) {
        const uint32_t l = b32(p + i);
        const uint8_t *t = p + i + 4, *d = p + i + 8;
        if (l > (uint32_t)(n - i - 12)) return 0;
        const int prossimo = i + 12 + (int)l;
        if (!memcmp(t, "IEND", 4)) break;
        if (!memcmp(t, "PLTE", 4)) {
            if (l > 768 || l % 3) return 0;
            nt = (int)l / 3;
            for (int k = 0; k < nt; k++) tav[k] = (uint32_t)d[k * 3] << 16 | (uint32_t)d[k * 3 + 1] << 8 | d[k * 3 + 2];
        } else if (!memcmp(t, "tRNS", 4)) {
            if (tipo == 3) { if (l > 256) return 0; memcpy(alfa, d, l); }
        } else if (!memcmp(t, "IDAT", 4)) { memmove(p + m, d, l); m += (int)l; }
        i = prossimo;
    }
    if (!m || (tipo == 3 && !nt)) return 0;
    const int passo = ((int)w * canali * prof + 7) / 8, bpp = canali * prof / 8 ? canali * prof / 8 : 1;
    if (!gonfia(p, m, g_scan, (int)h * (passo + 1))) return 0;
    for (int y = 0; y < (int)h; y++) {
        uint8_t *r = g_scan + y * (passo + 1) + 1;
        const uint8_t *su = y ? r - (passo + 1) : 0;
        const int f = r[-1];
        if (f > 4) return 0;
        for (int x = 0; x < passo && f; x++) {
            const int a = x >= bpp ? r[x - bpp] : 0, b = su ? su[x] : 0, c = su && x >= bpp ? su[x - bpp] : 0;
            int q;
            if (f == 1) q = a;
            else if (f == 2) q = b;
            else if (f == 3) q = (a + b) >> 1;
            else {
                const int e = a + b - c, pa = e > a ? e - a : a - e, pb = e > b ? e - b : b - e, pc = e > c ? e - c : c - e;
                q = pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
            }
            r[x] = (uint8_t)(r[x] + q);
        }
        uint32_t *o = img_rgb + (uint32_t)y * w;
        for (int x = 0; x < (int)w; x++) {
            if (tipo == 2) o[x] = (uint32_t)r[x * 3] << 16 | (uint32_t)r[x * 3 + 1] << 8 | r[x * 3 + 2];
            else if (tipo == 6) o[x] = su_nero(r[x * 4], r[x * 4 + 1], r[x * 4 + 2], r[x * 4 + 3]);
            else if (tipo == 4) o[x] = su_nero(r[x * 2], r[x * 2], r[x * 2], r[x * 2 + 1]);
            else {
                int v = prof == 8 ? r[x] : r[x * prof / 8] >> (8 - prof - (x * prof & 7)) & ((1 << prof) - 1);
                if (tipo == 3) { if (v >= nt) return 0; o[x] = su_nero(tav[v] >> 16, tav[v] >> 8 & 255, tav[v] & 255, alfa[v]); }
                else { v = v * 255 / ((1 << prof) - 1); o[x] = (uint32_t)v * 0x010101u; }
            }
        }
    }
    *W = (int)w; *H = (int)h;
    return 1;
}

int img_grezza(const uint8_t *p, int n, int *W, int *H) {
    int l = 1;
    while (l < IMG_LATO && l * l * 3 < n) l++;
    if (l * l * 3 != n) return 0;
    for (int i = 0; i < l * l; i++) img_rgb[i] = (uint32_t)p[i * 3] << 16 | (uint32_t)p[i * 3 + 1] << 8 | p[i * 3 + 2];
    *W = *H = l;
    return 1;
}

static uint16_t a565(uint32_t c) { return (uint16_t)((c >> 8 & 0xF800) | (c >> 5 & 0x07E0) | (c >> 3 & 0x1F)); }
static uint32_t mescola(uint32_t a, uint32_t b, uint32_t f) {      // f 0..256
    const uint32_t rb = (((a & 0xFF00FF) * (256 - f) + (b & 0xFF00FF) * f) >> 8) & 0xFF00FF;
    const uint32_t g = (((a & 0x00FF00) * (256 - f) + (b & 0x00FF00) * f) >> 8) & 0x00FF00;
    return rb | g;
}
void img_scala(uint16_t *o, int lato, int w, int h) {
    if (w == lato && h == lato) { for (int i = 0; i < lato * lato; i++) o[i] = a565(img_rgb[i]); return; }
    for (int y = 0; y < lato; y++) {
        int sy = ((2 * y + 1) * h * 128) / lato - 128;
        if (sy < 0) sy = 0;
        int y0 = sy >> 8, fy = sy & 255;
        if (y0 >= h - 1) { y0 = h - 1; fy = 0; }
        const uint32_t *a = img_rgb + y0 * w, *b = fy ? a + w : a;
        for (int x = 0; x < lato; x++) {
            int sx = ((2 * x + 1) * w * 128) / lato - 128;
            if (sx < 0) sx = 0;
            int x0 = sx >> 8, fx = sx & 255;
            if (x0 >= w - 1) { x0 = w - 1; fx = 0; }
            const int x1 = fx ? x0 + 1 : x0;
            *o++ = a565(mescola(mescola(a[x0], a[x1], (uint32_t)fx), mescola(b[x0], b[x1], (uint32_t)fx), (uint32_t)fy));
        }
    }
}
