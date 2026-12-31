// sat.c - vedi sat.h.
#include "sat.h"
#include <string.h>
#include "nucleo_sdk.h"

Sat S;
static char g_riga[SAT_RIGA_MAX + 1];
static int  g_n, g_butta, g_a_capo;     // riga in corso, si butta fino all'a capo, visto almeno un a capo
static char g_pool[SAT_ATTESA_POOL];
static int  g_ricevuto, g_ping, g_ping_t, g_fase_t, g_pong;

int sat_n(void) { return S.colonne * S.righe; }
int sat_attesa_max(void) {
    const int k = SAT_ATTESA_POOL / (sat_n() > 0 ? sat_n() : 1);
    return k < SAT_ATTESA_MAX ? k : SAT_ATTESA_MAX;
}
char *sat_attesa(int t) { return g_pool + (long)t * sat_attesa_max(); }

// ---- pezzi di testo con lunghezza ----------------------------------------------------------------
typedef struct { const char *p; int n; } Pezzo;
static int uguale(Pezzo a, const char *b) { const int n = (int)strlen(b); return a.n == n && !memcmp(a.p, b, (size_t)n); }
static int inizia(Pezzo a, const char *b) { const int n = (int)strlen(b); return a.n >= n && !memcmp(a.p, b, (size_t)n); }
static int contiene(Pezzo a, const char *b) {
    const int n = (int)strlen(b);
    for (int i = 0; i + n <= a.n; i++) if (!memcmp(a.p + i, b, (size_t)n)) return 1;
    return 0;
}
// intero senza segno limitato a max; -1 se non e' un numero
static int numero(Pezzo a, int max) {
    int v = 0;
    if (a.n < 1) return -1;
    for (int i = 0; i < a.n; i++) {
        if (a.p[i] < '0' || a.p[i] > '9') return -1;
        v = v * 10 + (a.p[i] - '0');
        if (v > max) return -1;
    }
    return v;
}
static int vero(Pezzo a) { return uguale(a, "1") || uguale(a, "true"); }
static void copia_pulita(char *o, int cap, Pezzo a) {
    int n = 0;
    for (int i = 0; i < a.n && n < cap - 1; i++) o[n++] = (unsigned char)a.p[i] < 32 ? ' ' : a.p[i];
    while (n > 0 && ((unsigned char)o[n - 1] & 0xC0) == 0x80 && n == cap - 1) n--;     // non tagliare un carattere a meta'
    if (n > 0 && n == cap - 1 && (unsigned char)o[n - 1] >= 0xC0) n--;
    o[n] = 0;
}

// il prossimo CHIAVE=valore o CHIAVE="valore con spazi"; 0 = fine. Una parola sola ha valore vuoto.
static int prossimo(Pezzo *r, Pezzo *k, Pezzo *v) {
    while (r->n && *r->p == ' ') { r->p++; r->n--; }
    if (!r->n) return 0;
    k->p = r->p; k->n = 0; v->p = r->p; v->n = 0;
    while (r->n && *r->p != ' ' && *r->p != '=') { r->p++; r->n--; k->n++; }
    if (!r->n || *r->p == ' ') return 1;
    r->p++; r->n--;
    const int virgolette = r->n && *r->p == '"';
    if (virgolette) { r->p++; r->n--; }
    v->p = r->p;
    const char *f = r->n ? memchr(r->p, virgolette ? '"' : ' ', (size_t)r->n) : 0;
    v->n = f ? (int)(f - r->p) : r->n;
    r->p += v->n; r->n -= v->n;
    if (virgolette && r->n) { r->p++; r->n--; }
    return 1;
}

