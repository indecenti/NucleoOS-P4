// main.c - Pannello di regia: il NucleoOS P4 come superficie di Bitfocus Companion, via Wi-Fi.
//
// La rete e' un WebSocket di nv (permessi "ws" + "lan"), il protocollo sta in sat.c, le immagini in img.c, il disegno in
// disegno.c. Qui: collegamento e attese, schermate, dita, tastiera.
//
// Tre regole da regia:
//  - una pressione parte solo se il collegamento e' vivo in quel momento, e non si mette mai in coda;
//  - quando il collegamento cade i tasti restano visibili ma spenti, e la barra dice perche' e fra quanto si riprova;
//  - uscire chiede conferma: un gesto sbagliato non deve chiudere il pannello in diretta.
#include <string.h>
#include "nucleo_sdk.h"
#include "sat.h"
#include "img.h"
#include "disegno.h"
#include "testi.h"

// valori che a 16 bit restano neutri (il verde ha un bit in piu': fuori passo i grigi virano al rosa o al verde)
#define C_FONDO    RGB(9, 10, 12)
#define C_BARRA    RGB(16, 20, 24)
#define C_POZZO    RGB(24, 28, 32)
#define C_ALTO     RGB(38, 42, 49)
#define C_FILO     RGB(54, 59, 68)
#define C_INK      RGB(240, 244, 248)
#define C_MEDIO    RGB(164, 171, 182)
#define C_FIOCO    RGB(132, 140, 152)
#define C_VIVO     RGB(56, 203, 124)
#define C_AMBRA    RGB(255, 180, 60)
#define C_ROSSO    RGB(240, 82, 74)
#define C_FUOCO    RGB(96, 184, 255)

#define BARRA_H 48
#define PORTA   16623

static int g_lingua;
static const char *T(int i) { return k_testi[g_lingua][i]; }

// ---- impostazioni ricordate ----------------------------------------------------------------------
typedef struct { uint32_t firma; char indirizzo[72]; uint8_t griglia, solo_testo, riserva[2]; char id[12]; } Conf;
#define FIRMA 0x31504E43u                                   // "CNP1"
static Conf g_conf, g_bozza;
static const uint8_t k_griglie[][2] = { { 4, 2 }, { 5, 3 }, { 6, 3 }, { 6, 4 }, { 8, 4 }, { 10, 5 } };
#define GRIGLIE 6

