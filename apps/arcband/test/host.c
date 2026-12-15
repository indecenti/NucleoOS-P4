// host.c - le nv_* che usa ARCADIA Band, sul PC: l'app vera (main.c + rete.c, compilati con -DNV_SIM) gira con UDP
// vero contro la regia finta (tools/arcadia_regia_sim.py), con tocchi e tasti a copione e foto dello schermo.
// La guida test/prova.py; a mano:
//
//   gcc -O1 -DNV_SIM -I sdk/include -o arcband_host apps/arcband/main.c apps/arcband/rete.c apps/arcband/test/host.c -lws2_32 -lwinmm
//   set ARC_APP=apps/arcband & set ARC_OUT=out & arcband_host
//
// Variabili:  ARC_APP (cartella dell'app, per img/), ARC_OUT (dove vanno le foto), ARC_DURATA (ms, di serie 10000),
//   ARC_BIND (porta locale, 8770), ARC_BCAST (dove vanno i broadcast, IP:porta, di serie 255.255.255.255:8770),
//   ARC_LANG (it), ARC_FOTO "ms,ms,..." (una foto al primo present dopo ognuno), ARC_TOCCHI "t0-t1:x,y;t0-t1:x0,y0>x1,y1;
//   t0-t1:@nome;t0-t1:@nome>dx,dy" (dito giu' da t0 a t1 ms, fermo, trascinato, sul controllo con quel nome
//   (arcband_trova in main.c) o trascinato di dx,dy partendo da li'),
//   ARC_TASTI "t:usage;..." (tasto HID premuto 120 ms).
// Ogni riga del registro dell'app esce come "[us] app: ..." con us = l'orologio monotono del PC (lo stesso di
// time.monotonic di Python): la prova confronta l'ora di rete che stima l'app con quella della regia finta.
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#endif
#include "nucleo_sdk.h"

void run(void);

static int W = 1024, H = 600;
static uint16_t *fb;
static const char *app_dir = ".", *out_dir = ".";
static int64_t t_start;
static int durata = 10000;

// ---- tempo -------------------------------------------------------------------------------------------------------
static int64_t mono_us(void) {
#ifdef _WIN32
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (int64_t)((double)c.QuadPart * 1e6 / (double)f.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
#endif
}
static int t_ms(void) { return (int)((mono_us() - t_start) / 1000); }
static void dorme_ms(int ms) {
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    usleep((useconds_t)ms * 1000);
#endif
}

// ---- base ---------------------------------------------------------------------------------------------------------
void nv_print(const char *msg) { printf("[%lld] print: %s\n", (long long)mono_us(), msg); }
void nv_log(int32_t level, const char *msg) { printf("[%lld] app: %s\n", (long long)mono_us(), msg); (void)level; fflush(stdout); }
void nv_toast(int32_t kind, const char *msg) { printf("[%lld] toast%d: %s\n", (long long)mono_us(), (int)kind, msg); fflush(stdout); }
int32_t nv_millis(void) { return (int32_t)(mono_us() / 1000); }
int64_t nv_time_unix(void) { return 1790000000; }
int32_t nv_lang(char *buf, uint32_t len) {
    const char *l = getenv("ARC_LANG");
    return snprintf(buf, len, "%s", l ? l : "it");
}
int32_t nv_rand(void) { static uint32_t s = 0x9E3779B9u; s = s * 1103515245u + 12345u; return (int32_t)(s >> 1); }
void nv_sleep_ms(int32_t ms) { if (ms > 0) dorme_ms(ms); }
static void save_path(char *p, size_t n, const char *name) { snprintf(p, n, "%s/save_%s", out_dir, name); }
int32_t nv_save(const char *name, const void *data, int32_t len) {
    char p[512]; save_path(p, sizeof p, name);
    FILE *f = fopen(p, "wb"); if (!f) return 0;
    fwrite(data, 1, (size_t)len, f); fclose(f); return 1;
}
int32_t nv_load(const char *name, void *data, int32_t len) {
    char p[512]; save_path(p, sizeof p, name);
    FILE *f = fopen(p, "rb"); if (!f) return 0;
    const int n = (int)fread(data, 1, (size_t)len, f); fclose(f); return n;
}
int nv_snprintf(char *out, size_t n, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); const int r = vsnprintf(out, n, fmt, ap); va_end(ap);
    return r < 0 ? 0 : (r >= (int)n ? (int)n - 1 : r);
}
void nv_printf(const char *fmt, ...) {
    char b[256]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap); nv_print(b);
}

