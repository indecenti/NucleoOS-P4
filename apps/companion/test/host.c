// host.c - le nv_* che usa il pannello, sul PC (Linux o WSL): gira l'app vera, compilata con -DNV_SIM, con un WebSocket
// vero verso il finto Companion (companion_finto.py) e lo schermo in memoria. La guida prova.py scrivendo comandi su stdin:
//   giu D X Y | su D | tasto USAGE 1|0 | mod BIT | indietro | foto FILE.ppm | trova ID | pixel X Y | esci
// Il WebSocket imita i limiti di nv_wasm_net.cpp: un messaggio per frame (anche i pezzi di un messaggio frammentato),
// massimo 96 KB a frame, coda di 128 KB con pezzi fino a meta' coda, quel che non ci sta si perde, 16 KB ogni 20 ms.
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "nucleo_sdk.h"

void run(void);
int pannello_trova(int id, int *x, int *y);

static uint16_t fb[1024 * 600];
static const char *dir = ".";
static int g_fine, g_indietro, g_luce = -1;
static long g_blit;

static int64_t us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000; }
int32_t nv_millis(void) { static int64_t z; if (!z) z = us(); return (int32_t)((us() - z) / 1000) + 5000; }
void nv_sleep_ms(int32_t ms) { usleep((useconds_t)ms * 1000); }
int32_t nv_rand(void) { static int f = -1; int32_t r = 0; if (f < 0) f = open("/dev/urandom", O_RDONLY); if (read(f, &r, 4) != 4) r = 7; return r; }
int32_t nv_lang(char *b, uint32_t n) { const char *l = getenv("CMP_LINGUA"); return snprintf(b, n, "%s", l ? l : "it"); }
void nv_log(int32_t l, const char *m) { (void)l; printf("app %s @%lld\n", m, (long long)us()); fflush(stdout); }
int nv_snprintf(char *o, size_t n, const char *f, ...) { va_list a; va_start(a, f); const int r = vsnprintf(o, n, f, a); va_end(a); return r >= (int)n ? (int)n - 1 : r; }
int32_t nv_save(const char *n, const void *d, int32_t l) { char p[600]; snprintf(p, sizeof p, "%s/%s", dir, n); FILE *f = fopen(p, "wb"); if (!f) return 0; fwrite(d, 1, (size_t)l, f); fclose(f); return 1; }
int32_t nv_load(const char *n, void *d, int32_t l) { char p[600]; snprintf(p, sizeof p, "%s/%s", dir, n); FILE *f = fopen(p, "rb"); if (!f) return 0; const int r = (int)fread(d, 1, (size_t)l, f); fclose(f); return r; }
void nv_backlight(int32_t l) { g_luce = l; printf("luce %d\n", l); fflush(stdout); }

void nv_gfx_persist(int32_t on) { (void)on; }
void nv_gfx_rect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t c) { for (int j = y; j < y + h; j++) for (int i = x; i < x + w; i++) if (i >= 0 && j >= 0 && i < 1024 && j < 600) fb[j * 1024 + i] = (uint16_t)c; }
void nv_gfx_blit_raw(const void *p, int32_t n, int32_t x, int32_t y, int32_t w, int32_t h) {
    if ((int64_t)w * h * 2 > n) return;
    g_blit += (long)w * h;
    const uint16_t *s = p;
    for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) if (x + i >= 0 && x + i < 1024 && y + j >= 0 && y + j < 600) fb[(y + j) * 1024 + x + i] = s[j * w + i];
}

