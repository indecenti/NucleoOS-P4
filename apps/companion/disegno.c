// disegno.c - vedi disegno.h.
#include "disegno.h"
#include <string.h>
#include "nucleo_sdk.h"

static uint16_t g_px[TAVOLA_PX];
static int X0, Y0, W, H;

static uint16_t a565(uint32_t c) { return (uint16_t)((c >> 8 & 0xF800) | (c >> 5 & 0x07E0) | (c >> 3 & 0x1F)); }
static uint16_t unisci(uint16_t sotto, uint16_t sopra, int a) {            // a 0..32
    const uint32_t s = ((uint32_t)sotto << 16 | sotto) & 0x07E0F81Fu, d = ((uint32_t)sopra << 16 | sopra) & 0x07E0F81Fu;
    const uint32_t o = ((s * (uint32_t)(32 - a) + d * (uint32_t)a) >> 5) & 0x07E0F81Fu;
    return (uint16_t)(o | o >> 16);
}
void tavola(int x, int y, int w, int h, uint32_t fondo) {
    if (w * h > TAVOLA_PX) h = TAVOLA_PX / w;
    X0 = x; Y0 = y; W = w; H = h;
    const uint16_t c = a565(fondo);
    const uint32_t due = (uint32_t)c << 16 | c;
    uint32_t *p = (uint32_t *)(void *)g_px;
    for (int i = 0; i < (w * h + 1) / 2; i++) p[i] = due;
}
void mostra(void) { nv_gfx_blit(g_px, W, H, X0, Y0); }

static void punto(int x, int y, uint16_t c, int a) {
    x -= X0; y -= Y0;
    if ((unsigned)x >= (unsigned)W || (unsigned)y >= (unsigned)H || a <= 0) return;
    uint16_t *p = &g_px[y * W + x];
    *p = a >= 32 ? c : unisci(*p, c, a);
}
// quanto del pixel (dx, dy) dal centro dell'angolo sta nel cerchio di raggio r: 16 campioni, 0..32
static int angolo(int dx, int dy, int r) {
    int n = 0;
    const int r8 = r * 8 * r * 8;
    for (int j = 1; j < 8; j += 2) for (int i = 1; i < 8; i += 2) {
        const int a = dx * 8 + i, b = dy * 8 + j;
        n += a * a + b * b <= r8;
    }
    return n * 2;
}
// copertura 0..32 del punto (i, j) in un rettangolo w x h con angoli r
static int dentro(int i, int j, int w, int h, int r) {
    if (i < 0 || j < 0 || i >= w || j >= h) return 0;
    const int dx = i < r ? r - 1 - i : i >= w - r ? i - (w - r) : -1, dy = j < r ? r - 1 - j : j >= h - r ? j - (h - r) : -1;
    return dx < 0 || dy < 0 ? 32 : angolo(dx, dy, r);
}
void riquadro(int x, int y, int w, int h, int r, uint32_t rgb) {
    const uint16_t c = a565(rgb);
    for (int j = 0; j < h; j++) {
        const int orlo = r && (j < r || j >= h - r), yy = y + j - Y0;
        if (yy < 0 || yy >= H) continue;
        int a = x + (orlo ? r : 0) - X0, b = x + w - (orlo ? r : 0) - X0;
        if (a < 0) a = 0;
        if (b > W) b = W;
        uint16_t *p = g_px + yy * W;
        for (int i = a; i < b; i++) p[i] = c;
        if (orlo) for (int i = 0; i < r; i++) {
            const int k = dentro(i, j, w, h, r);
            punto(x + i, y + j, c, k); punto(x + w - 1 - i, y + j, c, k);
        }
    }
}
void bordo(int x, int y, int w, int h, int r, int s, uint32_t rgb) {
    const uint16_t c = a565(rgb);
    const int ri = r > s ? r - s : 0;
    for (int j = 0; j < h; j++) {
        const int pieno = j < r || j >= h - r || j < s || j >= h - s;
        for (int i = 0; i < w; i++) {
            if (!pieno && i == s) i = w - s;
            const int k = dentro(i, j, w, h, r) - dentro(i - s, j - s, w - 2 * s, h - 2 * s, ri);
            if (k > 0) punto(x + i, y + j, c, k);
        }
    }
}
void disco(int cx, int cy, int r, uint32_t c) { riquadro(cx - r, cy - r, 2 * r, 2 * r, r, c); }