// ---- grafica --------------------------------------------------------------------------------------------------------
static inline void px(int x, int y, uint16_t c) { if ((unsigned)x < (unsigned)W && (unsigned)y < (unsigned)H) fb[y * W + x] = c; }
int32_t nv_gfx_width(void) { return W; }
int32_t nv_gfx_height(void) { return H; }
void nv_gfx_persist(int32_t on) { (void)on; }      // qui c'e' un solo buffer comunque
void nv_gfx_clear(int32_t c) { for (int i = 0; i < W * H; i++) fb[i] = (uint16_t)c; }
void nv_gfx_rect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t c) {
    for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) px(x + i, y + j, (uint16_t)c);
}
void nv_gfx_circle(int32_t cx, int32_t cy, int32_t r, int32_t c) {
    for (int y = -r; y <= r; y++) for (int x = -r; x <= r; x++) if (x * x + y * y <= r * r) px(cx + x, cy + y, (uint16_t)c);
}
void nv_gfx_line(int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t c) {
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1, dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1, e = dx + dy;
    for (;;) { px(x0, y0, (uint16_t)c); if (x0 == x1 && y0 == y1) break; int e2 = 2 * e; if (e2 >= dy) { e += dy; x0 += sx; } if (e2 <= dx) { e += dx; y0 += sy; } }
}
void nv_gfx_tri(int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t x2, int32_t y2, int32_t c) {
    int minx = x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2), maxx = x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2);
    int miny = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2), maxy = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);
    for (int y = miny; y <= maxy; y++) for (int x = minx; x <= maxx; x++) {
        const long a = (long)(x1 - x0) * (y - y0) - (long)(y1 - y0) * (x - x0);
        const long b = (long)(x2 - x1) * (y - y1) - (long)(y2 - y1) * (x - x1);
        const long d = (long)(x0 - x2) * (y - y2) - (long)(y0 - y2) * (x - x2);
        if ((a >= 0 && b >= 0 && d >= 0) || (a <= 0 && b <= 0 && d <= 0)) px(x, y, (uint16_t)c);
    }
}
void nv_gfx_panel(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, int32_t ct, int32_t cb, int32_t alpha) {
    (void)cb; (void)alpha;                          // l'app li usa pieni, un colore solo
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    for (int j = 0; j < h; j++) {
        int inset = 0;
        if (r > 0 && (j < r || j >= h - r)) {
            const double dy = (j < r ? (double)(r - j) : (double)(j - (h - 1 - r))) - 0.5, d = (double)r * r - dy * dy;
            inset = r - (int)(d > 0 ? sqrt(d) + 0.5 : 0);
        }
        for (int i = inset; i < w - inset; i++) px(x + i, y + j, (uint16_t)ct);
    }
}
typedef struct { char name[32]; int w, h; uint16_t *p; } Img;
static Img imgs[16];
static int n_imgs;
static Img *img_get(const char *name) {
    for (int i = 0; i < n_imgs; i++) if (!strcmp(imgs[i].name, name)) return &imgs[i];
    if (n_imgs >= 16) return NULL;
    char p[512]; snprintf(p, sizeof p, "%s/img/%s.565", app_dir, name);
    FILE *f = fopen(p, "rb");
    if (!f) { fprintf(stderr, "manca %s\n", p); return NULL; }
    uint16_t wh[2];
    if (fread(wh, 2, 2, f) != 2) { fclose(f); return NULL; }
    Img *m = &imgs[n_imgs++];
    snprintf(m->name, sizeof m->name, "%s", name);
    m->w = wh[0]; m->h = wh[1];
    m->p = (uint16_t *)malloc((size_t)m->w * m->h * 2);
    if (fread(m->p, 2, (size_t)m->w * m->h, f) != (size_t)m->w * m->h) fprintf(stderr, "%s corto\n", p);
    fclose(f);
    return m;
}
void nv_gfx_sprite(const char *name, int32_t sx, int32_t sy, int32_t sw, int32_t sh, int32_t x, int32_t y, int32_t w, int32_t h, int32_t tint) {
    Img *m = img_get(name);
    if (!m || sw <= 0 || sh <= 0) return;
    const uint32_t t = (uint32_t)tint & 0xFFFF, tr = (t >> 11) + 1, tg = ((t >> 5) & 63) + 1, tb = (t & 31) + 1;
    for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) {
        const int ix = sx + i * sw / w, iy = sy + j * sh / h;
        if (ix >= m->w || iy >= m->h) continue;
        uint16_t c = m->p[iy * m->w + ix];
        if (c == 0xF81F) continue;
        if (t != 0xFFFF) c = (uint16_t)(((((c >> 11) * tr) >> 5) << 11) | (((((c >> 5) & 63) * tg) >> 6) << 5) | (((c & 31) * tb) >> 5));
        px(x + i, y + j, c);
    }
}