// ---- comandi -------------------------------------------------------------------------------------
static struct { int su, x, y; } dd[5];
static uint8_t tk[6];
static int mod;
static void comando(char *r) {
    int a, b, c;
    char f[400];
    if (sscanf(r, "giu %d %d %d", &a, &b, &c) == 3) { dd[a].su = 1; dd[a].x = b; dd[a].y = c; }
    else if (sscanf(r, "su %d", &a) == 1) dd[a].su = 0;
    else if (sscanf(r, "mod %d", &a) == 1) mod = a;
    else if (sscanf(r, "tasto %d %d", &a, &b) == 2) {
        for (int i = 0; i < 6; i++) if (tk[i] == a) tk[i] = 0;
        if (b) for (int i = 0; i < 6; i++) if (!tk[i]) { tk[i] = (uint8_t)a; break; }
    } else if (!strncmp(r, "indietro", 8)) g_indietro++;
    else if (sscanf(r, "pixel %d %d", &a, &b) == 2) {
        const int p = fb[b * 1024 + a];
        printf("pixel %d %d %d\n", (p >> 11) * 255 / 31, (p >> 5 & 63) * 255 / 63, (p & 31) * 255 / 31);
    } else if (sscanf(r, "trova %d", &a) == 1) { b = c = -1; const int ok = pannello_trova(a, &b, &c); printf("trova %d %d %d\n", ok, b, c); }
    else if (!strncmp(r, "conta", 5)) { printf("conta %ld\n", g_blit); g_blit = 0; }
    else if (sscanf(r, "foto %399s", f) == 1) {
        FILE *o = fopen(f, "wb");
        if (o) {
            fprintf(o, "P6\n1024 600\n255\n");
            for (int i = 0; i < 1024 * 600; i++) { const int p = fb[i]; const uint8_t q[3] = { (uint8_t)((p >> 11) * 255 / 31), (uint8_t)((p >> 5 & 63) * 255 / 63), (uint8_t)((p & 31) * 255 / 31) }; fwrite(q, 1, 3, o); }
            fclose(o);
        }
        printf("foto\n");
    } else if (!strncmp(r, "esci", 4)) g_fine = 1;
    fflush(stdout);
}
int32_t nv_gfx_present(void) {
    static char b[4096];
    static int n;
    struct pollfd p = { 0, POLLIN, 0 };
    usleep(8000);
    // un comando per fotogramma: un tocco non puo' cominciare e finire senza che l'app lo veda
    char *f = n ? memchr(b, '\n', (size_t)n) : NULL;
    if (!f && poll(&p, 1, 0) > 0) {
        const int r = (int)read(0, b + n, sizeof b - (size_t)n);
        if (r <= 0) g_fine = 1; else n += r;
        f = memchr(b, '\n', (size_t)n);
    }
    if (f) { *f = 0; comando(b); const int k = (int)(f + 1 - b); memmove(b, b + k, (size_t)(n - k)); n -= k; }
    return !g_fine;
}
int32_t nv_gfx_back(void) { const int v = g_indietro; g_indietro = 0; return v; }
int32_t nv_gfx_touch_count(void) { int n = 0; for (int i = 0; i < 5; i++) n += dd[i].su; return n; }
int32_t nv_gfx_touch_point_raw(int32_t k) { for (int i = 0; i < 5; i++) if (dd[i].su && !k--) return 1 << 24 | dd[i].y << 12 | dd[i].x; return 0; }
int32_t nv_kbd_state(uint8_t *b, int32_t l) { int n = 0; memset(b, 0, (size_t)l); b[0] = (uint8_t)mod; for (int i = 0; i < 6; i++) if (tk[i]) b[1 + n++] = tk[i]; return n; }

// ---- mDNS finto ----------------------------------------------------------------------------------
static int md_letto; static int64_t md_t;
int32_t nv_mdns_browse(const char *s, const char *p) { (void)p; printf("mdns %s\n", s); md_letto = 0; md_t = us(); return 3; }
int32_t nv_http_state(int32_t h) { (void)h; return us() - md_t > 300000; }
int32_t nv_http_read(int32_t h, void *b, uint32_t n) {
    (void)h; const char *e = getenv("CMP_MDNS"); if (!e) return 0;
    int l = (int)strlen(e) - md_letto; if (l > (int)n) l = (int)n;
    memcpy(b, e + md_letto, (size_t)l); md_letto += l; return l;
}
void nv_http_close(int32_t h) { (void)h; }