void quadro(int x, int y, int lato, int r, const uint16_t *px, int parti) {
    for (int j = 0; j < lato; j++) for (int i = 0; i < lato; i++) {
        if (parti >= 256 && j >= r && j < lato - r && x >= X0 && x + lato <= X0 + W && y + j >= Y0 && y + j < Y0 + H) {
            memcpy(g_px + (y + j - Y0) * W + x - X0, px, (size_t)lato * 2);
            px += lato;
            break;
        }
        uint32_t c = *px++;
        if (parti < 256) {
            const uint32_t rb = ((c & 0xF81F) * (uint32_t)(parti >> 3)) >> 5 & 0xF81F, g = ((c & 0x07E0) * (uint32_t)(parti >> 3)) >> 5 & 0x07E0;
            c = rb | g;
        }
        punto(x + i, y + j, (uint16_t)c, (j < r || j >= lato - r) && (i < r || i >= lato - r) ? dentro(i, j, lato, lato, r) : 32);
    }
}

// ---- testo ---------------------------------------------------------------------------------------
static int prossima(const char *s, int n, int *i, int f) {                 // indice del glifo
    static const uint16_t EXTRA[] = { 0x2026, 0x2019, 0x2013, 0x2022, 0x2192 };
    const unsigned char *p = (const unsigned char *)s;
    int c = p[(*i)++], resto = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0, g = '?' - 32;
    if (c >= 0x80) c = resto == 1 ? c & 31 : resto == 2 ? c & 15 : 0xFFFF;
    while (resto-- && *i < n && (p[*i] & 0xC0) == 0x80) c = (c << 6 | (p[(*i)++] & 63)) & 0xFFFFF;
    if (c >= 32 && c < 127) g = c - 32;
    else if (c >= 0xA0 && c < 0x100) g = 95 + c - 0xA0;
    else for (int k = 0; k < 5; k++) if (EXTRA[k] == c) g = 191 + k;
    return g < k_font_n[f] ? g : '?' - 32;
}
int larga_n(const char *s, int n, int f) {
    int w = 0;
    for (int i = 0; i < n;) w += k_font[f][prossima(s, n, &i, f)].avanza;
    return (w + 3) / 4;
}
int larga(const char *s, int f) { return larga_n(s, (int)strlen(s), f); }
static void copertura(const Glifo *g, int x, int y, uint16_t c) {
    const uint8_t *p = k_copertura + g->da;
    for (int j = 0; j < g->h; j++, p += (g->w + 1) / 2) for (int i = 0; i < g->w; i++) {
        const int a = i & 1 ? p[i / 2] & 15 : p[i / 2] >> 4;
        if (a) punto(x + i, y + j, c, a * 2 + (a > 7) * 2);
    }
}
void scritta_n(int x, int y, const char *s, int n, int f, uint32_t rgb) {
    const uint16_t c = a565(rgb);
    int q = x * 4;
    for (int i = 0; i < n;) {
        const Glifo *g = &k_font[f][prossima(s, n, &i, f)];
        copertura(g, (q + 2) / 4 + g->ox, y + g->oy, c);
        q += g->avanza;
    }
}
int scritta(int x, int y, const char *s, int f, uint32_t c) { scritta_n(x, y, s, (int)strlen(s), f, c); return larga(s, f); }
void scritta_entro(int x, int y, const char *s, int f, uint32_t c, int max) {
    int n = (int)strlen(s);
    if (larga_n(s, n, f) <= max) { scritta_n(x, y, s, n, f, c); return; }
    const int p = larga("…", f);
    while (n > 0 && larga_n(s, n, f) + p > max) do n--; while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80);
    while (n > 0 && s[n - 1] == ' ') n--;
    scritta_n(x, y, s, n, f, c);
    scritta(x + larga_n(s, n, f), y, "…", f, c);
}
int impagina(const char *s, int f, int max, int (*r)[2], int cap) {
    int k = 0, i = 0, largo = 0;
    while (s[i] && k < cap) {
        while (s[i] == ' ') i++;
        const int a = i;
        int fine = i;
        for (;;) {
            int j = fine;
            while (s[j] == ' ') j++;
            while (s[j] && s[j] != ' ' && s[j] != '\n') j++;
            if (larga_n(s + a, j - a, f) > max) {
                if (fine > a) break;
                largo = 1; fine = j;
                break;
            }
            fine = j;
            if (!s[j] || s[j] == '\n') break;
        }
        r[k][0] = a; r[k][1] = fine - a; k++;
        i = fine;
        while (s[i] == ' ') i++;
        if (s[i] == '\n') i++;
    }
    return largo || s[i] ? -1 : k;
}
int scritta_su(int x, int y, int max, int righe, const char *s, int f, uint32_t c) {
    int r[8][2];
    if (righe > 8) righe = 8;
    int k = impagina(s, f, max, r, righe);
    if (k < 0) k = righe;
    for (int i = 0; i < k; i++) {
        if (i == righe - 1) scritta_entro(x, y, s + r[i][0], f, c, max);
        else scritta_n(x, y, s + r[i][0], r[i][1], f, c);
        y += k_font_riga[f] + 1;
    }
    return k;
}
void icona(int x, int y, int i, uint32_t c) { copertura(&k_icone[i], x, y, a565(c)); }
int icona_lato(int i) { return k_icone[i].w; }
