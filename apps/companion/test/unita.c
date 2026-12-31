// unita.c - img.c e sat.c da soli: casi noti e dati a caso, da compilare con -fsanitize=address,undefined.
// Uso: unita CARTELLA  (i PNG buoni e i loro pixel li prepara prova.py: nome.png + nome.rgb)
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../img.h"
#include "../sat.h"
#include <stdarg.h>

int nv_snprintf(char *o, size_t n, const char *f, ...) { va_list a; va_start(a, f); const int r = vsnprintf(o, n, f, a); va_end(a); return r >= (int)n ? (int)n - 1 : r; }
static char usc[4096];
static int bug, prove;
int sat_invia(const char *r, int n) { if (n > 400) bug++; snprintf(usc, sizeof usc, "%.*s", n, r); return 1; }
#define PROVA(c) do { prove++; if (!(c)) { bug++; printf("ERRORE riga %d: %s\n", __LINE__, #c); } } while (0)
static uint32_t sem = 12345;
static uint32_t caso(void) { sem ^= sem << 13; sem ^= sem >> 17; sem ^= sem << 5; return sem; }
static void di(const char *s) { sat_ricevi(s, (int)strlen(s), 100); }
static void vivo(const char *api) {
    char b[100];
    sat_chiudi(); S.colonne = 8; S.righe = 4; S.px = 119; S.px_rgb = 96; strcpy(S.id, "ABCD1234");
    sat_apri(100);
    snprintf(b, sizeof b, "BEGIN CompanionVersion=5.3.0 ApiVersion=%s\n", api); di(b);
    di("CAPS SUBSCRIPTIONS=1 BITMAP_FORMATS=rgb,png,webp\n"); di("ADD-DEVICE OK DEVICEID=ABCD1234\n");
}