static void carica(void) {
    if (nv_load("pannello", &g_conf, sizeof g_conf) != (int)sizeof g_conf || g_conf.firma != FIRMA) {
        memset(&g_conf, 0, sizeof g_conf);
        g_conf.firma = FIRMA;
        g_conf.griglia = 4;                                 // 8 x 4, la pagina di serie di Companion
    }
    g_conf.indirizzo[sizeof g_conf.indirizzo - 1] = 0;
    if (g_conf.griglia >= GRIGLIE) g_conf.griglia = 4;
    int ok = 1;
    for (int i = 0; i < 8; i++) { const char c = g_conf.id[i]; if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'))) ok = 0; }
    if (!ok || g_conf.id[8]) {
        const uint32_t r = (uint32_t)nv_rand() ^ (uint32_t)nv_rand() << 13;
        for (int i = 0; i < 8; i++) g_conf.id[i] = "0123456789ABCDEF"[r >> (i * 4) & 15];
        g_conf.id[8] = 0;
        nv_save("pannello", &g_conf, sizeof g_conf);
    }
}

// "nome" o "nome:porta" -> pulito e in minuscolo in o; 0 = non valido
static int indirizzo_valido(const char *s, char *o, int cap) {
    int n = 0, porta = 0, cifre = 0;
    while (*s == ' ') s++;
    for (; *s && *s != ':' && *s != ' '; s++) {
        char c = *s;
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-') || n >= 63) return 0;
        if (c == '.' && (n == 0 || o[n - 1] == '.')) return 0;
        o[n++] = c;
    }
    if (!n || o[n - 1] == '.' || o[n - 1] == '-' || o[0] == '-') return 0;
    if (*s == ':') for (s++; *s >= '0' && *s <= '9'; s++) { porta = porta * 10 + (*s - '0'); if (++cifre > 5) return 0; }
    while (*s == ' ') s++;
    if (*s || (cifre && (porta < 1 || porta > 65535))) return 0;
    // un indirizzo fatto di sole cifre e punti deve essere un IPv4 vero
    int punti = 0, v = 0, numerico = 1, grande = 0;
    for (int i = 0; i < n; i++) {
        if (o[i] == '.') { punti++; v = 0; }
        else if (o[i] >= '0' && o[i] <= '9') { v = v * 10 + o[i] - '0'; if (v > 255) { grande = 1; v = 256; } }
        else numerico = 0;
    }
    if (numerico && (punti != 3 || grande)) return 0;
    o[n] = 0;
    if (porta && porta != PORTA && porta != 16622) nv_snprintf(o + n, (size_t)(cap - n), ":%d", porta);   // 16622 e' la porta TCP: qui serve l'altra
    return 1;
}

// ---- collegamento --------------------------------------------------------------------------------
enum { R_SPENTO, R_APRE, R_APERTO, R_PAUSA };
static int g_rete = R_SPENTO, g_ws = -1, g_riprova_t, g_apre_t, g_vivo_t, g_giro;
static int g_guasto = -1;                                   // testo del motivo dell'ultimo distacco, -1 = nessuno
static char g_buf[SAT_RIGA_MAX];
static int ora(void) { return nv_millis(); }

int sat_invia(const char *r, int n) { return g_ws >= 0 && nv_ws_send(g_ws, r, (uint32_t)n, 0) == n; }

#ifdef NV_SIM
static void segna(const char *cosa, int v) { char b[96]; nv_snprintf(b, sizeof b, "%s %d", cosa, v); nv_log(NV_LOG_INFO, b); }
#else
#define segna(a, b) ((void)0)
#endif

static void rilascia_dita(void);
static void stacca(int guasto, int fisso) {
    static const uint8_t ATTESE[] = { 1, 2, 4, 8, 15, 30 };
    if (g_ws >= 0) { nv_ws_close(g_ws); g_ws = -1; }
    if (g_vivo_t && ora() - g_vivo_t > 10000) g_giro = 0;               // era stabile: si ricomincia dalle attese corte
    g_vivo_t = 0;
    sat_chiudi();
    rilascia_dita();
    g_guasto = guasto;
    const int s = fisso ? 30 : ATTESE[g_giro < 5 ? g_giro : 5];
    if (g_giro < 5) g_giro++;
    g_riprova_t = ora() + s * 1000 + (int)((uint32_t)nv_rand() % (uint32_t)(s * 150 + 1));   // fino al 15 % in piu': i pannelli non tornano tutti insieme
    g_rete = R_PAUSA;
    segna("pausa", s);
}
static void collega(void) {
    char url[112];
    if (g_ws >= 0) { nv_ws_close(g_ws); g_ws = -1; }
    if (S.fase != SAT_FERMO) { sat_chiudi(); rilascia_dita(); }
    g_vivo_t = 0;
    if (!g_conf.indirizzo[0]) { g_rete = R_SPENTO; return; }
    memcpy(S.id, g_conf.id, sizeof g_conf.id);
    if (strchr(g_conf.indirizzo, ':')) nv_snprintf(url, sizeof url, "ws://%s/", g_conf.indirizzo);
    else nv_snprintf(url, sizeof url, "ws://%s:%d/", g_conf.indirizzo, PORTA);
    g_ws = nv_ws_open(url, "");
    g_apre_t = ora();
    g_rete = R_APRE;
    segna("apre", g_giro);
    if (g_ws < 0) { const int e = g_ws; g_ws = -1; stacca(e == NV_NET_E_PERM ? T_E_PERMESSO : T_E_RETE, e == NV_NET_E_PERM); }
}
static void rete(void) {
    const int t = ora();
    if (g_rete == R_PAUSA && t - g_riprova_t >= 0) collega();
    if (g_rete == R_APRE) {
        const int s = nv_ws_state(g_ws);
        if (s == 1) { g_rete = R_APERTO; sat_apri(t); }
        else if (s < 0) stacca(s == NV_NET_E_DEST ? T_E_FUORI : s == NV_NET_E_PERM ? T_E_PERMESSO : T_E_RETE, s == NV_NET_E_DEST || s == NV_NET_E_PERM);
        else if (t - g_apre_t > 12000) stacca(T_E_RETE, 0);
    }
    if (g_rete != R_APERTO) return;
    const int prima = S.fase;
    int n = 0;
    for (int k = 0; k < 64 && (n = nv_ws_recv(g_ws, g_buf, sizeof g_buf)) > 0; k++) sat_ricevi(g_buf, n > (int)sizeof g_buf ? (int)sizeof g_buf : n, t);
    sat_tempo(t);
    if (S.fase == SAT_VIVO && prima != SAT_VIVO) { g_vivo_t = t | 1; g_guasto = -1; segna("vivo", S.api); }
    if (S.fase == SAT_ROTTO) {
        static const uint8_t PERCHE[] = { T_E_MUTO, T_E_CIFRATO, T_E_BLOCCATO, T_E_VECCHIO, T_E_RIFIUTO, T_E_MUTO, T_E_NON, T_E_MUTO };
        stacca(PERCHE[S.errore], S.errore >= SAT_E_CIFRATO && S.errore <= SAT_E_RIFIUTO);
    } else if (n < 0) stacca(S.fase == SAT_ASPETTA_BEGIN ? T_E_NON : T_E_MUTO, 0);
}

// ---- ricerca nella rete (mDNS) -------------------------------------------------------------------
typedef struct { char nome[48], dove[24]; } Trovato;
static Trovato g_tr[3];
static int g_ntr, g_cerca = -1, g_cercato;
static void cerca(void) {
    if (g_cerca >= 0) return;
    g_ntr = 0; g_cercato = 0;
    g_cerca = nv_mdns_browse("_comp-sat-ws", "_tcp");
    if (g_cerca < 0) { g_cerca = -1; g_cercato = 1; }
}
// "istanza|host|ipv4|porta|chiavi": nome qualunque, ip e porta controllati
static void riga_trovata(const char *p, int n) {
    int c[5] = { 0 }, k = 1;
    for (int i = 0; i < n && k < 5; i++) if (p[i] == '|') c[k++] = i + 1;
    if (k < 4 || g_ntr >= 3) return;
    const int fine = k == 5 ? c[4] - 1 : n;
    char b[40];
    int m = 0;
    for (int i = c[2]; i < c[3] - 1 && m < 16; i++) b[m++] = p[i];
    b[m++] = ':';
    for (int i = c[3]; i < fine && m < 24; i++) b[m++] = p[i];
    b[m] = 0;
    Trovato *t = &g_tr[g_ntr];
    char pulito[72];
    if (b[0] < '0' || b[0] > '9' || !indirizzo_valido(b, pulito, sizeof pulito) || strlen(pulito) >= sizeof t->dove) return;
    for (int i = 0; i < g_ntr; i++) if (!strcmp(g_tr[i].dove, pulito)) return;
    memcpy(t->dove, pulito, strlen(pulito) + 1);
    m = 0;
    for (int i = 0; i < c[1] - 1 && m < (int)sizeof t->nome - 1; i++) t->nome[m++] = (unsigned char)p[i] < 32 ? ' ' : p[i];
    t->nome[m] = 0;
    g_ntr++;
}
static int cerca_passo(void) {                              // 1 = da ridisegnare
    if (g_cerca < 0) return 0;
    const int s = nv_http_state(g_cerca);
    if (!s) return 0;
    if (s == 1) {
        int n = 0, r;
        while (n < 6000 && (r = nv_http_read(g_cerca, g_buf + n, (uint32_t)(6000 - n))) > 0) n += r;
        for (int i = 0; i < n;) { int j = i; while (j < n && g_buf[j] != '\n') j++; riga_trovata(g_buf + i, j - i); i = j + 1; }
    }
    nv_http_close(g_cerca);
    g_cerca = -1; g_cercato = 1;
    return 1;
}

// ---- comandi sullo schermo -----------------------------------------------------------------------
enum { V_PANNELLO, V_IMPOSTA };
enum { K_NO, K_TASTO, K_INGRANAGGIO = 100, K_PAG_GIU, K_PAG_SU, K_RIPROVA, K_CIFRA, K_INDIETRO = 120, K_CAMPO, K_COLLEGA, K_CERCA,
       K_TROVATO, K_GRIGLIA = 130, K_IMMAGINI = 140, K_TESTO, K_LETTERA = 150 };
typedef struct { short id, x, y, w, h; } Com;
static Com g_c[80];
static int g_nc, g_vista, g_fuoco = -1, g_tastiera, g_premuto = K_NO;    // g_tastiera: si usa la tastiera, il fuoco si vede
static int g_tutto = 1, g_barra = 1, g_scrive, g_errato, g_avviso = -1, g_avviso_t, g_fuori_t;
static int LATO, GX, GY, PASSO;                              // la griglia

static int pag_ok(void) { return S.fase == SAT_VIVO && S.cambia_pagina && !S.bloccato; }
static void com(int id, int x, int y, int w, int h) { if (g_nc < 80) g_c[g_nc++] = (Com){ (short)id, (short)x, (short)y, (short)w, (short)h }; }
static const char k_lettere[] = "1234567890qwertyuiopasdfghjkl-zxcvbnm.:\b";
static void disponi(void) {
    g_nc = 0;
    if (g_vista == V_IMPOSTA) {
        com(K_INDIETRO, 8, 4, 56, 56);
        com(K_CAMPO, 44, 112, 436, 56);
        com(K_COLLEGA, 44, 248, 436, 52);
        com(K_CERCA, 936, 76, 48, 44);
        for (int i = 0; i < g_ntr; i++) com(K_TROVATO + i, 544, 126 + i * 60, 436, 54);
        if (g_scrive) { for (int i = 0; i < 40; i++) com(K_LETTERA + i, 24 + i % 10 * 98, 340 + i / 10 * 64, 92, 58); return; }
        for (int i = 0; i < GRIGLIE; i++) com(K_GRIGLIA + i, 24 + i * 164, 366, 156, 98);
        com(K_IMMAGINI, 24, 510, 320, 72);
        com(K_TESTO, 352, 510, 320, 72);
        return;
    }
    S.colonne = k_griglie[g_conf.griglia][0]; S.righe = k_griglie[g_conf.griglia][1];
    const int gap = 8, a = (1024 - gap * (S.colonne + 1)) / S.colonne, b = (600 - BARRA_H - gap * (S.righe + 1)) / S.righe;
    LATO = a < b ? a : b;
    if (LATO > IMG_LATO) LATO = IMG_LATO;
    PASSO = LATO + gap;
    // lo spazio che avanza si divide fra i tasti: la griglia riempie sempre il pannello
    GX = (1024 - (S.colonne * PASSO - gap)) / 2;
    GY = BARRA_H + (600 - BARRA_H - (S.righe * PASSO - gap)) / 2;
    if (S.bloccato) for (int i = 0; i < 10; i++) { const int k = i == 9 ? 10 : i; com(K_CIFRA + (i + 1) % 10, 370 + k % 3 * 98, 232 + k / 3 * 84, 88, 74); }
    else for (int i = 0; i < sat_n(); i++) com(K_TASTO + i, GX + i % S.colonne * PASSO, GY + i / S.colonne * PASSO, LATO, LATO);
    if (g_rete == R_PAUSA) com(K_RIPROVA, 770, 5, 180, 38);
    if (pag_ok()) { com(K_PAG_GIU, 754, 0, 56, BARRA_H); com(K_PAG_SU, 902, 0, 56, BARRA_H); }
    com(K_INGRANAGGIO, 964, 0, 60, BARRA_H);
}
static int cerca_com(int id) { for (int i = 0; i < g_nc; i++) if (g_c[i].id == id) return i; return -1; }
static int sotto(int x, int y) {
    for (int i = 0; i < g_nc; i++) if (x >= g_c[i].x && x < g_c[i].x + g_c[i].w && y >= g_c[i].y && y < g_c[i].y + g_c[i].h) return g_c[i].id;
    return K_NO;
}
static int e_tasto(int id) { return id >= K_TASTO && id < K_TASTO + SAT_TASTI_MAX; }
static int col_fuoco(int id) { return g_tastiera && g_fuoco == id; }

// ---- disegno: pannello ---------------------------------------------------------------------------
static uint16_t g_cache[490000];                            // le immagini pronte, LATO x LATO per tasto
static uint8_t g_ha_img[SAT_TASTI_MAX], g_giu[SAT_TASTI_MAX];

static void prepara_immagini(void) {                        // al massimo 25 ms per giro, cosi' il tocco resta pronto
    const int t = ora();
    for (int i = 0; i < sat_n() && ora() - t < 25; i++) {
        SatTasto *k = &S.t[i];
        if (!k->attesa) continue;
        char *b = sat_attesa(i);
        int w = 0, h = 0;
        const int n = img_base64(b, k->attesa_n);
        const int ok = n > 0 && (k->attesa == SAT_IMG_PNG ? img_png((uint8_t *)b, n, &w, &h) : img_grezza((const uint8_t *)b, n, &w, &h));
        k->attesa = SAT_IMG_NO;
        k->rotta = (uint8_t)!ok;
        if (ok) img_scala(g_cache + i * LATO * LATO, LATO, w, h);
        else { S.scartate++; segna("rotta", i); }
        g_ha_img[i] = (uint8_t)ok;
        S.sporchi |= 1ull << i;
    }
}

static uint32_t smorza(uint32_t c, int p) { return ((c & 0xFF00FF) * (uint32_t)p >> 8 & 0xFF00FF) | ((c & 0xFF00) * (uint32_t)p >> 8 & 0xFF00); }
static void tasto_testo(const SatTasto *k, int x, int y, int luce) {
    static const uint8_t F[] = { F_B40, F_B28, F_B20, F_M17 };
    const uint32_t c = smorza(k->colore_testo, luce);
    const int max = LATO - 14, voluto = k->corpo * LATO / 72;
    int r[8][2], f = F_M17, n = -1;
    for (int i = 0; i < 4; i++) {
        static const uint8_t PX[] = { 40, 28, 20, 17 };
        if (i < 3 && k->corpo && PX[i] > voluto + 4) continue;
        f = F[i];
        n = impagina(k->testo, f, max, r, 8);
        if (n >= 0 && n * k_font_riga[f] <= max) break;
        n = -1;
    }
    if (n < 0) { n = impagina(k->testo, f, max, r, max / k_font_riga[f] < 8 ? max / k_font_riga[f] : 8); if (n < 0) n = max / k_font_riga[f] < 8 ? max / k_font_riga[f] : 8; }
    int yy = y + (LATO - n * k_font_riga[f]) / 2;
    for (int i = 0; i < n; i++, yy += k_font_riga[f]) {
        const int w = larga_n(k->testo + r[i][0], r[i][1], f);
        if (w <= max) scritta_n(x + (LATO - w) / 2, yy, k->testo + r[i][0], r[i][1], f, c);
        else {
            char b[SAT_TESTO];
            memcpy(b, k->testo + r[i][0], (size_t)r[i][1]); b[r[i][1]] = 0;
            scritta_entro(x + 7, yy, b, f, c, max);
        }
    }
}
static void disegna_tasto(int i) {
    const SatTasto *k = &S.t[i];
    const int x = GX + i % S.colonne * PASSO, y = GY + i / S.colonne * PASSO, vivo = S.fase == SAT_VIVO && (k->visto || !g_ha_img[i]), r = LATO / 11;   // un'immagine di prima resta spenta finche' non arriva la nuova
    const int giu = g_giu[i] && vivo, luce = !vivo ? 84 : giu ? 176 : 256;
    tavola(x - 4, y - 4, LATO + 8, LATO + 8, C_FONDO);
    if (g_ha_img[i] && !k->rotta && S.px) quadro(x, y, LATO, r, g_cache + i * LATO * LATO, luce);
    else if (k->ha_colore || k->testo[0]) {
        const uint32_t c = k->ha_colore ? k->colore : 0;
        riquadro(x, y, LATO, LATO, r, c ? smorza(c, luce) : C_POZZO);
        tasto_testo(k, x, y, luce);
    } else { riquadro(x, y, LATO, LATO, r, RGB(16, 16, 16)); bordo(x, y, LATO, LATO, r, 1, C_ALTO); }
    if (!vivo) bordo(x, y, LATO, LATO, r, 1, C_ALTO);           // spento, ma il tasto si riconosce ancora
    if (giu) bordo(x, y, LATO, LATO, r, 4, C_INK);
    else if (k->premuto && vivo) bordo(x, y, LATO, LATO, r, 3, C_AMBRA);
    if (col_fuoco(K_TASTO + i)) bordo(x - 4, y - 4, LATO + 8, LATO + 8, r + 4, 3, C_FUOCO);
    mostra();
}

static void motivo(char *o, int cap) {
    if (g_guasto < 0) { o[0] = 0; return; }
    nv_snprintf(o, (size_t)cap, T(g_guasto), g_guasto == T_E_RIFIUTO ? S.messaggio : g_conf.indirizzo);
}
static int g_sec = -1;
static void disegna_barra(void) {
    char b[200], m[64];
    int x = 20;
    const int vivo = S.fase == SAT_VIVO, attesa = S.fase == SAT_IN_ATTESA_OK, pausa = g_rete == R_PAUSA;
    const uint32_t c = vivo ? C_VIVO : pausa ? C_ROSSO : C_AMBRA;
    tavola(0, 0, 1024, BARRA_H, C_BARRA);
    if (pausa) riquadro(0, 0, 1024, 3, 0, c);
    disco(x + 6, BARRA_H / 2, 6, c);
    x += 24;
    const int destra = pausa ? 752 : pag_ok() ? 748 : 950;
    if (g_avviso >= 0) scritta_entro(x, 12, T(g_avviso), F_M20, C_AMBRA, destra - x);
    else if (vivo) {
        x += scritta(x, 12, T(T_VIVO), F_B20, C_INK) + 18;
        scritta_entro(x, 14, g_conf.indirizzo, F_M17, C_FIOCO, destra - x);
    } else if (pausa) {
        const int s = (g_riprova_t - ora() + 999) / 1000;
        nv_snprintf(m, sizeof m, T(T_TRA), s > 0 ? s : 0);
        motivo(b, sizeof b);
        const int dietro = larga(m, F_M17) + 24;
        const int w = larga(b, F_B20), max = destra - x - dietro;
        if (w <= max) { scritta(x, 12, b, F_B20, C_INK); scritta(x + w + 14, 14, m, F_M17, C_MEDIO); }
        else {                                              // due righe piccole: il motivo non si taglia mai per far posto al conto
            scritta_entro(x, 4, b, F_M17, C_INK, destra - x);
            scritta(x, 25, m, F_M17, C_MEDIO);
        }
    } else if (attesa) scritta_entro(x, 12, T(T_ATTESA_OK), F_B20, C_INK, destra - x);
    else {
        x += scritta(x, 12, T(T_COLLEGO), F_B20, C_INK) + 18;
        scritta_entro(x, 14, g_conf.indirizzo, F_M17, C_FIOCO, destra - x);
    }
    for (int i = 0; i < g_nc; i++) {
        const Com *k = &g_c[i];
        const int fc = col_fuoco(k->id), giu = g_premuto == k->id;
        if (k->id == K_RIPROVA) {
            riquadro(k->x, k->y, k->w, k->h, 8, giu ? C_MEDIO : C_INK);
            scritta(k->x + (k->w - larga(T(T_RIPROVA), F_B20)) / 2, k->y + 7, T(T_RIPROVA), F_B20, C_FONDO);
        } else if (k->id == K_PAG_GIU || k->id == K_PAG_SU) {
            if (giu) riquadro(k->x + 4, 4, k->w - 8, BARRA_H - 8, 8, C_ALTO);
            icona(k->x + 13, 9, k->id == K_PAG_GIU ? I_SINISTRA : I_DESTRA, C_INK);
        } else if (k->id == K_INGRANAGGIO) {
            if (giu) riquadro(k->x + 4, 4, k->w - 8, BARRA_H - 8, 8, C_ALTO);
            icona(k->x + 17, 11, I_INGRANAGGIO, C_MEDIO);
        } else continue;
        if (fc) bordo(k->x + 1, k->id == K_RIPROVA ? k->y - 3 : 2, k->w - 2, k->id == K_RIPROVA ? k->h + 6 : BARRA_H - 4, 9, 3, C_FUOCO);
    }
    if (pag_ok() && S.pagina) {
        nv_snprintf(m, sizeof m, T(T_PAGINA), S.pagina);
        const int w = larga(m, F_M17);
        scritta(856 - w / 2, 14, m, F_M17, C_MEDIO);
    }
    mostra();
}
static void disegna_blocco(void) {
    tavola(0, BARRA_H, 1024, 180, C_FONDO);
    icona(492, 66, I_LUCCHETTO, C_AMBRA);
    scritta((1024 - larga(T(T_BLOCCATO), F_B28)) / 2, 110, T(T_BLOCCATO), F_B28, C_INK);
    if (S.cifre) { const int n = S.cifre < 16 ? S.cifre : 16; for (int i = 0; i < n; i++) disco(512 - (n - 1) * 12 + i * 24, 178, 7, C_INK); }
    else scritta((1024 - larga(T(T_PIN), F_M20)) / 2, 166, T(T_PIN), F_M20, C_MEDIO);
    mostra();
    tavola(0, 228, 1024, 1, C_FONDO); mostra();
    nv_gfx_rect(0, 228, 1024, 372, NV_RGB(9, 10, 12));
    for (int i = 0; i < g_nc; i++) {
        const Com *k = &g_c[i];
        if (k->id < K_CIFRA || k->id > K_CIFRA + 9) continue;
        const char s[2] = { (char)('0' + k->id - K_CIFRA), 0 };
        tavola(k->x - 4, k->y - 4, k->w + 8, k->h + 8, C_FONDO);
        riquadro(k->x, k->y, k->w, k->h, 12, g_premuto == k->id ? C_FILO : C_POZZO);
        scritta(k->x + (k->w - larga(s, F_B28)) / 2, k->y + 20, s, F_B28, C_INK);
        if (col_fuoco(k->id)) bordo(k->x - 4, k->y - 4, k->w + 8, k->h + 8, 15, 3, C_FUOCO);
        mostra();
    }
}

// ---- disegno: impostazioni -----------------------------------------------------------------------
static void contorno(const Com *k, int r) { if (col_fuoco(k->id)) bordo(k->x - 4, k->y - 4, k->w + 8, k->h + 8, r + 4, 3, C_FUOCO); }
static void sceglibile(const Com *k, int scelto) {
    riquadro(k->x, k->y, k->w, k->h, 10, g_premuto == k->id ? C_FILO : scelto ? C_ALTO : C_POZZO);
    if (scelto) bordo(k->x, k->y, k->w, k->h, 10, 2, C_INK);
}
static void disegna_alto(void) {                            // y 0..320: titolo, indirizzo, trovati
    char b[200];
    tavola(0, 0, 1024, 64, C_BARRA);
    for (int i = 0; i < g_nc; i++) if (g_c[i].id == K_INDIETRO) {
        if (g_premuto == K_INDIETRO) riquadro(12, 8, 48, 48, 10, C_ALTO);
        icona(22, 18, I_INDIETRO, C_INK);
        if (col_fuoco(K_INDIETRO)) bordo(10, 6, 52, 52, 10, 3, C_FUOCO);
    }
    scritta(76, 14, T(T_IMPOSTA), F_B28, C_INK);
    const char *st = S.fase == SAT_VIVO ? T(T_VIVO) : g_rete == R_PAUSA ? T(T_CADUTO) : g_rete == R_SPENTO ? "" : T(T_COLLEGO);
    if (st[0]) {
        const int w = larga(st, F_M17);
        scritta(1000 - w, 22, st, F_M17, C_MEDIO);
        disco(1000 - w - 16, 32, 5, S.fase == SAT_VIVO ? C_VIVO : g_rete == R_PAUSA ? C_ROSSO : C_AMBRA);
    }
    mostra();
    tavola(0, 64, 1024, 256, C_FONDO);
    riquadro(24, 72, 476, 244, 12, C_BARRA);
    riquadro(524, 72, 476, 244, 12, C_BARRA);
    scritta(44, 82, T(T_INDIRIZZO), F_M17, C_MEDIO);
    scritta(544, 86, T(T_TROVATI), F_M17, C_MEDIO);
    const int k = cerca_com(K_CAMPO);
    if (k >= 0) {
        const Com *q = &g_c[k];
        riquadro(q->x, q->y, q->w, q->h, 10, C_FONDO);
        bordo(q->x, q->y, q->w, q->h, 10, 2, g_errato ? C_ROSSO : g_scrive ? C_INK : C_FILO);
        const char *s = g_bozza.indirizzo;
        while (larga(s, F_B20) > q->w - 40) s++;             // la fine resta visibile mentre si scrive
        const int w = scritta(q->x + 16, q->y + 16, s, F_B20, C_INK);
        if (g_scrive) riquadro(q->x + 18 + w, q->y + 14, 2, 28, 0, C_AMBRA);
        contorno(q, 10);
    }
    if (g_errato) scritta_su(44, 180, 436, 2, T(g_bozza.indirizzo[0] ? T_IND_ERRATO : T_DA_FARE), F_M17, C_ROSSO);
    else if (g_guasto >= 0) { motivo(b, sizeof b); scritta_su(44, 180, 436, 2, b, F_M17, C_AMBRA); }
    else scritta_su(44, 180, 436, 2, T(T_AIUTO_IND), F_M17, C_FIOCO);
    for (int i = 0; i < g_nc; i++) {
        const Com *q = &g_c[i];
        if (q->id == K_COLLEGA) {
            riquadro(q->x, q->y, q->w, q->h, 10, g_premuto == q->id ? C_MEDIO : C_INK);
            scritta(q->x + (q->w - larga(T(T_COLLEGA), F_B20)) / 2, q->y + 14, T(T_COLLEGA), F_B20, C_FONDO);
            contorno(q, 10);
        } else if (q->id == K_CERCA) {
            if (g_premuto == q->id) riquadro(q->x, q->y, q->w, q->h, 10, C_ALTO);
            icona(q->x + 12, q->y + 10, I_CERCA, g_cerca >= 0 ? C_FIOCO : C_INK);
            if (col_fuoco(q->id)) bordo(q->x, q->y, q->w, q->h, 10, 3, C_FUOCO);
        } else if (q->id >= K_TROVATO && q->id < K_TROVATO + 3) {
            const Trovato *t = &g_tr[q->id - K_TROVATO];
            sceglibile(q, !strcmp(t->dove, g_bozza.indirizzo));
            const int w = larga(t->dove, F_M17);
            scritta_entro(q->x + 16, q->y + 15, t->nome, F_M20, C_INK, q->w - w - 48);
            scritta(q->x + q->w - w - 16, q->y + 17, t->dove, F_M17, C_MEDIO);
            contorno(q, 10);
        }
    }
    if (!g_ntr) scritta_su(544, 136, 436, 3, T(g_cercato ? T_NESSUNO : T_CERCO), F_M17, C_FIOCO);
    mostra();
}
static void disegna_basso(void) {                           // y 320..600: tastiera oppure tasti e aspetto
    tavola(0, 320, 1024, 280, g_scrive ? C_BARRA : C_FONDO);
    if (!g_scrive) {
        scritta(24, 334, T(T_TASTI), F_M17, C_MEDIO);
        scritta(24, 478, T(T_ASPETTO), F_M17, C_MEDIO);
        scritta_su(700, 514, 300, 3, T(T_COMPARE), F_M17, C_FIOCO);
    }
    for (int i = 0; i < g_nc; i++) {
        const Com *q = &g_c[i];
        if (q->id >= K_LETTERA) {
            const char c = k_lettere[q->id - K_LETTERA], s[2] = { c, 0 };
            riquadro(q->x, q->y, q->w, q->h, 9, g_premuto == q->id ? C_FILO : C_ALTO);
            if (c == '\b') icona(q->x + 32, q->y + 15, I_CANCELLA, C_INK);
            else scritta(q->x + (q->w - larga(s, F_B28)) / 2, q->y + 11, s, F_B28, C_INK);
            contorno(q, 9);
        } else if (q->id >= K_GRIGLIA && q->id < K_GRIGLIA + GRIGLIE) {
            const int g = q->id - K_GRIGLIA, nc = k_griglie[g][0], nr = k_griglie[g][1], scelto = g_bozza.griglia == g;
            char s[16];
            sceglibile(q, scelto);
            const int u = nc > 8 ? 6 : 8, p = u + 2, x0 = q->x + (q->w - nc * p + 2) / 2, y0 = q->y + 34 - (nr * p - 2) / 2;
            for (int j = 0; j < nc * nr; j++) riquadro(x0 + j % nc * p, y0 + j / nc * p, u, u, 2, scelto ? C_INK : C_FIOCO);
            nv_snprintf(s, sizeof s, "%d × %d", nc, nr);
            scritta(q->x + (q->w - larga(s, F_B20)) / 2, q->y + 65, s, F_B20, scelto ? C_INK : C_MEDIO);
            contorno(q, 10);
        } else if (q->id == K_IMMAGINI || q->id == K_TESTO) {
            const int t = q->id == K_TESTO, scelto = g_bozza.solo_testo == t;
            sceglibile(q, scelto);
            icona(q->x + 18, q->y + 22, t ? I_TESTO : I_IMMAGINE, scelto ? C_INK : C_FIOCO);
            scritta_entro(q->x + 62, q->y + 11, T(t ? T_SOLO_TESTO : T_IMMAGINI), F_B20, scelto ? C_INK : C_MEDIO, q->w - 74);
            scritta_entro(q->x + 62, q->y + 39, T(t ? T_SOLO_TESTO2 : T_IMMAGINI2), F_M17, C_MEDIO, q->w - 74);
            contorno(q, 10);
        }
    }
    mostra();
}

static int g_alto = 1, g_basso = 1;
static void disegna(void) {
    if (g_vista == V_IMPOSTA) {
        if (g_tutto || g_alto) disegna_alto();
        if (g_tutto || g_basso) disegna_basso();
        g_tutto = g_alto = g_basso = 0;
        return;
    }
    if (g_tutto) { nv_gfx_rect(0, BARRA_H, 1024, 600 - BARRA_H, NV_RGB(9, 10, 12)); g_barra = 1; S.sporchi = ~0ull; }
    if (g_barra) disegna_barra();
    if (S.bloccato) { if (g_tutto || S.sporchi) disegna_blocco(); }
    else for (int i = 0; i < sat_n(); i++) if (S.sporchi >> i & 1) disegna_tasto(i);
    S.sporchi = 0;
    g_tutto = g_barra = 0;
}
static void segna_com(int id) {                             // il comando id cambia aspetto
    if (g_vista == V_IMPOSTA) { if (id < K_GRIGLIA) g_alto = 1; else g_basso = 1; }
    else if (e_tasto(id)) S.sporchi |= 1ull << (id - K_TASTO);
    else if (id >= K_CIFRA && id < K_CIFRA + 10) S.sporchi = ~0ull;
    else g_barra = 1;
}

// ---- azioni --------------------------------------------------------------------------------------
static void avviso(int t, int ms) { g_avviso = t; g_avviso_t = ora() + ms; g_barra = 1; }
static void vai(int v) {
    rilascia_dita();
    g_vista = v; g_tutto = 1; g_scrive = g_errato = 0; g_premuto = K_NO;
    g_fuoco = v == V_IMPOSTA ? K_CAMPO : K_TASTO;
    if (v == V_IMPOSTA) { g_bozza = g_conf; if (S.luce >= 0 && S.luce < 50) nv_backlight(60); cerca(); }
    else if (S.luce >= 0) nv_backlight(S.luce < 10 ? 10 : S.luce);
}
static void applica(void) {
    char b[80];
    if (!indirizzo_valido(g_bozza.indirizzo, b, sizeof b)) { g_errato = 1; g_alto = 1; g_fuoco = K_CAMPO; return; }
    memset(g_bozza.indirizzo, 0, sizeof g_bozza.indirizzo);
    memcpy(g_bozza.indirizzo, b, strlen(b));
    g_conf = g_bozza;
    nv_save("pannello", &g_conf, sizeof g_conf);
    memset(g_ha_img, 0, sizeof g_ha_img);
    g_giro = 0; g_guasto = -1;
    vai(V_PANNELLO);
    disponi();
    S.px = g_conf.solo_testo ? 0 : LATO;
    if (S.fase == SAT_VIVO) sat_saluta();
    collega();
}
static void lettera(char c) {
    int n = (int)strlen(g_bozza.indirizzo);
    if (c == '\b') { if (n) g_bozza.indirizzo[n - 1] = 0; }
    else if (n < 69) { g_bozza.indirizzo[n] = c; g_bozza.indirizzo[n + 1] = 0; }
    g_errato = 0; g_alto = 1;
}
static int g_pag_t, g_pag_da;
static void indietro(void);
static void attiva(int id) {
    if (id == K_INGRANAGGIO) vai(V_IMPOSTA);
    else if (id == K_RIPROVA) { g_giro = 0; collega(); g_barra = 1; }
    else if (id == K_PAG_GIU || id == K_PAG_SU) { if (sat_cambia_pagina(id == K_PAG_SU)) { g_pag_t = ora() + 1500; g_pag_da = S.pagina; } }
    else if (id >= K_CIFRA && id < K_CIFRA + 10) sat_cifra(id - K_CIFRA);
    else if (id == K_INDIETRO) { g_scrive = 0; indietro(); }
    else if (id == K_CAMPO) { g_scrive = 1; g_tutto = 1; }
    else if (id == K_COLLEGA) applica();
    else if (id == K_CERCA) { cerca(); g_alto = 1; }
    else if (id >= K_TROVATO && id < K_TROVATO + 3) {
        const Trovato *t = &g_tr[id - K_TROVATO];
        memcpy(g_bozza.indirizzo, t->dove, strlen(t->dove) + 1);
        g_errato = g_scrive = 0; g_tutto = 1;
    } else if (id >= K_GRIGLIA && id < K_GRIGLIA + GRIGLIE) { g_bozza.griglia = (uint8_t)(id - K_GRIGLIA); g_basso = 1; }
    else if (id == K_IMMAGINI || id == K_TESTO) { g_bozza.solo_testo = id == K_TESTO; g_basso = 1; }
    else if (id >= K_LETTERA && id < K_LETTERA + 40) lettera(k_lettere[id - K_LETTERA]);
}

// Un tasto resta premuto finche' lo tiene almeno un dito (o la tastiera): verso Companion va un solo giu' e un solo su.
static void tasto(int i, int giu) {
    if (i < 0 || i >= SAT_TASTI_MAX) return;
    if (giu) {
        if (g_giu[i] || sat_premi(i, 1)) g_giu[i]++;
    } else if (g_giu[i] && !--g_giu[i]) sat_premi(i, 0);
    S.sporchi |= 1ull << i;
}

// ---- dita ----------------------------------------------------------------------------------------
typedef struct { int su, x, y, id; } Dito;
static Dito g_d[5];
static int g_tasto_kb = -1;                                 // tasto tenuto giu' dalla tastiera
static void rilascia_dita(void) {
    for (int i = 0; i < SAT_TASTI_MAX; i++) if (g_giu[i]) { g_giu[i] = 0; sat_premi(i, 0); S.sporchi |= 1ull << i; }
    for (int i = 0; i < 5; i++) if (e_tasto(g_d[i].id)) g_d[i].id = K_NO;      // il dito ancora giu' non fa piu' niente
    g_tasto_kb = -1;
}
static void dito_giu(Dito *d) {
    d->id = sotto(d->x, d->y);
    if (g_tastiera) { g_tastiera = 0; segna_com(g_fuoco); }
    if (e_tasto(d->id) && g_vista == V_PANNELLO) {
        if (S.fase != SAT_VIVO) { d->id = K_NO; return; }
        tasto(d->id - K_TASTO, 1);
    } else if (d->id) { g_premuto = d->id; segna_com(d->id); }
    else if (g_scrive) { g_scrive = 0; g_tutto = 1; }
}
static void dito_su(Dito *d) {
    const int id = d->id;
    d->id = K_NO;
    if (!id) return;
    if (e_tasto(id) && g_vista == V_PANNELLO) { tasto(id - K_TASTO, 0); return; }
    if (g_premuto != id) return;
    g_premuto = K_NO;
    segna_com(id);
    if (sotto(d->x, d->y) == id) { attiva(id); if (id < K_LETTERA) g_fuoco = id; }
}
// Il sistema da' i punti, non quale dito sia: ogni punto va al dito piu' vicino di un attimo prima.
static void dita(void) {
    int n = nv_touch_count(), px[5], py[5], preso[5] = { 0 };
    if (n > 5) n = 5;
    int m = 0;
    for (int i = 0; i < n; i++) if (nv_touch_at(i, &px[m], &py[m])) m++;
    for (int i = 0; i < 5; i++) {
        Dito *d = &g_d[i];
        if (!d->su) continue;
        int meglio = -1, dist = 150 * 150;
        for (int j = 0; j < m; j++) {
            const int q = (px[j] - d->x) * (px[j] - d->x) + (py[j] - d->y) * (py[j] - d->y);
            if (!preso[j] && q < dist) { dist = q; meglio = j; }
        }
        if (meglio >= 0) { preso[meglio] = 1; d->x = px[meglio]; d->y = py[meglio]; }
        else { d->su = 0; dito_su(d); }
    }
    for (int j = 0; j < m; j++) if (!preso[j]) for (int i = 0; i < 5; i++) if (!g_d[i].su) {
        g_d[i] = (Dito){ 1, px[j], py[j], K_NO };
        dito_giu(&g_d[i]);
        break;
    }
}

// ---- tastiera ------------------------------------------------------------------------------------
static int g_esc_t = -10000;
static void metti_fuoco(int id) { segna_com(g_fuoco); g_fuoco = id; g_tastiera = 1; segna_com(id); }
static void sposta(int dx, int dy) {
    const int k = cerca_com(g_fuoco);
    if (!g_tastiera || k < 0) { metti_fuoco(k >= 0 ? g_fuoco : g_nc ? g_c[0].id : K_NO); return; }
    const Com *a = &g_c[k];
    int meglio = -1, punti = 1 << 30;
    for (int i = 0; i < g_nc; i++) {
        const Com *b = &g_c[i];
        const int ax = a->x + a->w / 2, ay = a->y + a->h / 2, bx = b->x + b->w / 2, by = b->y + b->h / 2;
        const int avanti = dx ? (bx - ax) * dx : (by - ay) * dy;
        int lato = dx ? by - ay : bx - ax;
        if (lato < 0) lato = -lato;
        if (i == k || avanti <= 4 || (dx && lato > (a->h + b->h) / 2)) continue;
        const int p = avanti + lato * 3;
        if (p < punti) { punti = p; meglio = i; }
    }
    if (meglio >= 0) metti_fuoco(g_c[meglio].id);
}
static void giro_fuoco(int verso) {
    if (!g_nc) return;
    int k = cerca_com(g_fuoco);
    if (g_vista == V_PANNELLO && !S.bloccato && e_tasto(g_fuoco)) k = verso > 0 ? sat_n() - 1 : 0;   // la griglia e' una tappa sola: dentro si va con le frecce
    k = (k + verso + g_nc) % g_nc;
    if (g_vista == V_PANNELLO && !S.bloccato && e_tasto(g_c[k].id)) k = 0;
    metti_fuoco(g_c[k].id);
}
static void indietro(void) {
    if (g_vista == V_IMPOSTA) {
        if (g_scrive) { g_scrive = 0; g_tutto = 1; }
        else if (g_conf.indirizzo[0]) vai(V_PANNELLO);
        else g_fuori_t = -1;                                 // niente da perdere: si esce subito
        return;
    }
    if (g_fuori_t && ora() - g_fuori_t < 3000) g_fuori_t = -1;
    else { g_fuori_t = ora() | 1; avviso(T_ESCI, 3000); }
}
static void tasto_giu(int u, int mod) {
    const int shift = mod & 0x22;
    if (u == 0x29) { g_esc_t = ora(); indietro(); return; }
    if (u == 0x2B) { giro_fuoco(shift ? -1 : 1); return; }
    if (u >= 0x4F && u <= 0x52) { sposta((u == 0x4F) - (u == 0x50), (u == 0x51) - (u == 0x52)); return; }
    if (g_vista == V_IMPOSTA && (g_fuoco == K_CAMPO || g_scrive)) {
        char c = 0;
        if (u >= 0x04 && u <= 0x1D) c = (char)('a' + u - 0x04);
        else if (u >= 0x1E && u <= 0x26 && !shift) c = (char)('1' + u - 0x1E);
        else if (u == 0x27 && !shift) c = '0';
        else if (u >= 0x59 && u <= 0x61) c = (char)('1' + u - 0x59);
        else if (u == 0x62) c = '0';
        else if (u == 0x37 || u == 0x63) c = shift ? ':' : '.';     // il due punti: Maiusc+. in italiano...
        else if (u == 0x33 && shift) c = ':';                       // ...Maiusc+; sulle tastiere americane
        else if (u == 0x2D || u == 0x38 || u == 0x56) c = '-';
        else if (u == 0x2A) c = '\b';
        if (c) { if (!g_tastiera) metti_fuoco(K_CAMPO); lettera(c); return; }
        if (u == 0x28 || u == 0x58) { applica(); return; }
    }
    if (g_vista == V_PANNELLO) {
        const int cifra = u >= 0x1E && u <= 0x26 ? u - 0x1D : u == 0x27 || u == 0x62 ? 0 : u >= 0x59 && u <= 0x61 ? u - 0x58 : -1;
        if (S.bloccato && cifra >= 0) { sat_cifra(cifra); return; }
        if (u == 0x4B || u == 0x4E) { if (pag_ok()) attiva(u == 0x4E ? K_PAG_SU : K_PAG_GIU); return; }
    }
    if (u == 0x28 || u == 0x2C || u == 0x58) {
        if (!g_tastiera || cerca_com(g_fuoco) < 0) { sposta(0, 1); return; }
        if (e_tasto(g_fuoco) && g_vista == V_PANNELLO) {
            if (g_tasto_kb < 0 && S.fase == SAT_VIVO) { g_tasto_kb = g_fuoco - K_TASTO; tasto(g_tasto_kb, 1); }
        } else attiva(g_fuoco);
    }
}
static void tastiera(void) {
    static uint8_t prima[8];
    static int np, rip, rip_t;
    uint8_t b[8] = { 0 };
    int n = nv_kbd_state(b, sizeof b);
    if (n < 0) n = 0;
    if (n > 6) n = 6;
    int invio = 0, tenuto = 0;
    for (int i = 1; i <= n; i++) {
        int c = 0;
        for (int j = 1; j <= np; j++) if (prima[j] == b[i]) c = 1;
        if (!c && b[i] > 3) {
            disponi();
            tasto_giu(b[i], b[0]);
            if ((b[i] >= 0x4F && b[i] <= 0x52) || b[i] == 0x2A) { rip = b[i]; rip_t = ora() + 400; }
        }
        if (b[i] == 0x28 || b[i] == 0x2C || b[i] == 0x58) invio = 1;
        if (b[i] == rip) tenuto = 1;
    }
    if (!tenuto) rip = 0;
    else if (rip && ora() - rip_t > 0) { disponi(); tasto_giu(rip, b[0]); rip_t = ora() + 90; }
    if (!invio && g_tasto_kb >= 0) { const int k = g_tasto_kb; g_tasto_kb = -1; tasto(k, 0); }
    memcpy(prima, b, sizeof prima);
    np = n;
}

#ifdef NV_SIM
int pannello_trova(int id, int *x, int *y) {                // per le prove: il centro del comando id
    disponi();
    const int k = cerca_com(id);
    if (k < 0) return 0;
    *x = g_c[k].x + g_c[k].w / 2; *y = g_c[k].y + g_c[k].h / 2;
    return 1;
}
#endif

NV_EXPORT("run")
void run(void) {
    char l[8] = "";
    nv_lang(l, sizeof l);
    static const char *const LINGUE[] = { "en", "it", "es", "fr", "de" };
    for (int i = 0; i < 5; i++) if (!strncmp(l, LINGUE[i], 2)) g_lingua = i;
    carica();
    nv_gfx_persist(1);
    vai(g_conf.indirizzo[0] ? V_PANNELLO : V_IMPOSTA);
    disponi();
    { const int v = g_vista; g_vista = V_PANNELLO; disponi(); g_vista = v; }     // misura la griglia anche se si parte dalle impostazioni
    S.px = g_conf.solo_testo ? 0 : LATO;
    S.px_rgb = 96;                                          // RGB grezzo: 37 KB di base64 a tasto, oltre non passa dalla coda del sistema
    S.luce = -1;
    collega();
    const int avvio = ora();
    int rifai = avvio + 250, fase = -1, stato = -1, blocco = 0, luce = -1;
    while (nv_gfx_present()) {
        const int t = ora();
        if (nv_gfx_back() && t - g_esc_t > 400) { disponi(); indietro(); }        // Esc arriva anche come gesto: conta una volta
        if (g_fuori_t < 0) break;
        rete();
        if (cerca_passo() && g_vista == V_IMPOSTA) g_alto = 1;
        disponi();
        dita();
        disponi();
        tastiera();
        if (S.bloccato != blocco) {
            blocco = S.bloccato; g_tutto = 1;
            rilascia_dita();
            g_fuoco = blocco ? K_CIFRA + 1 : K_TASTO;
        }
        if (S.luce != luce) { luce = S.luce; if (luce >= 0 && g_vista == V_PANNELLO) nv_backlight(luce < 10 ? 10 : luce); }
        if (S.fase != fase || g_rete != stato || S.cambiato) {
            if (g_vista == V_IMPOSTA) g_alto = 1;
            fase = S.fase; stato = g_rete; S.cambiato = 0; g_barra = 1;
        }
        if (g_rete == R_PAUSA) { const int s = (g_riprova_t - t + 999) / 1000; if (s != g_sec) { g_sec = s; g_barra = 1; } }
        if (g_avviso >= 0 && t - g_avviso_t > 0) { g_avviso = -1; g_barra = 1; }
        if (g_pag_t && t - g_pag_t > 0) { g_pag_t = 0; if (S.fase == SAT_VIVO && S.pagina == g_pag_da) avviso(T_PAGINA_NO, 5000); }
        if (S.azzera) { S.azzera = 0; memset(g_ha_img, 0, sizeof g_ha_img); }
        if (S.px_chiesti) prepara_immagini();
        // mentre la finestra si apre i primi fotogrammi possono andare persi: si ridisegna tutto nel primo secondo e mezzo
        if (rifai && t - rifai > 0) { g_tutto = 1; rifai = t - avvio < 1500 ? t + 250 : 0; }
        disponi();
        disegna();
    }
    rilascia_dita();
    if (S.fase == SAT_VIVO) { sat_saluta(); nv_sleep_ms(80); }                    // il tempo di far partire i rilasci e il saluto
    if (g_ws >= 0) nv_ws_close(g_ws);
    if (g_cerca >= 0) nv_http_close(g_cerca);
}