static int esa(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
static int colore(Pezzo v, uint32_t *o) {
    uint32_t c = 0;
    if (v.n == 7 && v.p[0] == '#') {
        for (int i = 1; i < 7; i++) { const int e = esa(v.p[i]); if (e < 0) return 0; c = c << 4 | (uint32_t)e; }
        *o = c;
        return 1;
    }
    if (inizia(v, "rgb(") || inizia(v, "rgba(")) {
        int i = v.p[3] == 'a' ? 5 : 4;
        for (int k = 0; k < 3; k++) {
            int x = 0, cifre = 0;
            for (; i < v.n && v.p[i] >= '0' && v.p[i] <= '9' && cifre < 3; i++, cifre++) x = x * 10 + v.p[i] - '0';
            if (!cifre || x > 255) return 0;
            c = c << 8 | (uint32_t)x;
            i++;
        }
        *o = c;
        return 1;
    }
    return 0;
}

static int b64v(char c) { return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1; }
static void testo64(char *o, int cap, Pezzo v) {
    uint32_t acc = 0;
    int bit = 0, n = 0;
    char b[SAT_TESTO * 2];
    int m = 0;
    for (int i = 0; i < v.n && m < (int)sizeof b; i++) {
        const int x = b64v(v.p[i]);
        if (x < 0) break;
        acc = acc << 6 | (uint32_t)x; bit += 6;
        if (bit >= 8) { bit -= 8; b[m++] = (char)(acc >> bit & 255); }
    }
    for (int i = 0; i < m && n < cap - 1; i++) {
        char c = b[i];
        if (c == '\\' && i + 1 < m && b[i + 1] == 'n') { c = '\n'; i++; }
        else if (c == '\r' || c == 0) continue;
        else if ((unsigned char)c < 32 && c != '\n') c = ' ';
        o[n++] = c;
    }
    if (n == cap - 1) while (n > 0 && (unsigned char)o[n - 1] >= 0x80) n--;            // coda forse spezzata
    o[n] = 0;
}

// ---- uscita --------------------------------------------------------------------------------------
static void rompi(int errore) { if (S.fase != SAT_ROTTO) { S.fase = SAT_ROTTO; S.errore = errore; S.cambiato = 1; } }
static int manda(const char *riga) {
    if (S.fase == SAT_FERMO || S.fase == SAT_ROTTO) return 0;
    if (sat_invia(riga, (int)strlen(riga))) return 1;
    rompi(SAT_E_INVIO);              // un rilascio perso lascerebbe un tasto premuto: meglio ricominciare
    return 0;
}
int sat_premi(int k, int giu) {
    char b[96];
    if (S.fase != SAT_VIVO || (giu && S.bloccato) || k < 0 || k >= sat_n()) return 0;     // il rilascio passa anche col blocco appena arrivato
    nv_snprintf(b, sizeof b, "KEY-PRESS DEVICEID=%s KEY=%d PRESSED=%s\n", S.id, k, giu ? "true" : "false");
    return manda(b);
}
int sat_cambia_pagina(int avanti) {
    char b[80];
    if (S.fase != SAT_VIVO || S.bloccato || !S.cambia_pagina) return 0;
    nv_snprintf(b, sizeof b, "CHANGE-PAGE DEVICEID=%s DIRECTION=%d\n", S.id, avanti ? 1 : 0);
    return manda(b);
}
int sat_cifra(int c) {
    char b[80];
    if (S.fase != SAT_VIVO || !S.bloccato || c < 0 || c > 9) return 0;
    nv_snprintf(b, sizeof b, "PINCODE-KEY DEVICEID=%s KEY=%d\n", S.id, c);
    return manda(b);
}
void sat_saluta(void) { manda("QUIT\n"); }

static void aggiungi(int ora) {
    char b[400], x[160];
    if (S.api >= 1018) manda("CLIENT-INFO NAME=\"NucleoOS P4\" APP_NAME=\"NucleoOS Control Panel\" APP_VERSION=\"1.0.0\"\n");
    S.cambia_pagina = S.api >= 1010;
    S.px_chiesti = S.px <= 0 ? 0 : S.png || S.px < S.px_rgb ? S.px : S.px_rgb;
    x[0] = 0;
    if (S.api >= 1010)
        nv_snprintf(x, sizeof x, " SERIAL=\"nucleoos:%s\" SERIAL_IS_UNIQUE=true CAN_CHANGE_PAGE=\"Change page from the panel\"%s",
                    S.id, S.png && S.px_chiesti ? " BITMAP_FORMAT=png" : "");
    nv_snprintf(b, sizeof b, "ADD-DEVICE DEVICEID=%s PRODUCT_NAME=\"NucleoOS P4\" KEYS_TOTAL=%d KEYS_PER_ROW=%d BITMAPS=%d "
                "COLORS=hex TEXT=true TEXT_STYLE=true BRIGHTNESS=true%s%s\n",
                S.id, sat_n(), S.colonne, S.px_chiesti, S.api >= 1008 ? " PINCODE_LOCK=FULL" : "", x);
    S.fase = SAT_AGGIUNGE;
    g_fase_t = ora;
    S.cambiato = 1;
    manda(b);
}

// ---- righe in arrivo -----------------------------------------------------------------------------
static void begin(Pezzo r, int ora) {
    Pezzo k, v;
    if (S.fase != SAT_ASPETTA_BEGIN) return;
    int mag = -1, min = 0;
    while (prossimo(&r, &k, &v)) {
        if (uguale(k, "CompanionVersion")) copia_pulita(S.versione, sizeof S.versione, v);
        if (uguale(k, "ApiVersion")) {
            const char *a = memchr(v.p, '.', (size_t)v.n);
            Pezzo m = { v.p, a ? (int)(a - v.p) : v.n };
            mag = numero(m, 99);
            if (a) {
                Pezzo q = { a + 1, v.n - m.n - 1 };
                const char *c = q.n ? memchr(q.p, '.', (size_t)q.n) : 0;
                if (c) q.n = (int)(c - q.p);
                min = numero(q, 999);
            }
        }
    }
    if (mag < 0 || min < 0) { rompi(SAT_E_NON_COMPANION); return; }
    S.api = mag * 1000 + min;
    if (S.api < 1005) { rompi(SAT_E_VECCHIO); return; }          // BITMAPS a misura solo dalla 1.5
    if (S.api >= 1010) { S.fase = SAT_ASPETTA_CAPS; g_fase_t = ora; }
    else aggiungi(ora);
}

static void caps(Pezzo r, int ora) {
    Pezzo k, v;
    if (S.fase != SAT_ASPETTA_CAPS) return;
    while (prossimo(&r, &k, &v)) if (uguale(k, "BITMAP_FORMATS")) S.png = contiene(v, "png");
    aggiungi(ora);
}

static void rifiuto(Pezzo r) {
    Pezzo k, v, m = { "", 0 };
    while (prossimo(&r, &k, &v)) if (uguale(k, "MESSAGE")) m = v;
    if (contiene(m, "encrypted connection")) { copia_pulita(S.messaggio, sizeof S.messaggio, m); rompi(SAT_E_CIFRATO); }
    else if (contiene(m, "blocked")) { copia_pulita(S.messaggio, sizeof S.messaggio, m); rompi(SAT_E_BLOCCATO); }
    else if (S.fase == SAT_AGGIUNGE) {
        copia_pulita(S.messaggio, sizeof S.messaggio, m);
        // in attesa del si' in Companion: il canale resta aperto, lo chiudera' lui quando approva
        if (contiene(m, "Waiting for approval")) { S.fase = SAT_IN_ATTESA_OK; S.cambiato = 1; }
        else rompi(SAT_E_RIFIUTO);
    }
}

// "12" oppure "1/3" (riga/colonna)
static int indice(Pezzo v) {
    const char *b = v.n ? memchr(v.p, '/', (size_t)v.n) : 0;
    if (!b) { const int k = numero(v, SAT_TASTI_MAX); return k < sat_n() ? k : -1; }
    const Pezzo a = { v.p, (int)(b - v.p) }, c = { b + 1, v.n - (int)(b - v.p) - 1 };
    const int rr = numero(a, 99), cc = numero(c, 99);
    return rr < 0 || cc < 0 || rr >= S.righe || cc >= S.colonne ? -1 : rr * S.colonne + cc;
}

static void immagine(int k, Pezzo v) {
    SatTasto *t = &S.t[k];
    int tipo = SAT_IMG_RGB;
    if (inizia(v, "data:")) {
        tipo = SAT_IMG_PNG;
        const char *c = memchr(v.p, ',', (size_t)(v.n < 64 ? v.n : 64));
        if (!c || !inizia(v, "data:image/png;base64")) { t->rotta = 1; t->attesa = SAT_IMG_NO; S.scartate++; return; }
        v.n -= (int)(c + 1 - v.p); v.p = c + 1;
    }
    if (v.n < 4 || v.n > sat_attesa_max()) { t->rotta = 1; t->attesa = SAT_IMG_NO; S.scartate++; return; }
    memcpy(sat_attesa(k), v.p, (size_t)v.n);
    t->attesa = (uint8_t)tipo; t->attesa_n = v.n;              // una nuova prende il posto di quella non ancora disegnata
}

static void key_state(Pezzo r) {
    Pezzo a = r, k, v;
    int i = -1;
    while (prossimo(&a, &k, &v)) if (uguale(k, "KEY")) { i = indice(v); break; }
    if (i < 0) { S.scartate++; return; }
    SatTasto *t = &S.t[i];
    t->visto = 1;
    while (prossimo(&r, &k, &v)) {
        uint32_t c;
        if (uguale(k, "BITMAP")) { if (S.px_chiesti) immagine(i, v); }
        else if (uguale(k, "PRESSED")) t->premuto = (uint8_t)vero(v);
        else if (uguale(k, "COLOR")) { if (colore(v, &c)) { t->colore = c; t->ha_colore = 1; } }
        else if (uguale(k, "TEXTCOLOR")) { if (colore(v, &c)) t->colore_testo = c; }
        else if (uguale(k, "TEXT")) testo64(t->testo, sizeof t->testo, v);
        else if (uguale(k, "FONT_SIZE")) { const int f = numero(v, 200); t->corpo = (uint8_t)(f < 0 ? 0 : f); }
        else if (uguale(k, "LOCATION")) {
            const char *b = memchr(v.p, '/', (size_t)v.n);
            const Pezzo p = { v.p, b ? (int)(b - v.p) : 0 };
            const int pg = numero(p, 9999);
            if (pg > 0 && pg != S.pagina) { S.pagina = pg; S.cambiato = 1; }
        }
    }
    S.sporchi |= 1ull << i;
}

static void svuota(void) {
    for (int i = 0; i < SAT_TASTI_MAX; i++) { memset(&S.t[i], 0, sizeof S.t[i]); S.t[i].colore_testo = 0xFFFFFF; }
    S.sporchi = ~0ull;
}

static int e_mio(Pezzo r) {
    Pezzo k, v;
    while (prossimo(&r, &k, &v)) if (uguale(k, "DEVICEID")) return uguale(v, S.id);
    return 0;
}

static void riga(int ora) {
    int n = g_n;
    g_n = 0;
    while (n && (g_riga[n - 1] == '\r' || g_riga[n - 1] == ' ')) n--;
    if (!n) return;
    S.righe_viste++;
    Pezzo r = { g_riga, n }, cmd = { g_riga, 0 }, k, v;
    while (r.n && *r.p != ' ') { r.p++; r.n--; cmd.n++; }
    if (uguale(cmd, "BEGIN")) { begin(r, ora); return; }
    if (S.fase == SAT_ASPETTA_BEGIN) { if (S.righe_viste > 3) rompi(SAT_E_NON_COMPANION); return; }
    if (uguale(cmd, "PING")) {
        char b[160] = "PONG";
        const int m = r.n < 150 ? r.n : 150;
        memcpy(b + 4, r.p, (size_t)m);
        b[4 + m] = '\n'; b[5 + m] = 0;
        for (int i = 4; i < 4 + m; i++) if ((unsigned char)b[i] < 32) b[i] = ' ';
        manda(b);
    } else if (uguale(cmd, "PONG")) {
        if (!g_pong) { g_pong = 1; S.ritardo = ora - g_ping_t; }
    } else if (uguale(cmd, "CAPS")) caps(r, ora);
    else if (uguale(cmd, "ERROR")) rifiuto(r);
    else if (uguale(cmd, "ADD-DEVICE")) {
        while (r.n && *r.p == ' ') { r.p++; r.n--; }
        if (inizia(r, "OK")) { if (S.fase == SAT_AGGIUNGE) { S.fase = SAT_VIVO; S.errore = SAT_E_NO; S.cambiato = 1; S.sporchi = ~0ull; } }
        else if (inizia(r, "ERROR")) rifiuto(r);
    } else if (S.fase == SAT_VIVO || S.fase == SAT_AGGIUNGE) {
        if (!e_mio(r)) return;                                 // comandi ignoti e superfici d'altri: si ignorano
        if (uguale(cmd, "KEY-STATE")) key_state(r);
        else if (uguale(cmd, "KEYS-CLEAR")) { svuota(); S.azzera = 1; }
        else if (uguale(cmd, "BRIGHTNESS")) {
            while (prossimo(&r, &k, &v)) if (uguale(k, "VALUE")) { const int l = numero(v, 100); if (l >= 0) { S.luce = l; S.cambiato = 1; } }
        } else if (uguale(cmd, "LOCKED-STATE")) {
            while (prossimo(&r, &k, &v)) {
                if (uguale(k, "LOCKED")) S.bloccato = vero(v);
                else if (uguale(k, "CHARACTER_COUNT")) { const int c = numero(v, 32); S.cifre = c < 0 ? 0 : c; }
            }
            S.cambiato = 1; S.sporchi = ~0ull;
        }
    }
}

// La documentazione vuole un a capo in fondo a ogni riga, ma non dice se vale anche per i messaggi WebSocket. Se un
// messaggio nuovo comincia con un comando mentre la riga in corso non ha avuto il suo a capo, quella riga era finita.
static int comincia_comando(const char *p, int n) {
    static const char *const k[] = { "BEGIN ", "CAPS ", "PING", "PONG", "KEY-STATE ", "KEYS-CLEAR ", "BRIGHTNESS ", "LOCKED-STATE ",
                                     "ADD-DEVICE ", "CLIENT-INFO ", "ERROR ", "DEVICE-CONFIG ", "KEY-PRESS ", "CHANGE-PAGE ", 0 };
    const Pezzo a = { p, n };
    for (int i = 0; k[i]; i++) if (inizia(a, k[i])) return 1;
    return 0;
}

void sat_ricevi(const char *p, int n, int ora) {
    if (S.fase == SAT_FERMO || S.fase == SAT_ROTTO || n <= 0) return;
    g_ricevuto = ora;
    if (g_n && !g_a_capo && g_riga[g_n - 1] != ' ' && comincia_comando(p, n)) riga(ora);
    while (n > 0 && S.fase != SAT_ROTTO) {
        const char *f = memchr(p, '\n', (size_t)n);
        const int m = f ? (int)(f - p) : n;
        if (!g_butta) {
            if (g_n + m > SAT_RIGA_MAX) { g_butta = 1; g_n = 0; S.scartate++; }
            else { memcpy(g_riga + g_n, p, (size_t)m); g_n += m; }
        }
        if (f) {
            g_a_capo = 1;
            if (g_butta) g_butta = 0; else riga(ora);
            p += m + 1; n -= m + 1;
        } else n = 0;
    }
}

void sat_apri(int ora) {
    S.errore = SAT_E_NO; S.messaggio[0] = S.versione[0] = 0;
    S.api = S.png = S.cambia_pagina = S.px_chiesti = S.bloccato = S.cifre = S.pagina = 0;
    S.luce = S.ritardo = -1;
    S.righe_viste = S.scartate = 0;
    S.fase = SAT_ASPETTA_BEGIN;
    S.cambiato = 1;
    svuota();
    g_n = g_butta = g_a_capo = 0;
    g_ricevuto = g_fase_t = g_ping = ora;
    g_pong = 1;
}
void sat_chiudi(void) {
    S.fase = SAT_FERMO; S.bloccato = 0; S.cambiato = 1; S.sporchi = ~0ull;
    for (int i = 0; i < SAT_TASTI_MAX; i++) S.t[i].premuto = S.t[i].attesa = 0;
    g_n = g_butta = 0;
}

void sat_tempo(int ora) {
    if (S.fase == SAT_FERMO || S.fase == SAT_ROTTO) return;
    if (g_n && !g_a_capo && ora - g_ricevuto > 250) riga(ora);          // canale che non usa gli a capo
    if (S.fase == SAT_ASPETTA_BEGIN && ora - g_fase_t > 5000) { rompi(SAT_E_NON_COMPANION); return; }
    if (S.fase == SAT_ASPETTA_CAPS && ora - g_fase_t > 700) aggiungi(ora);
    if (S.fase == SAT_AGGIUNGE && ora - g_fase_t > 6000) { rompi(SAT_E_MUTO); return; }
    if (ora - g_ricevuto > 7000) { rompi(SAT_E_MUTO); return; }
    if (S.fase != SAT_ASPETTA_BEGIN && ora - g_ping >= 2000) {
        g_ping = ora;
        if (g_pong) { g_pong = 0; g_ping_t = ora; }
        manda("PING nucleo\n");
    }
}
