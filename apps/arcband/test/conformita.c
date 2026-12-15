// conformita.c - rete.c contro i pacchetti veri della band di ARCADIA 32 (la guida test/conformita.py).
//
//   conformita leggi <file>   ogni riga "gruppo esadecimale": rete.c riceve il pacchetto; dopo ognuno stampa una riga JSON con
//                             quello che ha capito (il nodo del mittente: nome, capacita', capo, vita; la linea del tempo; il
//                             trasporto; la nomina; gli eventi consegnati: mittente, tipo, battito, dati)
//   conformita scrivi         rete.c scrive un annuncio, un evento e una nomina: una riga esadecimale per pacchetto
//   conformita risposte       l'orologio accetta le risposte vecchie e le proprie, scarta quelle per un'altra scheda
//
// rete.c e' compilato cosi' com'e' (nessun accesso ai suoi interni): si guarda solo cio' che espone.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../rete.h"

#define IO 0x7E57C0DEu                 // il nostro id: nessuna scheda vera lo usa

static char g_ev[8192];                 // gli eventi consegnati dall'ultimo pacchetto, gia' in JSON
static size_t g_ev_n;
static void su_evento(void *ctx, const RtEvento *e) {
    (void)ctx;
    char d[2 * RT_DATI_EVENTO + 1];
    for (int i = 0; i < e->n; i++) sprintf(d + 2 * i, "%02x", e->dati[i]);
    d[2 * e->n] = 0;
    g_ev_n += (size_t)snprintf(g_ev + g_ev_n, sizeof g_ev - g_ev_n, "%s{\"da\":\"%08x\",\"tipo\":%d,\"battito\":%lld,\"dati\":\"%s\"}",
                               g_ev_n ? "," : "", e->da, e->tipo, (long long)e->battito, d);
}
static int non_manda(void *ctx, uint32_t ind, const uint8_t *p, int n) { (void)ctx; (void)ind; (void)p; (void)n; return 1; }

static void json_nome(char *o, const char *s) {        // il nome come stringa JSON (byte latin-1 -> \u00xx)
    *o++ = '"';
    for (; *s; s++) {
        const unsigned char c = (unsigned char)*s;
        if (c < 32 || c >= 127 || c == '"' || c == '\\') o += sprintf(o, "\\u%04x", c);
        else *o++ = (char)c;
    }
    *o++ = '"'; *o = 0;
}

static int leggi(const char *file) {
    FILE *f = fopen(file, "r");
    if (!f) { perror(file); return 1; }
    static Rete reti[256];
    static int pronta[256];
    char riga[600];
    int k = 0;
    while (fgets(riga, sizeof riga, f)) {
        int g = 0; char hex[520] = "";
        if (sscanf(riga, "%d %519s", &g, hex) != 2 || g < 0 || g > 255) continue;
        uint8_t p[260]; int n = 0;
        for (const char *h = hex; h[0] && h[1] && n < (int)sizeof p; h += 2) { unsigned v; sscanf(h, "%2x", &v); p[n++] = (uint8_t)v; }
        Rete *r = &reti[g];
        if (!pronta[g]) {                               // una sessione per gruppo, ascolto puro: non manda niente
            rete_avvia(r, IO, "PROVA", RT_CAP_SCHERMO, (uint8_t)g, non_manda, 0, 1);
            r->su_evento = su_evento;
            pronta[g] = 1;
        }
        g_ev_n = 0; g_ev[0] = 0;
        const int64_t ora = 1000000 + (int64_t)k * 1000;   // un pacchetto al millisecondo: nessuno scade
        rete_ricevi(r, p, n, 0x0100007Fu, ora);
        const uint32_t da = n >= 12 ? (uint32_t)(p[6] | p[7] << 8 | p[8] << 16 | (uint32_t)p[9] << 24) : 0;
        const RtNodo *nd = da ? rete_trova(r, da) : 0;
        char nome[120] = "null";
        if (nd) json_nome(nome, nd->nome);
        printf("{\"i\":%d,\"nodo\":", k);
        if (nd) printf("{\"nome\":%s,\"cap\":%d,\"capo\":\"%08x\",\"vita\":%u,\"sincro\":%d}", nome, nd->capacita, nd->capo, nd->vita_ms, nd->sincro);
        else printf("null");
        printf(",\"linea\":[%u,\"%08x\",%u,%lld,%lld]", r->linea.gen, r->linea.autore, r->linea.milli_bpm,
               (long long)r->linea.battito_rif, (long long)r->linea.tempo_rif);
        printf(",\"tr\":[%u,\"%08x\",%d,%lld]", r->tr.gen, r->tr.autore, r->tr.suona, (long long)r->tr.battito);
        printf(",\"nom\":[%u,\"%08x\",\"%08x\",\"%08x\",%d]", r->nom.gen, r->nom.autore, r->nom.capo, r->nom.uscita, r->nom.modo);
        printf(",\"eventi\":[%s]}\n", g_ev);
        k++;
    }
    fclose(f);
    return 0;
}