int main(int n, char **a) {
    // base64
    char b[64];
    strcpy(b, "TnVjbGVv"); PROVA(img_base64(b, 8) == 6 && !memcmp(b, "Nucleo", 6));
    strcpy(b, "TnU="); PROVA(img_base64(b, 4) == 2 && !memcmp(b, "Nu", 2));
    strcpy(b, "Tg=="); PROVA(img_base64(b, 4) == 1 && b[0] == 'N');
    strcpy(b, "Tn!j"); PROVA(img_base64(b, 4) == -1);
    strcpy(b, "TnVjb"); PROVA(img_base64(b, 5) == -1);
    strcpy(b, "T=Vj"); PROVA(img_base64(b, 4) == -1);
    // PNG veri, poi rovinati
    int png = 0;
    DIR *d = opendir(n > 1 ? a[1] : ".");
    static uint8_t q[600000], o[600000], c[600000];
    for (struct dirent *e; d && (e = readdir(d));) {
        const char *f = strstr(e->d_name, ".png");
        if (!f) continue;
        char p[700]; snprintf(p, sizeof p, "%s/%s", a[1], e->d_name);
        FILE *h = fopen(p, "rb"); const int l = (int)fread(q, 1, sizeof q, h); fclose(h);
        strcpy(strstr(p, ".png"), ".rgb"); h = fopen(p, "rb"); const int m = h ? (int)fread(o, 1, sizeof o, h) : 0; if (h) fclose(h);
        int w = 0, k = 0, ok;
        uint8_t *z = malloc((size_t)l); memcpy(z, q, (size_t)l); ok = img_png(z, l, &w, &k); free(z);
        if (!m) { PROVA(!ok); continue; }                    // senza .rgb: va rifiutato
        png++;
        PROVA(ok && w * k * 3 == m);
        int diversi = 0;
        for (int i = 0; ok && i < w * k; i++) if (img_rgb[i] != ((uint32_t)o[i * 3] << 16 | (uint32_t)o[i * 3 + 1] << 8 | o[i * 3 + 2])) diversi++;
        if (diversi) printf("%s: %d pixel diversi\n", e->d_name, diversi);
        PROVA(!diversi);
        for (int t = 0; t < 1500; t++) {
            memcpy(c, q, (size_t)l);
            int l2 = l;
            for (int i = 0; i < 1 + (int)(caso() % 6); i++) c[caso() % (uint32_t)l] = (uint8_t)caso();
            if (caso() % 3 == 0) l2 = (int)(caso() % (uint32_t)l);
            z = malloc((size_t)l2 + 1); memcpy(z, c, (size_t)l2);
            if (img_png(z, l2, &w, &k)) PROVA(w > 0 && w <= IMG_LATO && k > 0 && k <= IMG_LATO);
            free(z);
        }
    }
    if (d) closedir(d);
    PROVA(png >= 5);
    // protocollo: casi noti
    vivo("1.18.0"); PROVA(S.fase == SAT_VIVO && S.png && S.px_chiesti == 119 && S.api == 1018);
    vivo("1.8.0"); PROVA(S.fase == SAT_AGGIUNGE || S.fase == SAT_VIVO); PROVA(!S.png && S.px_chiesti == 96);
    vivo("1.18.0");
    di("KEY-STATE DEVICEID=ABCD1234 KEY=3 TEXT=\"Q0FNIDE=\" COLOR=#ff8000 TEXTCOLOR=rgb(1,2,3) PRESSED=1 FONT_SIZE=18 LOCATION=\"7/0/3\"\n");
    PROVA(!strcmp(S.t[3].testo, "CAM 1") && S.t[3].colore == 0xFF8000 && S.t[3].colore_testo == 0x010203 && S.t[3].premuto && S.t[3].corpo == 18 && S.pagina == 7);
    di("KEY-STATE DEVICEID=ABCD1234 KEY=1/2 TEXT=QQ==\r\n"); PROVA(!strcmp(S.t[10].testo, "A"));
    di("KEY-STATE DEVICEID=ALTRO KEY=4 TEXT=QQ==\n"); PROVA(!S.t[4].visto);
    di("KEY-STATE DEVICEID=ABCD1234 KEY=32 TEXT=QQ==\nKEY-STATE DEVICEID=ABCD1234 KEY=-1\nKEY-STATE DEVICEID=ABCD1234 KEY=99999999999\nKEY-STATE DEVICEID=ABCD1234 KEY=4/0\nKEY-STATE DEVICEID=ABCD1234\n"); PROVA(S.scartate == 5);
    di("PING a b\n"); PROVA(!strcmp(usc, "PONG a b\n"));
    di("ERROR MESSAGE=\"Unknown command: CLIENT-INFO\"\n"); PROVA(S.fase == SAT_VIVO);
    PROVA(sat_premi(5, 1) && !strcmp(usc, "KEY-PRESS DEVICEID=ABCD1234 KEY=5 PRESSED=true\n"));
    di("LOCKED-STATE DEVICEID=ABCD1234 LOCKED=true CHARACTER_COUNT=2\n"); PROVA(S.bloccato && S.cifre == 2 && !sat_premi(5, 1));
    PROVA(sat_cifra(7) && !strcmp(usc, "PINCODE-KEY DEVICEID=ABCD1234 KEY=7\n"));
    di("KEYS-CLEAR DEVICEID=ABCD1234\n"); PROVA(!S.t[3].visto && S.azzera);
    // messaggi senza a capo
    sat_chiudi(); sat_apri(0);
    di("BEGIN CompanionVersion=4 ApiVersion=1.10.0"); di("CAPS SUBSCRIPTIONS=1"); PROVA(S.fase == SAT_ASPETTA_CAPS);
    sat_tempo(500); PROVA(S.fase == SAT_AGGIUNGE);
    sat_chiudi(); sat_apri(0); di("BEGIN ApiVersion=1.3.0\n"); PROVA(S.errore == SAT_E_VECCHIO);
    sat_chiudi(); sat_apri(0); di("BEGIN ApiVersion=x\n"); PROVA(S.errore == SAT_E_NON_COMPANION);
    sat_chiudi(); sat_apri(0); sat_tempo(5100); PROVA(S.errore == SAT_E_NON_COMPANION);
    // protocollo: righe mescolate, tagliate e sporche
    static const char *const semi[] = {
        "KEY-STATE DEVICEID=ABCD1234 KEY=3 TYPE=BUTTON BITMAP=\"data:image/png;base64,iVBORw0KGgo=\" COLOR=#ff8000 TEXT=\"Q0FN\" LOCATION=1/2/3\n",
        "KEY-STATE DEVICEID=ABCD1234 KEY=31 BITMAP=AAAAAAAAAAAA COLOR=\"rgb(1,2,3)\"\n", "BRIGHTNESS DEVICEID=ABCD1234 VALUE=100\n",
        "LOCKED-STATE DEVICEID=ABCD1234 LOCKED=false CHARACTER_COUNT=0\n", "KEYS-CLEAR DEVICEID=ABCD1234\n", "PING xx\n", "PONG\n",
        "BEGIN CompanionVersion=5.3.0 ApiVersion=1.18.0\n", "ADD-DEVICE ERROR MESSAGE=\"no\"\n", "=\"\"= = \"\n", "KEY-STATE KEY= DEVICEID=\"ABCD1234\n" };
    for (int t = 0; t < 40000; t++) {
        if (S.fase == SAT_ROTTO || S.fase == SAT_FERMO || t % 97 == 0) vivo(t & 1 ? "1.18.0" : "1.8.0");
        char r[400];
        strcpy(r, semi[caso() % 11]);
        int l = (int)strlen(r);
        for (int i = (int)(caso() % 4); i > 0; i--) r[caso() % (uint32_t)l] = (char)caso();
        if (caso() % 4 == 0) l = (int)(caso() % (uint32_t)l) + 1;
        char *z = malloc((size_t)l); memcpy(z, r, (size_t)l);
        sat_ricevi(z, l, 100 + t);
        free(z);
        for (int i = 0; i < SAT_TASTI_MAX; i++) if (S.t[i].attesa_n > sat_attesa_max() || memchr(S.t[i].testo, 0, SAT_TESTO) == NULL) { bug++; break; }
    }
    printf("unita: %d controlli, %d png buoni, %d errori\n", prove, png, bug);
    return bug != 0;
}