// foto: ARC_FOTO
static int foto_t[64], n_foto, foto_fatte;
static int frames;
static void salva(const char *nome) {
    char p[512]; snprintf(p, sizeof p, "%s/%s.ppm", out_dir, nome);
    FILE *f = fopen(p, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int i = 0; i < W * H; i++) {
        const uint16_t c = fb[i];
        const uint8_t rgb[3] = { (uint8_t)((c >> 11) * 255 / 31), (uint8_t)(((c >> 5) & 63) * 255 / 63), (uint8_t)((c & 31) * 255 / 31) };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
    printf("[%lld] foto: %s (t=%d ms)\n", (long long)mono_us(), p, t_ms());
}
int32_t nv_gfx_present(void) {
    frames++;
    const int t = t_ms();
    while (foto_fatte < n_foto && t >= foto_t[foto_fatte]) {
        char n[32]; snprintf(n, sizeof n, "foto_%05d", foto_t[foto_fatte]); salva(n);
        foto_fatte++;
    }
    dorme_ms(4);                                    // il present del P4 aspetta lo schermo
    return t < durata;
}
int32_t nv_gfx_back(void) { return 0; }

// ---- tocchi e tasti a copione ---------------------------------------------------------------------------------------
typedef struct { int t0, t1, x0, y0, x1, y1, dx, dy; char chi[40]; } Tocco;
static Tocco tocchi[64];
static int n_tocchi;
int arcband_trova(const char *chi, int *x, int *y);   // main.c, solo con NV_SIM
int32_t nv_gfx_input_raw(void) {
    const int t = t_ms();
    static int lx, ly;
    for (int i = 0; i < n_tocchi; i++) {
        Tocco *k = &tocchi[i];
        if (t < k->t0 || t > k->t1) continue;
        if (k->chi[0]) {                            // "@nome": il controllo si cerca quando il dito arriva
            if (!arcband_trova(k->chi, &k->x0, &k->y0)) { printf("[%lld] host: controllo %s non trovato\n", (long long)mono_us(), k->chi); k->t1 = -1; continue; }
            printf("[%lld] host: tocco %s a %d,%d\n", (long long)mono_us(), k->chi, k->x0, k->y0);
            k->x1 = k->x0 + k->dx; k->y1 = k->y0 + k->dy; k->chi[0] = 0;
        }
        const int d = k->t1 > k->t0 ? k->t1 - k->t0 : 1;
        lx = k->x0 + (k->x1 - k->x0) * (t - k->t0) / d;
        ly = k->y0 + (k->y1 - k->y0) * (t - k->t0) / d;
        return (1 << 24) | (ly << 12) | lx;
    }
    return (ly << 12) | lx;
}
int32_t nv_gfx_touch_count(void) { return (nv_gfx_input_raw() >> 24) & 1; }
int32_t nv_gfx_touch_point_raw(int32_t idx) { return idx == 0 ? nv_gfx_input_raw() : 0; }
typedef struct { int t, u; } Tasto;
static Tasto tasti[64];
static int n_tasti;
int32_t nv_kbd_state(uint8_t *buf, int32_t len) {
    if (len < 2) return -1;
    const int t = t_ms();
    int n = 0;
    buf[0] = 0;
    for (int i = 0; i < n_tasti && n < 6 && n + 1 < len; i++) if (t >= tasti[i].t && t < tasti[i].t + 120) buf[1 + n++] = (uint8_t)tasti[i].u;
    for (int i = 1 + n; i < len; i++) buf[i] = 0;
    return n;
}

// ---- rete: UDP vero --------------------------------------------------------------------------------------------------
#ifdef _WIN32
typedef SOCKET sock_t;
#define SOCK_NULL INVALID_SOCKET
#else
typedef int sock_t;
#define SOCK_NULL (-1)
#define closesocket close
#endif
static sock_t g_sock = SOCK_NULL;
static uint32_t from_ip;
static int from_port;
static struct sockaddr_in bcast_a;
int32_t nv_net_ip(void) { return (int32_t)htonl(0x7F000001); }
int32_t nv_net_open(int32_t port) {
    const char *b = getenv("ARC_BIND");
    if (b) port = atoi(b);
    g_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (g_sock == SOCK_NULL) return -1;
    int on = 1;
    setsockopt(g_sock, SOL_SOCKET, SO_BROADCAST, (const char *)&on, sizeof on);
    setsockopt(g_sock, SOL_SOCKET, SO_REUSEADDR, (const char *)&on, sizeof on);
#ifdef _WIN32
    u_long nb = 1; ioctlsocket(g_sock, FIONBIO, &nb);
#else
    fcntl(g_sock, F_SETFL, fcntl(g_sock, F_GETFL, 0) | O_NONBLOCK);
#endif
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port); a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(g_sock, (struct sockaddr *)&a, sizeof a) < 0) { closesocket(g_sock); g_sock = SOCK_NULL; return -1; }
    printf("[%lld] rete: in ascolto sulla porta %d\n", (long long)mono_us(), (int)port);
    return 0;
}
void nv_net_close(void) { if (g_sock != SOCK_NULL) closesocket(g_sock); g_sock = SOCK_NULL; }
int32_t nv_net_send(int32_t ip, int32_t port, const void *buf, int32_t len) {
    if (g_sock == SOCK_NULL || len <= 0 || len > 1400) return -1;
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    if ((uint32_t)ip == 0xFFFFFFFFu) a = bcast_a;
    else { a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port); a.sin_addr.s_addr = (uint32_t)ip; }
    return (int32_t)sendto(g_sock, (const char *)buf, len, 0, (struct sockaddr *)&a, sizeof a);
}
int32_t nv_net_bcast(int32_t port, const void *buf, int32_t len) { (void)port; return nv_net_send((int32_t)0xFFFFFFFFu, port, buf, len); }
int32_t nv_net_recv(void *buf, int32_t maxlen) {
    if (g_sock == SOCK_NULL) return -1;
    struct sockaddr_in a; socklen_t al = sizeof a;
    const int n = (int)recvfrom(g_sock, (char *)buf, maxlen, 0, (struct sockaddr *)&a, &al);
    if (n < 0) {
#ifdef _WIN32
        const int e = WSAGetLastError();
        if (e == WSAEWOULDBLOCK || e == WSAECONNRESET || e == WSAEMSGSIZE) return 0;   // ICMP "porta chiusa": non e' un guasto
#else
        if (errno == EWOULDBLOCK || errno == EAGAIN) return 0;
#endif
        return -1;
    }
    from_ip = a.sin_addr.s_addr; from_port = ntohs(a.sin_port);
    return n;
}
int32_t nv_net_from_ip(void) { return (int32_t)from_ip; }
int32_t nv_net_from_port(void) { return from_port; }