// ---- WebSocket -----------------------------------------------------------------------------------
typedef struct Msg { struct Msg *poi; int n; char d[]; } Msg;
typedef struct { int fd, stato, chiudi; char host[80], porta[8]; Msg *primo, **coda; int peso; pthread_mutex_t m; } Ws;
static Ws *ws[64];
static int n_ws;
static int leggi(int fd, void *b, int n) { char *p = b; while (n) { const int r = (int)recv(fd, p, (size_t)n, 0); if (r <= 0) return 0; p += r; n -= r; } return 1; }
static void stato(Ws *w, int s) { pthread_mutex_lock(&w->m); w->stato = s; pthread_mutex_unlock(&w->m); }
static int manda(Ws *w, int op, const void *d, int n) {
    static const uint8_t K[4] = { 0x37, 0xfa, 0x21, 0x3d };
    uint8_t *b = malloc((size_t)n + 14); int k = 2;
    b[0] = (uint8_t)(0x80 | op);
    if (n < 126) b[1] = (uint8_t)(0x80 | n); else { b[1] = 0x80 | 126; b[2] = (uint8_t)(n >> 8); b[3] = (uint8_t)n; k = 4; }
    memcpy(b + k, K, 4); k += 4;
    for (int i = 0; i < n; i++) b[k + i] = ((const uint8_t *)d)[i] ^ K[i & 3];
    const int ok = send(w->fd, b, (size_t)(k + n), MSG_NOSIGNAL) == k + n;
    free(b);
    return ok;
}
static void *lavora(void *v) {
    Ws *w = v;
    struct addrinfo h = { 0 }, *r = NULL;
    h.ai_family = AF_INET; h.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(w->host, w->porta, &h, &r) || !r) { stato(w, NV_NET_E_CONNECT); return NULL; }
    w->fd = socket(AF_INET, SOCK_STREAM, 0);
    const int no = connect(w->fd, r->ai_addr, r->ai_addrlen);
    freeaddrinfo(r);
    if (no) { stato(w, NV_NET_E_CONNECT); return NULL; }
    int uno = 1; setsockopt(w->fd, IPPROTO_TCP, TCP_NODELAY, &uno, sizeof uno);
    char q[400]; int n = snprintf(q, sizeof q, "GET / HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: bnVjbGVvLXA0LXByb3ZhIQ==\r\nSec-WebSocket-Version: 13\r\n\r\n", w->host);
    struct timeval tv = { 8, 0 }; setsockopt(w->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    if (send(w->fd, q, (size_t)n, MSG_NOSIGNAL) != n) { stato(w, NV_NET_E_CONNECT); return NULL; }
    for (n = 0; n < (int)sizeof q - 1;) { if (!leggi(w->fd, q + n, 1)) { stato(w, NV_NET_E_CONNECT); return NULL; } n++; if (n > 4 && !memcmp(q + n - 4, "\r\n\r\n", 4)) break; }
    q[n] = 0;
    if (!strstr(q, " 101 ")) { stato(w, NV_NET_E_CONNECT); return NULL; }
    tv.tv_sec = 0; setsockopt(w->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    stato(w, 1);
    int giro = 0;
    for (;;) {
        uint8_t t[10];
        if (!leggi(w->fd, t, 2)) break;
        uint64_t l = t[1] & 127;
        if (l == 126) { if (!leggi(w->fd, t + 2, 2)) break; l = (uint64_t)t[2] << 8 | t[3]; }
        else if (l == 127) { if (!leggi(w->fd, t + 2, 8)) break; l = 0; for (int i = 0; i < 8; i++) l = l << 8 | t[2 + i]; }
        if (l > 1u << 26) break;
        Msg *m = malloc(sizeof *m + (size_t)l + 1);
        m->poi = NULL; m->n = (int)l;
        if (l && !leggi(w->fd, m->d, (int)l)) { free(m); break; }
        const int op = t[0] & 15;
        if (op == 8) { free(m); break; }
        if (op == 9) manda(w, 10, m->d, m->n);
        if (op > 2) { free(m); continue; }
        giro += (int)l;
        while (giro > 16384) { usleep(20000); giro -= 16384; }
        pthread_mutex_lock(&w->m);
        if (l > 96 * 1024 || l + 9 > 64 * 1024 || w->peso + (int)l + 9 > 128 * 1024) { printf("ws perso %d\n", m->n); fflush(stdout); free(m); }
        else { *w->coda = m; w->coda = &m->poi; w->peso += m->n + 9; }
        pthread_mutex_unlock(&w->m);
    }
    stato(w, NV_NET_E_CLOSED);
    return NULL;
}
int32_t nv_ws_open(const char *url, const char *h) {
    (void)h;
    Ws *w = calloc(1, sizeof *w);
    if (n_ws >= 64 || sscanf(url, "ws://%79[^:/]:%7[0-9]", w->host, w->porta) != 2) return NV_NET_E_ARG;
    w->fd = -1; w->coda = &w->primo; pthread_mutex_init(&w->m, NULL);
    ws[n_ws] = w;
    pthread_t t; pthread_create(&t, NULL, lavora, w); pthread_detach(t);
    return n_ws++;
}
int32_t nv_ws_state(int32_t h) { Ws *w = ws[h]; pthread_mutex_lock(&w->m); const int s = w->stato; pthread_mutex_unlock(&w->m); return s; }
int32_t nv_ws_send(int32_t h, const void *b, uint32_t n, int32_t bin) { const int s = nv_ws_state(h); if (s != 1) return s < 0 ? s : NV_NET_E_BUSY; return manda(ws[h], bin ? 2 : 1, b, (int)n) ? (int)n : NV_NET_E_CLOSED; }
int32_t nv_ws_recv(int32_t h, void *b, uint32_t cap) {
    Ws *w = ws[h];
    pthread_mutex_lock(&w->m);
    Msg *m = w->primo; int r = w->stato < 0 ? w->stato : 0;
    if (m) { w->primo = m->poi; if (!w->primo) w->coda = &w->primo; r = m->n; w->peso -= m->n + 9; memcpy(b, m->d, (uint32_t)m->n < cap ? (uint32_t)m->n : cap); free(m); }
    pthread_mutex_unlock(&w->m);
    return r;
}
void nv_ws_close(int32_t h) { Ws *w = ws[h]; if (w->fd >= 0) shutdown(w->fd, SHUT_RDWR); }

int main(int n, char **a) {
    if (n > 1) dir = a[1];
    printf("avvio\n"); fflush(stdout);
    run();
    printf("fine\n"); fflush(stdout);
    _exit(0);
}