static int stampa(void *ctx, uint32_t ind, const uint8_t *p, int n) {
    (void)ctx;
    printf("%08x ", ind);
    for (int i = 0; i < n; i++) printf("%02x", p[i]);
    printf("\n");
    return 1;
}
// un annuncio finto (come lo manderebbe arc_rete) per dare al P4 di prova un capo e un ponte
static void annuncio(Rete *r, uint32_t id, const char *nome, uint8_t cap, uint32_t capo, uint32_t indirizzo, int64_t ora) {
    uint8_t p[12 + 87] = { 'A', 'R', 1, RT_M_ANNUNCIO, 9, 1 };
    memcpy(p + 6, &id, 4);
    memcpy(p + 12, nome, strlen(nome));
    p[28] = cap;
    memcpy(p + 33, &capo, 4);
    const uint32_t bpm = 120000; memcpy(p + 37 + 8, &bpm, 4);   // linea: gen 0, autore 0, 120 bpm
    rete_ricevi(r, p, sizeof p, indirizzo, ora);
}
static int scrivi(void) {                               // cio' che manda il P4: annuncio, domanda al ponte, eventi, nomina
    Rete r;
    rete_avvia(&r, 0x50345034u, "P4", RT_CAP_COMANDA | RT_CAP_SCHERMO, 9, stampa, 0, 5000000);
    annuncio(&r, 0x10000001u, "CAPO", RT_CAP_GUIDA, 0x10000001u, 0x0A000001u, 5000000);
    annuncio(&r, 0x5000b0b0u, "PONTE", RT_CAP_GUIDA | RT_CAP_PONTE, 0x10000001u, 0x0A000002u, 5000000);
    rete_chiedi_ora_a(&r, 0x5000b0b0u);
    rete_passo(&r, 5000000);                            // il primo annuncio e la prima domanda (al ponte)
    const uint8_t d[3] = { 5, 3, 0 };                   // TC_MUTA traccia 3
    rete_manda(&r, 0, 72, -1, d, 3, 1);                 // EV_TELECOMANDO a tutti, subito
    const uint8_t g[12] = { 0x78, 0x56, 0x34, 0x12, 2, 0, 3, 0, 255, 1, 3, 0 };
    rete_manda(&r, 0, 77, 123456789, g, 12, 1);         // EV_GENERA con un battito, per provare l'i64
    rete_nomina(&r, 0x10000005u, 0x10000009u, 1);
    rete_lascia(&r);
    return 0;
}

// risposte dell'orologio dal ponte: vecchie (24 byte), per un'altra scheda (28 byte, id diverso: da scartare), per noi.
// Stampa quanti campioni ha l'orologio dopo ognuna: atteso "1 1 2".
static void risposta_finta(Rete *r, uint16_t seq, int64_t t1, int coda, uint32_t per, int64_t ora) {
    uint8_t p[12 + 28] = { 'A', 'R', 1, RT_M_RISPOSTA, 9, 0 };
    const uint32_t da = 0x5000b0b0u; memcpy(p + 6, &da, 4); memcpy(p + 10, &seq, 2);
    const int64_t t2 = t1 + 3000, t3 = t1 + 3100;
    memcpy(p + 12, &t1, 8); memcpy(p + 20, &t2, 8); memcpy(p + 28, &t3, 8); memcpy(p + 36, &per, 4);
    rete_ricevi(r, p, coda ? 40 : 36, 0x0A000002u, ora);
}
static int risposte(void) {
    Rete r;
    rete_avvia(&r, 0x50345034u, "P4", RT_CAP_COMANDA | RT_CAP_SCHERMO, 9, non_manda, 0, 5000000);
    annuncio(&r, 0x10000001u, "CAPO", RT_CAP_GUIDA, 0x10000001u, 0x0A000001u, 5000000);
    annuncio(&r, 0x5000b0b0u, "PONTE", RT_CAP_GUIDA | RT_CAP_PONTE, 0x10000001u, 0x0A000002u, 5000000);
    rete_chiedi_ora_a(&r, 0x5000b0b0u);
    const int64_t t1 = 5000000;
    risposta_finta(&r, 1, t1, 0, 0, t1 + 6000);                 printf("%d ", r.n_camp);
    risposta_finta(&r, 2, t1, 1, 0x7dce9ca4u, t1 + 6000);       printf("%d ", r.n_camp);
    risposta_finta(&r, 3, t1, 1, 0x50345034u, t1 + 6000);       printf("%d\n", r.n_camp);
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 2 && !strcmp(argv[1], "risposte")) return risposte();
    if (argc >= 3 && !strcmp(argv[1], "leggi")) return leggi(argv[2]);
    if (argc >= 2 && !strcmp(argv[1], "scrivi")) return scrivi();
    fprintf(stderr, "uso: conformita leggi <file> | conformita scrivi | conformita risposte\n");
    return 2;
}