// ---- avvio ------------------------------------------------------------------------------------------------------------
int main(void) {
#ifdef _WIN32
    WSADATA w; WSAStartup(MAKEWORD(2, 2), &w);
    timeBeginPeriod(1);
#endif
    const char *e;
    if ((e = getenv("ARC_APP"))) app_dir = e;
    if ((e = getenv("ARC_OUT"))) out_dir = e;
    if ((e = getenv("ARC_DURATA"))) durata = atoi(e);
    memset(&bcast_a, 0, sizeof bcast_a);
    bcast_a.sin_family = AF_INET; bcast_a.sin_port = htons(8770); bcast_a.sin_addr.s_addr = htonl(0xFFFFFFFFu);
    if ((e = getenv("ARC_BCAST"))) {
        char h[64]; int p = 8770;
        if (sscanf(e, "%63[^:]:%d", h, &p) >= 1) { bcast_a.sin_addr.s_addr = inet_addr(h); bcast_a.sin_port = htons((uint16_t)p); }
    }
    if ((e = getenv("ARC_FOTO"))) for (const char *p = e; *p && n_foto < 64;) { foto_t[n_foto++] = atoi(p); p = strchr(p, ','); if (!p) break; p++; }
    if ((e = getenv("ARC_TOCCHI"))) for (const char *p = e; *p && n_tocchi < 64;) {
        Tocco k; memset(&k, 0, sizeof k);
        const int n = sscanf(p, "%d-%d:%d,%d>%d,%d", &k.t0, &k.t1, &k.x0, &k.y0, &k.x1, &k.y1);
        if (n >= 4) { if (n < 6) { k.x1 = k.x0; k.y1 = k.y0; } tocchi[n_tocchi++] = k; }
        else if (sscanf(p, "%d-%d:@%39[^;>]", &k.t0, &k.t1, k.chi) == 3) {
            const char *dr = strchr(p, '>'), *fine = strchr(p, ';');
            if (dr && (!fine || dr < fine)) sscanf(dr + 1, "%d,%d", &k.dx, &k.dy);   // "@nome>dx,dy": trascinato
            tocchi[n_tocchi++] = k;
        }
        p = strchr(p, ';'); if (!p) break; p++;
    }
    if ((e = getenv("ARC_TASTI"))) for (const char *p = e; *p && n_tasti < 64;) {
        Tasto k; if (sscanf(p, "%d:%d", &k.t, &k.u) == 2) tasti[n_tasti++] = k;
        p = strchr(p, ';'); if (!p) break; p++;
    }
    fb = (uint16_t *)calloc((size_t)W * H, 2);
    t_start = mono_us();
    printf("[%lld] host: avvio (durata %d ms, %d tocchi, %d tasti, %d foto)\n", (long long)t_start, durata, n_tocchi, n_tasti, n_foto);
    fflush(stdout);
    run();
    salva("ultima");
    printf("[%lld] host: fine dopo %d ms, %d fotogrammi\n", (long long)mono_us(), t_ms(), frames);
    nv_net_close();
    return 0;
}
