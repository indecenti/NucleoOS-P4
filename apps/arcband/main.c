// main.c - ARCADIA Band 1.4: il P4 come grande superficie di controllo della band di ARCADIA 32 (ABI 15, "net").
//
// La band: piu' schede ESP32 suonano lo stesso brano dello Studio (la regia, sulla LilyGO VGA32) e parlano la sessione
// arc_rete (rete.h). Il P4 entra come nodo che comanda e mostra (CAP_COMANDA | CAP_SCHERMO, nome "P4"), si aggancia
// all'orologio di rete come gli altri, legge lo stato dello Studio (EV_STATO e EV_MIXER 4 volte al secondo, EV_VOLUMI
// quando cambiano) e manda i telecomandi (EV_TELECOMANDO: suona/ferma, tempo, muto, scena, clip, volume, pad) e la
// nomina (chi da' l'ora, chi e' l'uscita audio, come si suona). Il P4 non ha ESP-NOW: parla UDP sulla porta 8770 della
// rete di casa, e un ponte ESP-NOW <-> UDP porta i pacchetti alle schede.
//
// Le sei pagine comuni a tutte le schede della band (arc_band/INTERFACCIA.md di ARCADIA 32), stile Ableton Live, stesso
// ordine, colori e parole: SESSION (griglia clip tracce x scene, lancio delle scene, stop, attivatori), MIXER (fader,
// meter, attivatori, master), DEVICE (i comandi pubblicati da ogni scheda, EV_CATALOGO / EV_REGOLA), MAGIA (pad XY: filtro
// ed eco), CREA (brano nuovo dal generatore a semi dello Studio: EV_GENERA) e RETE (la plancia: una scheda per riquadro
// con ruoli, CPU nel tempo, RAM, uscita, tracce, sincronia, risorse e comandi, da EV_QUADRO ed EV_RISORSE; e la nomina). Il trasporto sta in alto, le schede delle viste e i messaggi in basso.
// Il brano intero arriva solo alle espansioni: le clip si imparano dallo stato (scena -> pattern) man mano che suonano.
// Disegno: un solo buffer persistente (nv_gfx_persist) in tre regioni (trasporto, vista, barra in basso).
// Scritte: atlanti Montserrat Bold (art/gen_assets.py), in italiano o inglese come la lingua di NucleoOS.
#include "nucleo_sdk.h"
#include "band_assets.h"
#include "rete.h"

// ---- la band: i numeri del protocollo vengono da protocollo.json di ARCADIA 32 (art/gen_protocollo.py -> protocollo.h)
#include "protocollo.h"
#ifdef ARC_MOTORE
// il motore audio (arc_suono, arc_band, arc_rete di ARCADIA 32 in C++, motore/am.h): un secondo nodo, "P4 SUONO", che
// suona le tracce date dalla regia e le manda al master come flusso 'AU' attraverso il ponte. Vedi AUDIO.md
#include "motore/am.h"
#endif
#define COMANDI_MAX 24
#define QUADRO_MAX 6                    // band.h: schede nel quadro della regia
#define VERSIONE_GENERA 3               // arc_suono/arc_genera.h: la versione del generatore a semi (ParamGenera.versione)
enum { RU_REGIA = 1, RU_MASTER = 2, RU_TEMPO = 4, RU_PONTE = 8, RU_CALCOLO = 16 };   // band.h: i ruoli nel quadro
#define TRACCE_MAX 16
#define VOL_MAX 64
#define ORDINE_MAX 256
#define REGIA_MUTA_US 3000000LL         // regia zitta da tanto: lo stato e' vecchio
#define NOME_NODO "P4"

// ---- colori: quelli di arc_band/INTERFACCIA.md (RGB565), uguali su ogni scheda; in piu' tre grigi per barre e campi ---
#define RGB(r, g, b) ((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3))
#define C_BG     0x2124                 // sfondo
#define C_PANEL  0x39C7                 // pannello
#define C_SLOT   0x2965                 // vuoto / slot
#define C_LINE   0x528A                 // bordo
#define C_INK    0xC618                 // testo
#define C_DIM    0x7BEF                 // testo tenue
#define C_OR     0xFC60                 // accento arancio
#define C_AMBER  0xFEA0                 // giallo attivatore
#define C_RED    0xE8E4                 // rosso
#define C_GREEN  0x5E89                 // verde
#define C_BAR    RGB(44, 44, 44)        // barre (trasporto, pagine), titoli
#define C_RAISED RGB(78, 78, 78)        // pulsanti, riga scelta
#define C_INSET  RGB(20, 20, 20)        // campi incassati: tempo, posizione, meter, pad
#define C_GRID   RGB(46, 46, 46)
#define C_METER_OFF RGB(38, 38, 38)
#define C_FAINT  RGB(98, 98, 98)
#define C_OR_HI  RGB(255, 200, 150)
#define C_OR_LO  RGB(120, 72, 24)
#define C_YEL    RGB(236, 216, 70)
#define C_DARK   RGB(22, 22, 22)
// i colori delle tracce (ciclo di 8, INTERFACCIA.md)
static const int k_tinta[8] = { 0xFC60, 0xFEA0, 0x9FE7, 0x3EBF, 0x5D7F, 0xB4BF, 0xFB75, 0xFA49 };
static int tinta(int t) { return k_tinta[t & 7]; }
// dB del volume 0..64 (decimi): 20 log10(v / 64)
static const short k_db[VOL_MAX + 1] = {
    -1000, -361, -301, -266, -241, -221, -206, -192, -181, -170, -161, -153, -145, -138, -132, -126, -120, -115, -110,
    -105, -101, -97, -93, -89, -85, -82, -78, -75, -72, -69, -66, -63, -60, -58, -55, -52, -50, -48, -45, -43, -41, -39,
    -37, -35, -33, -31, -29, -27, -25, -23, -21, -20, -18, -16, -15, -13, -12, -10, -9, -7, -6, -4, -3, -1, 0 };

// ---- testi: italiano e inglese, come la lingua di sistema di NucleoOS (nv_lang) ------------------------------------
enum {
    S_WAIT, S_SILENT, S_NONET, S_SESSION, S_MIXER, S_MAGIC, S_NETWORK, S_SCENES, S_FILTER, S_ECHO, S_HOLD, S_SCENE,
    S_ROW, S_PAT, S_BOARDS, S_ALONE, S_OFFLINE, S_INSESSION, S_CLOCK, S_OUTPUT, S_MODE, S_AUTO, S_NONE, S_MODE_ALL,
    S_MODE_ONE, S_GROUP, S_THIS, S_T_CLOCK, S_T_OUT, S_LOCKED, S_UNLOCKED, S_CAP_PLAY, S_CAP_CTRL, S_CAP_SCREEN,
    S_CAP_LEAD, S_NEED_OUT, S_SENT, S_NO_REGIA, S_SCENE_N, S_TRACK_N, S_STOP_ALL, S_MASTER, S_M_PLAY, S_M_STOP,
    S_M_SCENE, S_M_CLIP, S_M_STOPTR, S_M_STOPALL, S_M_MUTE, S_M_UNMUTE, S_M_TEMPO, S_M_UNKNOWN, S_M_VOL, S_M_PAD,
    S_M_PADOFF, S_M_GROUP, S_COUNTERS, S_LEVELS_NOTE, S_DEVICE, S_NO_DEVICES, S_NO_DEVICES2, S_HIDDEN, S_CREATE,
    S_POS, S_CONTROL, S_GENRE, S_MOOD, S_ENERGY, S_CREATE_SONG, S_VARIATION, S_CREA_BY, S_CREA_NEED, S_M_GENERA,
    S_M_ENTRA, S_M_ESCE, S_ROLE_REGIA, S_ROLE_OUT, S_ROLE_TEMPO, S_ROLE_PONTE, S_ROLE_CALC, S_OUT_NONE, S_OUT_SPK,
    S_OUT_J8, S_OUT_J16, S_ENGINES, S_KITS, S_CMDS, S_FROM_REGIA, S_FROM_NODES, S_QUIET, S_ROUNDTRIP,
    S_SOUND, S_SOUND_WAIT, S_SOUND_SLOW, S_N
};
static const char *const k_str[2][S_N] = {
    { "In attesa della regia", "La regia tace", "Rete assente: il Wi-Fi è acceso?", "SESSION", "MIXER", "MAGIA", "RETE",
      "SCENE", "FILTRO", "ECO", "TIENI", "SCENA", "RIGA", "PATTERN", "SCHEDE", "da solo", "offline", "Schede in sessione",
      "Orologio", "Uscita audio", "Come suona la band", "Automatico", "Nessuna", "Ogni scheda suona le sue tracce",
      "Una sola uscita suona tutto", "Gruppo", "questo P4", "orologio", "uscita", "Agganciato · giro %d ms",
      "Orologio: aspetto il capo", "suona", "comanda", "schermo", "può guidare", "Scegli prima l'uscita audio",
      "Nomina mandata alla band", "Nessuna regia nella band", "Scena %d", "Traccia %d", "Ferma clip", "Master",
      "Suona", "Fermo", "Scena %d lanciata", "Traccia %d: clip della scena %d", "Traccia %d ferma", "Tutte le clip ferme",
      "Traccia %d muta", "Traccia %d attiva", "Tempo %s", "Scena %d: lanciala una volta per conoscerne le clip",
      "%s: %s dB", "Magia: filtro %d, eco %d%%", "Magia spenta", "Gruppo %d", "rx %u · tx %u · stati %u · comandi %u",
      "picco tracce", "DEVICE", "Nessuna scheda ha pubblicato comandi",
      "Lo Studio e le altre schede mandano i loro comandi qualche secondo dopo essere entrati nella band.",
      "+%d schede senza spazio", "CREA", "POSIZIONE", "REGIA", "Genere", "Umore", "Energia", "CREA BRANO", "Variante",
      "Lo crea lo Studio e lo suona tutta la band", "Serve lo Studio nella band per creare un brano",
      "Brano nuovo chiesto allo Studio: %s", "%s è entrata nella band", "%s è uscita dalla band", "REGIA", "USCITA",
      "TEMPO", "PONTE", "CALCOLO", "nessuna uscita", "altoparlante", "jack 8 bit", "jack 16 bit", "motori", "kit",
      "comandi", "quadro dalla regia", "come si annunciano (manca la regia)", "tace", "GIRO",
      "SUONO: %d tracce · CPU %d%% · %u pacchetti", "SUONO pronto: aspetto tracce dalla regia",
      "SUONO spento: senza AOT il P4 è troppo lento" },
    { "Waiting for the Studio", "The Studio went quiet", "No network: is Wi-Fi on?", "SESSION", "MIXER", "MAGIC",
      "NETWORK", "SCENES", "FILTER", "ECHO", "HOLD", "SCENE", "ROW", "PATTERN", "BOARDS", "alone", "offline",
      "Boards in the session", "Clock", "Audio output", "How the band plays", "Automatic", "None",
      "Every board plays its own tracks", "One output plays everything", "Group", "this P4", "clock", "output",
      "Clock locked · %d ms", "Clock: waiting for the leader", "plays", "controls", "screen", "can lead",
      "Pick the audio output first", "Choice sent to the band", "No Studio in the band yet", "Scene %d", "Track %d",
      "Stop clips", "Master", "Play", "Stop", "Scene %d launched", "Track %d: clip of scene %d", "Track %d stopped",
      "All clips stopped", "Track %d muted", "Track %d on", "Tempo %s", "Scene %d: launch it once to learn its clips",
      "%s: %s dB", "Magic: filter %d, echo %d%%", "Magic off", "Group %d", "rx %u · tx %u · states %u · commands %u",
      "track peak", "DEVICE", "No board has published controls yet",
      "The Studio and the other boards send their controls a few seconds after joining the band.",
      "+%d boards with no room", "CREATE", "POSITION", "CONTROL", "Genre", "Mood", "Energy", "CREATE SONG", "Variation",
      "The Studio creates it for the whole band", "The Studio must be in the band to create a song",
      "New song asked to the Studio: %s", "%s joined the band", "%s left the band", "CONTROL", "OUTPUT", "TEMPO",
      "BRIDGE", "COMPUTE", "no output", "speaker", "8-bit jack", "16-bit jack", "engines", "kits", "controls",
      "board report from the Studio", "as they announce themselves (no Studio)", "quiet", "RTT",
      "SOUND: %d tracks · CPU %d%% · %u packets", "SOUND ready: waiting for tracks from the Studio",
      "SOUND off: without AOT the P4 is too slow" },
};
static int g_lang = 1;
static const char *T(int s) { return k_str[g_lang][s]; }

// ---- libc minima ------------------------------------------------------------------------------------------------
static int s_len(const char *s) { int n = 0; while (s[n]) n++; return n; }
static int s_eq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static void s_cpy(char *d, const char *s, int cap) { int i = 0; while (s[i] && i < cap - 1) { d[i] = s[i]; i++; } d[i] = 0; }

// ---- scritte ----------------------------------------------------------------------------------------------------
enum { F_S, F_M, F_L, F_X };
static const Glyph *const k_font[4] = { k_fs, k_fm, k_fl, k_fx };
static const char *const k_atlas[4][2] = { { "fsl", "fsd" }, { "fml", "fmd" }, { "fll", "fll" }, { "fxl", "fxl" } };
static const int k_captop[4] = { FS_CAPTOP, FM_CAPTOP, FL_CAPTOP, FX_CAPTOP };
static const int k_caph[4] = { FS_CAPH, FM_CAPH, FL_CAPH, FX_CAPH };

static int glyph_at(const char **s) {
    const unsigned char *p = (const unsigned char *)*s;
    int c = *p++;
    if (c >= 0xC0 && c < 0xE0 && (*p & 0xC0) == 0x80) c = ((c & 31) << 6) | (*p++ & 63);
    else if (c >= 0xE0 && c < 0xF0 && (p[0] & 0xC0) == 0x80 && (p[1] & 0xC0) == 0x80) {
        c = ((c & 15) << 12) | ((p[0] & 63) << 6) | (p[1] & 63);
        p += 2;
    } else if (c >= 0x80) { while ((*p & 0xC0) == 0x80) p++; c = '?'; }
    *s = (const char *)p;
    if (c >= 32 && c < 127) return c - 32;
    if (c >= 0xA0 && c <= 0xFF) return 95 + (c - 0xA0);
    for (int i = 0; i < (int)(sizeof k_extra / sizeof k_extra[0]); i++) if (k_extra[i] == c) return GLYPH_EXTRA + i;
    return '?' - 32;
}
static int text_w(const char *s, int f) {
    int pen = 0;
    while (*s) pen += k_font[f][glyph_at(&s)].adv;
    return (pen + 3) / 4;
}
// fam 0: testo chiaro (tinta = colore del testo); fam 1: testo scuro su un pannello acceso (tinta = colore del pannello)
static int text(int x, int y, const char *s, int f, int tint, int fam) {
    if (fam && f >= F_L) { fam = 0; tint = RGB(22, 22, 22); }   // fl e fx hanno solo l'atlante chiaro: scuro per tinta
    const Glyph *G = k_font[f];
    int pen = 0;
    while (*s) {
        const Glyph *g = &G[glyph_at(&s)];
        if (g->w > 1) nv_gfx_sprite(k_atlas[f][fam], g->x, g->y, g->w, g->h, x + pen / 4 + g->ox, y + g->oy, g->w, g->h, tint);
        pen += g->adv;
    }
    return (pen + 3) / 4;
}
// s accorciato con i puntini finche' sta in maxw
static void fit(char *o, int cap, const char *s, int f, int maxw) {
    s_cpy(o, s, cap);
    if (text_w(o, f) <= maxw) return;
    int n = s_len(o);
    while (n > 0) {
        do n--; while (n > 0 && ((unsigned char)o[n] & 0xC0) == 0x80);
        if (n + 4 > cap) continue;
        o[n] = 0;
        char t[128];
        nv_snprintf(t, sizeof t, "%s…", o);
        if (text_w(t, f) <= maxw || n == 0) { s_cpy(o, t, cap); return; }
    }
}
// testo dentro una scatola: allineato (0 sinistra, 1 centro, 2 destra), centrato in verticale sulle maiuscole, mai fuori
static void text_box(int x, int y, int w, int h, const char *s, int f, int tint, int fam, int al) {
    if (w <= 4) return;
    char b[128];
    fit(b, sizeof b, s, f, w);
    const int tw = text_w(b, f);
    const int tx = al == 1 ? x + (w - tw) / 2 : al == 2 ? x + w - tw : x;
    text(tx, y + (h - k_caph[f]) / 2 - k_captop[f], b, f, tint, fam);
}

// ---- disegno di base ----------------------------------------------------------------------------------------------
static int W = 1024, H = 600;
static void rect(int x, int y, int w, int h, int c) { if (w > 0 && h > 0) nv_gfx_rect(x, y, w, h, c); }
static void panel(int x, int y, int w, int h, int r, int c) { if (w > 0 && h > 0) nv_gfx_panel(x, y, w, h, r, c, c, 255); }
static void frame(int x, int y, int w, int h, int t, int c) {
    rect(x, y, w, t, c); rect(x, y + h - t, w, t, c); rect(x, y, t, h, c); rect(x + w - t, y, t, h, c);
}
static void fmt_int(char *o, int cap, int v) { nv_snprintf(o, cap, "%d", v); }
static void fmt_db(char *o, int cap, int v) {          // "-6.0", "0.0", "-inf"
    if (v <= 0) { s_cpy(o, "-inf", cap); return; }
    const int d = k_db[v > VOL_MAX ? VOL_MAX : v], a = d < 0 ? -d : d;
    nv_snprintf(o, cap, "%s%d.%d", d < 0 ? "-" : "", a / 10, a % 10);
}
static void tri_play(int x, int y, int h, int c) { nv_gfx_tri(x, y, x, y + h, x + h * 7 / 8, y + h / 2, c); }   // ▶ in un quadrato h

// ---- impaginazione --------------------------------------------------------------------------------------------------
// trasporto 0..64, vista 64..548, barra delle viste e dei messaggi 548..600
#define TOP_H 64
#define BODY_Y 64
#define BODY_H 484
#define TAB_Y 548
#define TAB_STEP 168
#define TAB_W 162
enum { V_SESSION, V_MIXER, V_DEVICE, V_MAGIA, V_CREA, V_RETE, V_N };
// SESSION: tracce a sinistra, la colonna delle scene a destra
#define TRK_X 8
#define TRK_W 776
#define MCOL_X 792
#define MCOL_W 224
#define HEAD_Y 68
#define HEAD_H 30
#define ROW_Y 102
#define ROW_STEP 44
#define ROWS 8
#define STOP_Y (ROW_Y + ROWS * ROW_STEP + 2)
#define STOP_H 38
#define ACT_Y (STOP_Y + STOP_H + 4)
#define ACT_H 44
#define SC_PAGES (ORDINE_MAX / ROWS)
// MIXER
#define MIX_W 852
#define MST_X 868
#define MST_W 148
#define DB_Y 102
#define FZ_Y 134
#define FZ_H 356
#define MACT_Y 498
// DEVICE: pannelli per scheda, 8 comandi per riga
#define DEV_TITLE 38
#define CMD_W 122
#define CMD_H 116
// MAGIA
#define PAD_X 16
#define PAD_Y 122
#define PAD_W 992
#define PAD_H 418
// RETE: la plancia (riquadri 2 x 3) a sinistra, la nomina a destra
#define NET_LX 8
#define CARD_W 326
#define CARD_H 144
#define NET_RX 680
#define NET_RW 336
// CREA
#define CR_X 8
#define CR_W 1008

// ---- stato --------------------------------------------------------------------------------------------------------
static Rete R;
typedef struct {
    int valido, mixer;                  // EV_STATO visto almeno una volta; EV_MIXER visto
    uint8_t suona, ord, riga, pattern, bpm, cpu, tracce, solo, vol_gen;
    uint16_t ram_kb, muti, altrove;
    uint8_t livello[TRACCE_MAX], vol[TRACCE_MAX];
    int8_t clip[TRACCE_MAX];            // -1 segue l'ordine, -2 ferma, >= 0 pattern lanciato
    int64_t quando;
} Stato;
static Stato g_st;
static int16_t g_ordpat[ORDINE_MAX];    // scena -> pattern, imparato dagli stati (-1 = non ancora visto)
static uint32_t g_regia;                // id della regia (chi manda EV_STATO)
static int g_net_ok;
static int64_t g_net_retry;
static uint32_t g_id;
static int g_gruppo;
static uint32_t g_stati_ricevuti, g_telecomandi;
static int g_view;                      // vista aperta
static int g_scene_page;
static int g_beat = -1, g_flash;
// tocchi in attesa di conferma dalla regia (si vede subito, poi decide lo stato)
static uint16_t g_mute_flip, g_mute_base;
static int64_t g_mute_until;
static int g_scene_want = -1;
static int64_t g_scene_until;
static int16_t g_clip_want[TRACCE_MAX]; // scena lanciata su quella traccia (-3 nessuna, -2 ferma)
static int64_t g_clip_until[TRACCE_MAX];
static int g_vloc[TRACCE_MAX + 1];      // volume mosso da qui (l'ultimo indice = generale), -1 = quello della regia
static int64_t g_vloc_until[TRACCE_MAX + 1];
// pad
static int g_pad_on, g_pad_hold, g_pad_x, g_pad_y = 128;      // x -127..127, y 0..255
static int g_pad_sent = -1;
static int64_t g_pad_t;
// i comandi pubblicati dalle altre schede (EV_CATALOGO)
typedef struct {
    uint32_t nodo;
    uint8_t id, tipo, gruppo, voci;
    uint16_t valore, massimo;
    char nome[14];
    int64_t mio_fino;                   // mosso da qui: fino ad allora il valore del catalogo (vecchio) non conta
} Remoto;
static Remoto g_rem[COMANDI_MAX];
static int g_nrem, g_dev_nascoste;
static int64_t g_regola_t;
// il quadro della band (EV_QUADRO, dalla regia ogni secondo): una SchedaBand da 14 byte per scheda
typedef struct { uint32_t id; uint16_t tracce; uint8_t carico, uscita; uint16_t ram_kb; int16_t scarto; uint8_t ruoli; } Scheda;
static Scheda g_quadro[QUADRO_MAX], g_quadro_nuovo[QUADRO_MAX];
static int g_nquadro, g_nquadro_nuovo;
static int64_t g_quadro_t;              // quando e' arrivato l'ultimo quadro intero
// la CPU di ogni scheda nel tempo (un campione per quadro, cioe' al secondo): il grafico dei riquadri della plancia
#define STORIA 40
typedef struct { uint32_t id; uint8_t v[STORIA]; int n, pos; } StoriaCpu;
static StoriaCpu g_storia[QUADRO_MAX];
// le risorse pubblicate (EV_RISORSE): basta sapere quante per scheda e di che tipo
#define RISORSE_MAX 64
typedef struct { uint32_t nodo; uint16_t id; uint8_t tipo; } Ris;
static Ris g_ris[RISORSE_MAX];
static int g_nris;
// CREA: le scelte (si ricordano) e l'ultimo brano chiesto (per la Variante)
static int g_cr_genere = 3, g_cr_umore = 255, g_cr_energia = 2;
static uint8_t g_cr_ultimo[12];
static int g_cr_fatto;
// il messaggio della barra in basso
static char g_msg[96];
static int64_t g_msg_until;
// ridisegno per regioni (buffer persistente)
enum { D_TOP = 1, D_BODY = 2, D_TABS = 4, D_ALL = 7 };
static int g_dirty = D_ALL;
static int g_kbd, g_focus = -1;

#if defined(ARC_MOTORE) && !defined(NV_SIM)
#define OROLOGIO_US 1
#include <time.h>
static int64_t ora_us(void) {           // in WASI l'orologio in us: lo vogliono il motore e l'orologio di rete
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}
#else
static int64_t g_ms_base;
static uint32_t g_ms_last;
static int64_t ora_us(void) {           // nv_millis esteso a 64 bit (non ricomincia dopo 24 giorni)
    const uint32_t m = (uint32_t)nv_millis();
    g_ms_base += (uint32_t)(m - g_ms_last);
    g_ms_last = m;
    return g_ms_base * 1000;
}
#endif
static void messaggio(const char *m) {                  // un avviso breve sopra la barra delle pagine (2,5 s)
    s_cpy(g_msg, m, sizeof g_msg);
    g_msg_until = ora_us() + 2500000;
    g_dirty |= D_BODY;
}

static int regia_viva(int64_t now) { return g_st.valido && g_regia && now - g_st.quando < REGIA_MUTA_US; }
static int tracce_n(void) {
    int n = g_st.valido ? g_st.tracce : 8;
    return n < 1 ? 1 : n > TRACCE_MAX ? TRACCE_MAX : n;
}
static uint16_t muti_visti(void) { return (uint16_t)(g_st.muti ^ g_mute_flip); }
static int vol_di(int t) {               // t = TRACCE_MAX: il generale
    if (g_vloc[t] >= 0) return g_vloc[t];
    if (!g_st.mixer) return VOL_MAX;
    return t == TRACCE_MAX ? g_st.vol_gen : g_st.vol[t];
}
static int clip_di(int t) { return g_st.mixer ? g_st.clip[t] : -1; }
// la casella (traccia t, scena s) suona adesso?
static int clip_suona(int t, int s) {
    if (!g_st.valido || !g_st.suona) return 0;
    const int c = clip_di(t);
    if (c == -2) return 0;
    if (c == -1) return s == g_st.ord;
    return g_ordpat[s] == c;
}

// ---- rete: UDP 8770 ------------------------------------------------------------------------------------------------
// la porta da cui arriva ogni indirizzo (un ponte puo' usarne una sua): le risposte vanno li'
static struct { uint32_t ip; int port; } g_porte[8];
static int g_porte_pos;
static int porta_di(uint32_t ip) {
    for (int i = 0; i < 8; i++) if (g_porte[i].ip == ip && g_porte[i].port) return g_porte[i].port;
    return RT_PORTA;
}
static void ricorda_porta(uint32_t ip, int port) {
    for (int i = 0; i < 8; i++) if (g_porte[i].ip == ip) { g_porte[i].port = port; return; }
    g_porte[g_porte_pos].ip = ip; g_porte[g_porte_pos].port = port; g_porte_pos = (g_porte_pos + 1) & 7;
}
static uint32_t g_invii_falliti;
// Ripristino del socket: dopo 77 s senza Wi-Fi il sendto della P4 falliva SEMPRE (4789 invii di fila) mentre la ricezione
// andava; riaprire l'app lo sistemava. Ora: 50 invii falliti di fila, o 2 s di soli fallimenti, e il socket UDP si chiude e
// si riapre (la sessione resta: stessi nodi, stesso orologio). La Band manda EV_CARICO ogni secondo: riparte da se'.
static uint32_t g_fila_falliti, g_socket_ricreato;
static int64_t g_fila_da;
static void socket_ricrea(void) {
    nv_net_close();
    g_fila_falliti = 0; g_fila_da = 0;
    if (nv_net_open(RT_PORTA) != 0) { g_net_ok = 0; g_dirty = D_ALL; return; }   // net_apri riprova fra 2 s
    g_socket_ricreato++;
    char m[64]; nv_snprintf(m, sizeof m, "rete: socket ricreato %u (invii falliti di fila)", (unsigned)g_socket_ricreato);
    nv_log(NV_LOG_INFO, m);
}
#ifdef ARC_MOTORE
static int g_motore = -1;               // -1 = non ancora misurato; 0 = troppo lento (senza AOT); 1 = acceso
static int g_motore_tracce;             // il P4 suona tracce per la band adesso (aggiornato a ogni passo della band)
static int64_t g_attesa_us, g_giro_t0;  // carico del giro: tempo passato a dormire nella finestra di 1 s
static int32_t g_motore_us;             // la misura all'avvio: us per blocco di una traccia FM (AOT ~2900, interpretato ~19000)
#endif
static uint32_t ponte_ip(void) {                        // l'IP del ponte ESP-NOW <-> UDP, se si e' annunciato
    for (int i = 0; i < RT_NODI; i++) if (R.nd[i].attivo && (R.nd[i].capacita & RT_CAP_PONTE) && R.nd[i].indirizzo) return R.nd[i].indirizzo;
    return 0;
}
static int net_manda(uint32_t ind, const uint8_t *p, int n) {
    // Nel Wi-Fi il broadcast non ha conferma ne' ripetizioni, l'unicast si' (la radio ripete finche' l'AP conferma). Provato
    // sulla scheda: mentre il P4 manda il flusso (80 pacchetti al secondo) i suoi broadcast sparivano per 6 s di fila e la
    // regia lo dava per perso. Cio' che va a tutti, col ponte noto, va SOLO a lui in unicast: il ponte lo passa in ESP-NOW a
    // tutte le schede (rete_ponte.h), senza doppioni sulla radio. Il broadcast resta finche' il ponte non c'e' (i nodi UDP
    // come un PC, oggi assenti, lo sentono solo cosi')
    if (!ind) { const uint32_t pi = ponte_ip(); if (pi) ind = pi; }
    const int r = ind ? nv_net_send((int32_t)ind, porta_di(ind), p, n) : nv_net_bcast(RT_PORTA, p, n);
    if (r <= 0) {
        g_invii_falliti++;
        const int64_t t = ora_us();
        if (!g_fila_falliti++) g_fila_da = t;
        if (g_fila_falliti >= 50 || t - g_fila_da >= 2000000) socket_ricrea();
    } else { g_fila_falliti = 0; g_fila_da = 0; }
    return r > 0;
}
// Copie distanziate: un comando importante (suona, scena, clip, rilascio del pad, valore finale di un fader...) parte
// subito e poi si rimanda IDENTICO (stesso numero di sequenza: chi riceve scarta i doppioni) dopo 30 e 80 ms. Tre copie
// nello stesso millisecondo, come fa arc_rete su ESP-NOW, sul P4 si perdevano insieme: il Wi-Fi passa dal C6 (SDIO) e
// una raffica attaccata ad altri pacchetti veniva scartata in blocco (provato sulla scheda: il pad restava acceso).
typedef struct { uint8_t p[RT_PACCHETTO]; int n; uint32_t ind; int64_t quando; } Copia;
#define COPIE_MAX 24
static Copia g_copie[COPIE_MAX];
static int g_cattura, g_catt_n;
static uint8_t g_catt[RT_PACCHETTO];
static uint32_t g_catt_ind;
static int net_invia(void *ctx, uint32_t ind, const uint8_t *p, int n) {
    (void)ctx;
    if (!g_net_ok) return 0;
    if (g_cattura && n <= RT_PACCHETTO) { for (int i = 0; i < n; i++) g_catt[i] = p[i]; g_catt_n = n; g_catt_ind = ind; }
#ifdef ARC_MOTORE
    if (g_motore > 0 && !ind) am_ricevi(p, n, (uint32_t)nv_net_ip(), ora_us(), ora_us());   // il nodo che suona, qui accanto
#endif
    return net_manda(ind, p, n);
}
#ifdef ARC_MOTORE
// I due nodi del P4 stanno sulla stessa presa UDP: cio' che il nodo che suona manda a tutti, il nodo dell'interfaccia lo
// sente qui (il Wi-Fi non sempre rimanda i propri broadcast; se lo fa, rete.c scarta il doppione) e viceversa.
// Messaggi della band che il motore non riesce a mandare (coda del Wi-Fi piena): una piccola coda che riparte per prima a
// ogni giro (am_ritenta), e intanto gli 'AU' si fermano (am_au_pausa): EV_CARICO, l'orologio e le conferme dei blocchi
// passano prima del flusso. Senza EV_CARICO per 6 s la regia toglie le tracce alla P4.
#define CTRL_MAX 8
static struct { uint8_t p[RT_PACCHETTO]; int n; uint32_t ip; } s_ctrl[CTRL_MAX];
static int s_ctrl_n = 0;
static uint32_t s_ctrl_falliti = 0, s_ctrl_ripresi = 0, s_ctrl_persi = 0;
static void am_ritenta(void) {
    // al massimo un tentativo ogni 20 ms: riprovare a ogni giro (migliaia al secondo) martellava la coda di lwIP gia' piena
    static int64_t prossimo = 0;
    const int64_t adesso = ora_us();
    if (adesso < prossimo) return;
    int i = 0;
    while (i < s_ctrl_n) {
        if (!net_manda(s_ctrl[i].ip, s_ctrl[i].p, s_ctrl[i].n)) { am_au_pausa(50); prossimo = adesso + 20000; break; }
        s_ctrl_ripresi++; i++;
    }
    if (i) { for (int k = i; k < s_ctrl_n; k++) s_ctrl[k - i] = s_ctrl[k]; s_ctrl_n -= i; }
}
static int am_invia(void *ctx, uint32_t ip, const uint8_t *p, int n) {
    (void)ctx;
    if (!g_net_ok) return 0;
    if (s_ctrl_n) am_ritenta();                         // prima quelli rimasti indietro: l'ordine resta
    const int r = s_ctrl_n ? 0 : net_manda(ip, p, n);
    if (!ip && n >= 12 && p[0] == 'A' && p[1] == 'R') rete_ricevi(&R, p, n, (uint32_t)nv_net_ip(), ora_us());
    if (!r && n > 0 && n <= RT_PACCHETTO) {
        s_ctrl_falliti++; am_au_pausa(50);
        if (s_ctrl_n == CTRL_MAX) { for (int k = 1; k < CTRL_MAX; k++) s_ctrl[k - 1] = s_ctrl[k]; s_ctrl_n--; s_ctrl_persi++; }
        memcpy(s_ctrl[s_ctrl_n].p, p, (size_t)n); s_ctrl[s_ctrl_n].n = n; s_ctrl[s_ctrl_n].ip = ip; s_ctrl_n++;
        return n;                                       // per la Sessione e' partito: lo rimanda la coda
    }
    return r ? n : 0;
}
static int64_t am_ora(void) { return ora_us(); }
// dal thread del motore (solo col firmware che gli passa i dati dell'app): un 'AU' dritto al ponte, e la prova
static int am_au_manda(uint32_t ip, const uint8_t *p, int n) { return nv_net_send((int32_t)ip, RT_PORTA, p, n); }
static int am_au_prova(void) { return nv_net_ip() != 0; }
static void motore_avvia(void) {
    if (g_motore < 0) {                                 // una volta: senza AOT il motore e' troppo lento per la band
        g_motore_us = am_misura(am_ora);
        g_motore = g_motore_us >= 0 && g_motore_us < AM_VELOCE;   // -1 = il motore non parte
        char m[120];
        nv_snprintf(m, sizeof m, "motore: misura %d us a blocco (soglia %d): %s", (int)g_motore_us, AM_VELOCE,
                    g_motore ? "acceso, il P4 suona per la band" : "spento (serve l'app.aot)");
        nv_log(NV_LOG_INFO, m);
    }
    // la libreria dei campioni: nella cartella dati dell'app (permesso "fs": per l'app e' "/"), /sdcard/apps/arcband/data/campioni
    am_cartella_campioni("/campioni/");
    am_au_diretto(am_au_manda, am_au_prova);
    if (g_motore > 0) {
        uint32_t sc = 0;   // la scala del costo salvata l'ultima volta (vedi band_passo)
        if (nv_load("scala", &sc, sizeof sc) == (int)sizeof sc) am_imposta_scala_costo(sc);
        am_cartella_brani("/brani");                    // i brani gia' pronti, per impronta (apps/arcband/data/brani)
        am_avvia(g_id ^ 0x00A0D10Au, "P4 SUONO", (uint8_t)g_gruppo, am_invia, 0, am_ora);
    }
}
#endif
static void copie_metti(int copie, int64_t now) {      // dopo un invio catturato: le copie in coda
    static const int dopo[3] = { 30000, 80000, 160000 };
    for (int k = 0; k < copie - 1 && k < 3; k++) {
        int i = 0;
        while (i < COPIE_MAX && g_copie[i].n) i++;
        if (i == COPIE_MAX) return;
        Copia *c = &g_copie[i];
        for (int j = 0; j < g_catt_n; j++) c->p[j] = g_catt[j];
        c->n = g_catt_n; c->ind = g_catt_ind; c->quando = now + dopo[k];
    }
}
static void copie_passo(int64_t now) {
    if (!g_net_ok) return;
    for (int i = 0; i < COPIE_MAX; i++) if (g_copie[i].n && now >= g_copie[i].quando) {
        net_manda(g_copie[i].ind, g_copie[i].p, g_copie[i].n);
        g_copie[i].n = 0;
    }
}
// Ripetizioni tardive, solo per i comandi che IMPOSTANO un valore (pad, volume, valore di un comando remoto): ripeterli
// non fa danni, e il Wi-Fi del P4 resta muto anche per secondi (provato sulla scheda: mentre il sistema scrive sulla SD,
// es. una foto dello schermo, il P4 sparisce dalla band per 2-3 s). L'ultimo valore si rimanda dopo 0,6, 1,5 e 3 s con
// un numero di sequenza nuovo; un valore nuovo dello stesso controllo prende il posto del vecchio. Mai per gli
// interruttori (suona/ferma, muto): una copia tardiva li girerebbe due volte.
typedef struct { uint32_t a; uint8_t tipo, d[3]; int passo; int64_t quando; } Tardiva;
#define TARDIVE_MAX 8
static Tardiva g_tard[TARDIVE_MAX];
static const int k_tard_us[3] = { 600000, 1500000, 3000000 };
static int tard_chiave(const Tardiva *t, uint32_t a, int tipo, const uint8_t *d) {   // lo stesso controllo?
    if (t->a != a || t->tipo != tipo || t->d[0] != d[0]) return 0;
    return tipo != EV_TELECOMANDO || d[0] == TC_PAD || t->d[1] == d[1];             // volume: la stessa traccia
}
static void tardiva_metti(uint32_t a, int tipo, const uint8_t *d, int64_t now) {
    int libero = -1;
    for (int i = 0; i < TARDIVE_MAX; i++) {
        if (g_tard[i].passo && tard_chiave(&g_tard[i], a, tipo, d)) { libero = i; break; }
        if (!g_tard[i].passo && libero < 0) libero = i;
    }
    if (libero < 0) return;
    Tardiva *t = &g_tard[libero];
    t->a = a; t->tipo = (uint8_t)tipo; t->d[0] = d[0]; t->d[1] = d[1]; t->d[2] = d[2];
    t->passo = 1; t->quando = now + k_tard_us[0];
}
static void tardiva_togli(uint32_t a, int tipo, const uint8_t *d) {   // il controllo si muove di nuovo
    for (int i = 0; i < TARDIVE_MAX; i++) if (g_tard[i].passo && tard_chiave(&g_tard[i], a, tipo, d)) g_tard[i].passo = 0;
}
static void tardive_passo(int64_t now) {
    if (!g_net_ok) return;
    for (int i = 0; i < TARDIVE_MAX; i++) {
        Tardiva *t = &g_tard[i];
        if (!t->passo || now < t->quando) continue;
        rete_manda(&R, t->a, t->tipo, -1, t->d, 3, 1);
        if (t->passo >= 3) t->passo = 0;
        else { t->quando = now + k_tard_us[t->passo] - k_tard_us[t->passo - 1]; t->passo++; }
    }
}
// un evento con le copie distanziate (rete_manda ne manda una, le altre vanno in coda)
static void manda_evento(uint32_t a, int tipo, const uint8_t *d, int n, int copie) {
    g_cattura = 1; g_catt_n = 0;
    rete_manda(&R, a, (uint8_t)tipo, -1, d, n, 1);
    g_cattura = 0;
    if (g_catt_n && copie > 1) copie_metti(copie, ora_us());
}

static void su_stato(const RtEvento *e, int64_t now) {
    const uint8_t *d = e->dati;
    Stato s = g_st;
    s.valido = 1;
    s.suona = d[0]; s.ord = d[1]; s.riga = d[2]; s.pattern = d[3]; s.bpm = d[4]; s.cpu = d[5]; s.tracce = d[6];
    s.ram_kb = (uint16_t)(d[7] | d[8] << 8); s.muti = (uint16_t)(d[9] | d[10] << 8); s.altrove = (uint16_t)(d[11] | d[12] << 8);
    for (int t = 0; t < 15; t++) s.livello[t] = d[13 + t];
    s.livello[15] = 0;
    s.quando = now;
    g_ordpat[s.ord] = s.pattern;                        // la clip di questa scena: il pattern che sta suonando
    // i muti chiesti da qui: quelli che la regia ha gia' cambiato non sono piu' in attesa
    if (g_mute_flip) g_mute_flip &= (uint16_t)~(s.muti ^ g_mute_base);
    if (g_scene_want >= 0 && s.ord == g_scene_want) g_scene_want = -1;
    if (s.suona != g_st.suona || s.ord != g_st.ord || s.riga != g_st.riga || s.pattern != g_st.pattern ||
        s.bpm != g_st.bpm || s.cpu != g_st.cpu || !g_st.valido || g_regia != e->da) g_dirty |= D_TOP;
    if (s.ord / ROWS != g_st.ord / ROWS) g_scene_page = s.ord / ROWS;   // la griglia segue il brano
    if (g_regia != e->da) {
        char m[96];
        nv_snprintf(m, sizeof m, "regia %x: %d tracce, %d bpm", e->da, s.tracce, s.bpm);
        nv_log(NV_LOG_INFO, m);
    }
    g_st = s;
    g_regia = e->da;
    g_stati_ricevuti++;
    g_dirty |= D_BODY | D_TABS;
}
static void su_mixer(const RtEvento *e) {               // ord, solo, volume generale, clip[14], volumi[14]
    const uint8_t *d = e->dati;
    g_st.mixer = 1;
    g_st.solo = d[1];
    g_st.vol_gen = d[2] > VOL_MAX ? VOL_MAX : d[2];
    for (int t = 0; t < 14; t++) {
        g_st.clip[t] = (int8_t)d[3 + t];
        g_st.vol[t] = d[17 + t] > VOL_MAX ? VOL_MAX : d[17 + t];
        if (g_clip_want[t] > -3) {                      // il lancio chiesto da qui e' arrivato?
            const int w = g_clip_want[t];
            if ((w == -2 && g_st.clip[t] == -2) || (w >= 0 && g_ordpat[w] >= 0 && g_st.clip[t] == g_ordpat[w])) g_clip_want[t] = -3;
        }
    }
    g_st.clip[14] = g_st.clip[15] = -1;
    g_dirty |= D_BODY;
}
static void su_volumi(const RtEvento *e) {              // volume generale + 16 volumi
    const uint8_t *d = e->dati;
    g_st.mixer = 1;
    g_st.vol_gen = d[0] > VOL_MAX ? VOL_MAX : d[0];
    for (int t = 0; t < TRACCE_MAX; t++) g_st.vol[t] = d[1 + t] > VOL_MAX ? VOL_MAX : d[1 + t];
    g_dirty |= D_BODY;
}
static void su_catalogo(const RtEvento *e, int64_t now) {   // indice, totale, poi uno o piu' Comando da 22 byte
    for (int i = 2; i + 22 <= e->n; i += 22) {
        const uint8_t *d = e->dati + i;
        int k = 0;
        while (k < g_nrem && !(g_rem[k].nodo == e->da && g_rem[k].id == d[0])) k++;
        if (k == g_nrem) { if (g_nrem >= COMANDI_MAX) continue; g_nrem++; g_rem[k].mio_fino = 0; }
        Remoto *r = &g_rem[k];
        r->nodo = e->da; r->id = d[0]; r->tipo = d[1]; r->gruppo = d[2]; r->voci = d[3];
        r->massimo = (uint16_t)(d[6] | d[7] << 8);
        if (now >= r->mio_fino) r->valore = (uint16_t)(d[4] | d[5] << 8);
        for (int j = 0; j < 13; j++) r->nome[j] = (char)d[8 + j];
        r->nome[13] = 0;
    }
    if (g_view == V_DEVICE) g_dirty |= D_BODY;
}
static void storia_metti(uint32_t id, int v) {
    int k = -1, libero = -1;
    for (int i = 0; i < QUADRO_MAX; i++) { if (g_storia[i].id == id) { k = i; break; } if (!g_storia[i].id && libero < 0) libero = i; }
    if (k < 0) { if (libero < 0) libero = 0; k = libero; g_storia[k].id = id; g_storia[k].n = g_storia[k].pos = 0; }
    StoriaCpu *h = &g_storia[k];
    h->v[h->pos] = (uint8_t)(v > 100 ? 100 : v); h->pos = (h->pos + 1) % STORIA; if (h->n < STORIA) h->n++;
}
static void su_quadro(const RtEvento *e, int64_t now) {  // indice, totale, poi fino a 2 SchedaBand da 14 byte
    if (e->dati[0] == 0) g_nquadro_nuovo = 0;            // un quadro nuovo comincia
    for (int i = 2; i + 14 <= e->n && g_nquadro_nuovo < QUADRO_MAX; i += 14) {
        const uint8_t *d = e->dati + i;
        Scheda *q = &g_quadro_nuovo[g_nquadro_nuovo++];
        q->id = (uint32_t)(d[0] | d[1] << 8 | d[2] << 16 | (uint32_t)d[3] << 24);
        q->tracce = (uint16_t)(d[4] | d[5] << 8); q->carico = d[6]; q->uscita = d[7];
        q->ram_kb = (uint16_t)(d[8] | d[9] << 8); q->scarto = (int16_t)(d[10] | d[11] << 8); q->ruoli = d[12];
    }
    if (g_nquadro_nuovo >= e->dati[1]) {                 // completo: diventa il quadro mostrato
        g_nquadro = g_nquadro_nuovo;
        for (int i = 0; i < g_nquadro; i++) { g_quadro[i] = g_quadro_nuovo[i]; storia_metti(g_quadro[i].id, g_quadro[i].carico); }
        g_quadro_t = now;
        if (g_view == V_RETE) g_dirty |= D_BODY;
    }
}
static void su_risorse(const RtEvento *e) {              // indice, totale, una Risorsa da 20 byte: id u16, tipo, costo, kb, nome
    const uint8_t *d = e->dati + 2;
    const uint16_t id = (uint16_t)(d[0] | d[1] << 8);
    for (int i = 0; i < g_nris; i++) if (g_ris[i].nodo == e->da && g_ris[i].id == id && g_ris[i].tipo == d[2]) return;
    if (g_nris >= RISORSE_MAX) return;
    g_ris[g_nris].nodo = e->da; g_ris[g_nris].id = id; g_ris[g_nris].tipo = d[2]; g_nris++;
}
static void su_evento(void *ctx, const RtEvento *e) {
    (void)ctx;
    const int64_t now = ora_us();
    if (e->tipo == EV_CATALOGO && e->n >= 24) { su_catalogo(e, now); return; }   // da qualunque scheda
    if (e->tipo == EV_RISORSE && e->n >= 22) { su_risorse(e); return; }
    if (e->tipo == EV_QUADRO && e->n >= 2) { su_quadro(e, now); return; }
    if (e->tipo == EV_REGOLA) return;                   // il P4 non pubblica ancora comandi suoi
    if (g_regia && e->da != g_regia && regia_viva(now)) return;   // un'altra regia: si segue la prima finche' parla
    if (e->tipo == EV_STATO && e->n >= 28) su_stato(e, now);
    else if (e->tipo == EV_MIXER && e->n >= 31 && e->da == g_regia) su_mixer(e);
    else if (e->tipo == EV_VOLUMI && e->n >= 17 && e->da == g_regia) su_volumi(e);
}

static int telecomando(int cosa, int valore, int copie) {
    if (!g_regia) { messaggio(T(S_NO_REGIA)); return 0; }
    const uint8_t d[3] = { (uint8_t)cosa, (uint8_t)(valore & 0xFF), (uint8_t)((valore >> 8) & 0xFF) };
    manda_evento(g_regia, EV_TELECOMANDO, d, 3, copie);
    if (cosa == TC_PAD || cosa == TC_VOLUME) {
        if (copie > 1) tardiva_metti(g_regia, EV_TELECOMANDO, d, ora_us());   // il valore finale: anche piu' tardi
        else tardiva_togli(g_regia, EV_TELECOMANDO, d);                        // si muove ancora: niente valori vecchi
    }
    g_telecomandi++;
    if ((cosa != TC_PAD && cosa != TC_VOLUME) || copie > 1) {   // pad e fader mentre si muovono fanno troppe righe
        char m[64];
        nv_snprintf(m, sizeof m, "telecomando %d valore %d", cosa, valore);
        nv_log(NV_LOG_INFO, m);
    }
    return 1;
}

static void sessione_avvia(void) {
    rete_avvia(&R, g_id, NOME_NODO, RT_CAP_COMANDA | RT_CAP_SCHERMO, (uint8_t)g_gruppo, net_invia, 0, ora_us());
    R.su_evento = su_evento;
    g_regia = 0;
    g_st.valido = g_st.mixer = 0;
    g_nrem = 0; g_nris = 0; g_nquadro = 0;
    for (int i = 0; i < ORDINE_MAX; i++) g_ordpat[i] = -1;
#ifdef ARC_MOTORE
    if (g_net_ok) motore_avvia();
#endif
}

static void net_apri(int64_t now) {
    if (g_net_ok || now < g_net_retry) return;
    g_net_retry = now + 2000000;
    if (nv_net_ip() == 0) return;                       // niente Wi-Fi
    if (nv_net_open(RT_PORTA) != 0) return;
    g_net_ok = 1;
    sessione_avvia();
    g_dirty = D_ALL;
}

static int64_t g_poll_t, g_buco_max;            // misure: il tempo piu' lungo senza leggere la rete
static int64_t g_ult_pacchetto;                 // l'ultimo pacchetto ricevuto
static uint32_t g_pacchetti;
static void net_ricevi(void) {
    if (!g_net_ok) return;
    { const int64_t t = ora_us(); if (g_poll_t && t - g_poll_t > g_buco_max) g_buco_max = t - g_poll_t; g_poll_t = t; }
    uint8_t b[RT_PACCHETTO + 16];
    for (int k = 0; k < 64; k++) {
        int n = nv_net_recv(b, sizeof b);
        if (n == 0) return;
        if (n < 0) { nv_net_close(); g_net_ok = 0; g_dirty = D_ALL; return; }   // si riapre fra 2 s
        if (n > (int)sizeof b) n = sizeof b;
        const uint32_t ip = (uint32_t)nv_net_from_ip();
        ricorda_porta(ip, nv_net_from_port());
        const int64_t arrivo = ora_us();               // l'ora d'arrivo, la piu' vicina possibile: conta per l'orologio
        if (g_ult_pacchetto && arrivo - g_ult_pacchetto > 3000000) {   // il Wi-Fi del P4 a volte tace per secondi
            char m[80];
            nv_snprintf(m, sizeof m, "rete: nessun pacchetto per %d ms", (int)((arrivo - g_ult_pacchetto) / 1000));
            nv_log(NV_LOG_INFO, m);
        }
        g_ult_pacchetto = arrivo;
        rete_ricevi(&R, b, n, ip, arrivo);
#ifdef ARC_MOTORE
        if (g_motore > 0) am_ricevi(b, n, ip, arrivo, ora_us());
#endif
        g_pacchetti++;
    }
}

// ---- comandi ------------------------------------------------------------------------------------------------------
static void suona_ferma(int voglio_suonare) {          // play solo da fermi, stop solo mentre suona (senza stato: comunque)
    const int suona = g_st.valido && g_st.suona;
    if (g_st.valido && suona == voglio_suonare) return;
    if (telecomando(TC_SUONA_FERMA, 0, 3)) messaggio(T(voglio_suonare ? S_M_PLAY : S_M_STOP));
}
static void tempo(int piu) {
    if (!telecomando(piu ? TC_BPM_PIU : TC_BPM_MENO, 0, 3)) return;
    char b[16], m[64];
    nv_snprintf(b, sizeof b, "%d BPM", (g_st.valido ? g_st.bpm : 120) + (piu ? 5 : -5));
    nv_snprintf(m, sizeof m, T(S_M_TEMPO), b);
    messaggio(m);
}
static void muta(int t, int64_t now) {
    if (t < 0 || t >= TRACCE_MAX || !telecomando(TC_MUTA, t, 3)) return;
    if (!g_mute_flip) g_mute_base = g_st.muti;
    g_mute_flip ^= (uint16_t)(1u << t);
    g_mute_until = now + 1500000;
    char m[64];
    nv_snprintf(m, sizeof m, T((muti_visti() >> t) & 1 ? S_M_MUTE : S_M_UNMUTE), t + 1);
    messaggio(m);
    g_dirty |= D_BODY;
}
static void scena(int s, int64_t now) {
    if (!telecomando(TC_SCENA, s, 3)) return;
    g_scene_want = s; g_scene_until = now + 2500000;
    char m[64];
    nv_snprintf(m, sizeof m, T(S_M_SCENE), s + 1);
    messaggio(m);
    g_dirty |= D_BODY;
}
static void clip(int t, int s, int64_t now) {           // la clip della scena s sulla traccia t (s < 0: ferma la traccia)
    char m[80];
    if (s >= 0 && g_ordpat[s] < 0) { nv_snprintf(m, sizeof m, T(S_M_UNKNOWN), s + 1); messaggio(m); return; }
    if (!telecomando(TC_CLIP, t | ((s >= 0 ? g_ordpat[s] : 255) << 8), 3)) return;
    g_clip_want[t] = (int16_t)(s >= 0 ? s : -2);
    g_clip_until[t] = now + 2500000;
    if (s >= 0) nv_snprintf(m, sizeof m, T(S_M_CLIP), t + 1, s + 1);
    else nv_snprintf(m, sizeof m, T(S_M_STOPTR), t + 1);
    messaggio(m);
    g_dirty |= D_BODY;
}
static void ferma_tutte(int64_t now) {
    if (!g_regia) { messaggio(T(S_NO_REGIA)); return; }
    for (int t = 0; t < tracce_n(); t++) {
        telecomando(TC_CLIP, t | (255 << 8), 2);
        g_clip_want[t] = -2; g_clip_until[t] = now + 2500000;
    }
    messaggio(T(S_M_STOPALL));
    g_dirty |= D_BODY;
}
static int64_t g_vol_t;
static void volume(int t, int v, int64_t now, int finale) {   // t = TRACCE_MAX: il generale
    v = v < 0 ? 0 : v > VOL_MAX ? VOL_MAX : v;
    const int cambia = v != vol_di(t);
    g_vloc[t] = v; g_vloc_until[t] = now + 1500000;
    if (cambia || finale) g_dirty |= D_BODY;
    if (!finale && (!cambia || now - g_vol_t < 40000)) return;   // al massimo 25 al secondo mentre il dito si muove
    g_vol_t = now;
    if (!telecomando(TC_VOLUME, (t == TRACCE_MAX ? 255 : t) | (v << 8), finale ? 3 : 1)) return;
    char n[24], d[16], m[64];
    if (t == TRACCE_MAX) s_cpy(n, T(S_MASTER), sizeof n); else nv_snprintf(n, sizeof n, T(S_TRACK_N), t + 1);
    fmt_db(d, sizeof d, v);
    nv_snprintf(m, sizeof m, T(S_M_VOL), n, d);
    messaggio(m);
}
static void pad_manda(int64_t now, int finale) {
    const int v = g_pad_on ? ((g_pad_x + 128) & 0xFF) | (g_pad_y << 8) : 0;
    if (!finale && v == g_pad_sent) return;
    if (!finale && now - g_pad_t < 40000) return;       // al massimo 25 al secondo mentre il dito si muove
    if (!telecomando(TC_PAD, v, finale ? 3 : 1)) return;
    g_pad_sent = v; g_pad_t = now;
    char m[64];
    if (finale && !v) messaggio(T(S_M_PADOFF));
    else if (finale || !g_msg[0] || ora_us() >= g_msg_until || s_eq(g_msg, T(S_M_PADOFF))) {
        nv_snprintf(m, sizeof m, T(S_M_PAD), g_pad_x, g_pad_y * 100 / 255);
        messaggio(m);
    }
}
static void valore_testo(char *o, int cap, const Remoto *r) {   // come si legge il valore di un comando
    if (r->tipo == CM_INTERRUTTORE) s_cpy(o, r->valore ? "ON" : "OFF", cap);
    else if (r->tipo == CM_SCELTA) nv_snprintf(o, cap, "%d / %d", r->valore + 1, r->voci ? r->voci : r->massimo + 1);
    else if (r->tipo == CM_PULSANTE) s_cpy(o, "■", cap);
    else fmt_int(o, cap, r->valore);
}
static const char *nome_di(uint32_t nodo) {
    const RtNodo *n = rete_trova(&R, nodo);
    return n && n->nome[0] ? n->nome : "?";
}
static void regola(int k, int v, int64_t now, int finale) {   // muove il comando k di un'altra scheda (EV_REGOLA)
    if (k < 0 || k >= g_nrem) return;
    Remoto *r = &g_rem[k];
    const int top = r->tipo == CM_SCELTA && r->voci ? r->voci - 1 : r->massimo;
    v = v < 0 ? 0 : v > top ? top : v;
    const int cambia = v != r->valore;
    r->valore = (uint16_t)v; r->mio_fino = now + 1500000;
    if (cambia || finale) g_dirty |= D_BODY;
    if (!finale && (!cambia || now - g_regola_t < 40000)) return;   // al massimo 25 al secondo mentre il dito gira
    g_regola_t = now;
    const uint8_t d[3] = { r->id, (uint8_t)(v & 0xFF), (uint8_t)(v >> 8) };
    manda_evento(r->nodo, EV_REGOLA, d, 3, finale ? 3 : 1);
    if (finale) tardiva_metti(r->nodo, EV_REGOLA, d, now); else tardiva_togli(r->nodo, EV_REGOLA, d);
    char val[24], m[80];
    valore_testo(val, sizeof val, r);
    nv_snprintf(m, sizeof m, "%s · %s: %s", nome_di(r->nodo), r->nome, val);
    messaggio(m);
    if (finale) {
        nv_snprintf(m, sizeof m, "regola %x %d valore %d", r->nodo, r->id, v);
        nv_log(NV_LOG_INFO, m);
    }
}
static const char *const k_generi[2][8] = {
    { "house", "techno", "trance", "synthwave", "chiptune", "hip hop", "lo-fi", "ballata" },
    { "house", "techno", "trance", "synthwave", "chiptune", "hip hop", "lo-fi", "ballad" } };
static const char *const k_umori[2][4] = { { "Caso", "Scuro", "Luminoso", "Sospeso" }, { "Random", "Dark", "Bright", "Suspended" } };
static const char *const k_energie[2][4] = { { "Calma", "Media", "Alta", "Massima" }, { "Calm", "Medium", "High", "Max" } };
static void crea_salva(void) { const uint8_t c[3] = { (uint8_t)g_cr_genere, (uint8_t)g_cr_umore, (uint8_t)g_cr_energia }; nv_save("crea", c, 3); }
// chiede allo Studio un brano nuovo (EV_GENERA, suono::ParamGenera da 12 byte); la Variante: stessi parametri, seme nuovo
static void crea(int variante) {
    if (!g_regia) { messaggio(T(S_CREA_NEED)); return; }
    uint8_t d[12];
    uint32_t seme = (uint32_t)nv_rand();
    if (!seme) seme = 1;
    if (variante && g_cr_fatto) for (int i = 0; i < 12; i++) d[i] = g_cr_ultimo[i];
    else {
        d[4] = (uint8_t)g_cr_genere; d[5] = (uint8_t)g_cr_umore; d[6] = (uint8_t)g_cr_energia;
        d[7] = 0;                                       // bpm: lo sceglie il seme dentro la fascia del genere
        d[8] = 255;                                     // tonica dal seme
        d[9] = 1;                                       // durata normale
        d[10] = VERSIONE_GENERA & 0xFF; d[11] = VERSIONE_GENERA >> 8;
    }
    d[0] = (uint8_t)seme; d[1] = (uint8_t)(seme >> 8); d[2] = (uint8_t)(seme >> 16); d[3] = (uint8_t)(seme >> 24);
    for (int i = 0; i < 12; i++) g_cr_ultimo[i] = d[i];
    g_cr_fatto = 1;
    manda_evento(g_regia, EV_GENERA, d, 12, 3);
    char a[64], m[96];
    const int u = d[5] == 255 ? 0 : d[5] + 1;
    nv_snprintf(a, sizeof a, "%s, %s, %s", k_generi[g_lang][d[4] & 7], k_umori[g_lang][u & 3], k_energie[g_lang][d[6] & 3]);
    nv_snprintf(m, sizeof m, T(S_M_GENERA), a);
    messaggio(m);
    nv_snprintf(m, sizeof m, "genera genere %d umore %d energia %d seme %u", d[4], d[5], d[6], seme);
    nv_log(NV_LOG_INFO, m);
}
static void nomina(uint32_t capo, uint32_t uscita, int modo) {
    if (!g_net_ok) return;
    rete_nomina(&R, capo, uscita, (uint8_t)modo);
    messaggio(T(S_SENT));
    g_dirty |= D_BODY;
}

// ---- controlli ------------------------------------------------------------------------------------------------------
enum { K_PLAY, K_STOP, K_BPM_DN, K_BPM_UP, K_BOARDS, K_TAB, K_CLIP, K_STOPTR, K_STOPALL, K_ACT, K_SCENE, K_PG_PREV,
       K_PG_NEXT, K_FADER, K_HOLD, K_PAD, K_CLOCK, K_OUT, K_MODE, K_GRP_DN, K_GRP_UP, K_CMD, K_GENRE, K_MOOD, K_ENERGY,
       K_CREA, K_VARIANT };
typedef struct { short x, y, w, h; unsigned char kind, idx, sub; } Ctl;
#define MAXC 200
static Ctl g_ctl[MAXC];
static int g_nc;
static void add(int kind, int idx, int sub, int x, int y, int w, int h) {
    if (g_nc >= MAXC) return;
    Ctl *c = &g_ctl[g_nc++];
    c->x = (short)x; c->y = (short)y; c->w = (short)w; c->h = (short)h;
    c->kind = (unsigned char)kind; c->idx = (unsigned char)idx; c->sub = (unsigned char)sub;
}
static void col_rect(int t, int n, int x0, int wtot, int *x, int *w) {   // la colonna della traccia t (di n)
    int cw = (wtot - 2 * (n - 1)) / n;
    if (cw > 120) cw = 120;
    *x = x0 + t * (cw + 2);
    *w = cw;
}

// la vista RETE: dove stanno le sezioni (le scrive layout, le usa il disegno)
static int chip_w(const char *s) { int w = text_w(s, F_S) + 28; return w > NET_RW ? NET_RW : w < 84 ? 84 : w; }
static const char *nome_nodo(const RtNodo *n) { return n->nome[0] ? n->nome : "?"; }
static int g_clock_y, g_out_y, g_mode_y, g_grp_y;
static void layout_chips(int kind, int *y, int cap) {
    int x = NET_RX;
    int w = chip_w(kind == K_CLOCK ? T(S_AUTO) : T(S_NONE));
    add(kind, 0, 0, x, *y, w, 42);
    x += w + 6;
    for (int i = 0; i < RT_NODI; i++) {
        const RtNodo *n = &R.nd[i];
        if (!n->attivo || !(n->capacita & cap)) continue;
        w = chip_w(nome_nodo(n));
        if (x + w > NET_RX + NET_RW) { x = NET_RX; *y += 48; }
        add(kind, i + 1, 0, x, *y, w, 42);
        x += w + 6;
    }
    *y += 48;
}

// DEVICE: un pannello per scheda (nell'ordine in cui hanno pubblicato), 8 comandi per riga; quelle che non ci stanno
// si contano in g_dev_nascoste. I controlli hanno sub = 1 sulla prima casella di ogni pannello (il disegno ci mette il
// titolo sopra).
static int g_dev_y[COMANDI_MAX], g_dev_h[COMANDI_MAX], g_dev_k[COMANDI_MAX], g_ndev;
static void layout_device(void) {
    int y = BODY_Y + 8;
    g_ndev = 0; g_dev_nascoste = 0;
    uint32_t visti[COMANDI_MAX]; int nv = 0;
    for (int k = 0; k < g_nrem; k++) {
        const uint32_t nodo = g_rem[k].nodo;
        int gia = 0;
        for (int i = 0; i < nv; i++) if (visti[i] == nodo) gia = 1;
        if (gia || !rete_trova(&R, nodo)) continue;    // gia' messo, o scheda andata via
        visti[nv++] = nodo;
        int n = 0;
        for (int j = k; j < g_nrem; j++) if (g_rem[j].nodo == nodo) n++;
        const int righe = (n + 7) / 8, h = DEV_TITLE + righe * CMD_H + 8;
        if (y + h > TAB_Y - 4) { g_dev_nascoste++; continue; }
        g_dev_y[g_ndev] = y; g_dev_h[g_ndev] = h; g_dev_k[g_ndev] = k; g_ndev++;
        int ord[COMANDI_MAX], m = 0;                    // i comandi della scheda in ordine di id, come li pubblica
        for (int j = k; j < g_nrem; j++) if (g_rem[j].nodo == nodo) {
            int p = m++;
            while (p > 0 && g_rem[ord[p - 1]].id > g_rem[j].id) { ord[p] = ord[p - 1]; p--; }
            ord[p] = j;
        }
        for (int i = 0; i < m; i++) add(K_CMD, ord[i], 0, 12 + (i % 8) * (CMD_W + 3), y + DEV_TITLE + (i / 8) * CMD_H, CMD_W, CMD_H - 4);
        y += h + 6;
    }
}

static void layout(void) {
    g_nc = 0;
    // trasporto: sempre
    add(K_BPM_DN, 0, 0, 10, 8, 44, 48);
    add(K_BPM_UP, 0, 0, 182, 8, 44, 48);
    add(K_PLAY, 0, 0, 324, 6, 64, 52);
    add(K_STOP, 0, 0, 392, 6, 64, 52);
    add(K_BOARDS, 0, 0, 800, 6, 216, 52);
    const int n = tracce_n();
    if (g_view == V_SESSION) {
        for (int t = 0; t < n; t++) {
            int x, w;
            col_rect(t, n, TRK_X, TRK_W, &x, &w);
            for (int r = 0; r < ROWS; r++) add(K_CLIP, t, r, x, ROW_Y + r * ROW_STEP, w, ROW_STEP - 3);
            add(K_STOPTR, t, 0, x, STOP_Y, w, STOP_H);
            add(K_ACT, t, 0, x, ACT_Y, w, ACT_H);
        }
        for (int r = 0; r < ROWS; r++) add(K_SCENE, r, 0, MCOL_X, ROW_Y + r * ROW_STEP, MCOL_W, ROW_STEP - 3);
        add(K_STOPALL, 0, 0, MCOL_X, STOP_Y, MCOL_W, STOP_H);
        add(K_PG_PREV, 0, 0, MCOL_X, ACT_Y, MCOL_W / 2 - 2, ACT_H);
        add(K_PG_NEXT, 0, 0, MCOL_X + MCOL_W / 2 + 2, ACT_Y, MCOL_W / 2 - 2, ACT_H);
    } else if (g_view == V_MIXER) {
        for (int t = 0; t < n; t++) {
            int x, w;
            col_rect(t, n, TRK_X, MIX_W, &x, &w);
            add(K_FADER, t, 0, x, FZ_Y, w, FZ_H);
            add(K_ACT, t, 0, x, MACT_Y, w, ACT_H);
        }
        add(K_FADER, TRACCE_MAX, 0, MST_X, FZ_Y, MST_W, FZ_H);
    } else if (g_view == V_DEVICE) {
        layout_device();
    } else if (g_view == V_MAGIA) {
        add(K_HOLD, 0, 0, W - 16 - 132, BODY_Y + 8, 132, 46);
        add(K_PAD, 0, 0, PAD_X, PAD_Y, PAD_W, PAD_H);
    } else if (g_view == V_CREA) {
        const int cw = (CR_W - 3 * 8) / 4;
        for (int g = 0; g < 8; g++) add(K_GENRE, g, 0, CR_X + (g % 4) * (cw + 8), BODY_Y + 34 + (g / 4) * 58, cw, 52);
        for (int u = 0; u < 4; u++) add(K_MOOD, u, 0, CR_X + u * (cw + 8), BODY_Y + 178, cw, 52);
        for (int e = 0; e < 4; e++) add(K_ENERGY, e, 0, CR_X + e * (cw + 8), BODY_Y + 264, cw, 52);
        add(K_CREA, 0, 0, CR_X, BODY_Y + 362, 640, 76);
        add(K_VARIANT, 0, 0, CR_X + 648, BODY_Y + 362, CR_W - 648, 76);
    } else {
        int y = BODY_Y + 10;
        g_clock_y = y; y += 26;
        layout_chips(K_CLOCK, &y, RT_CAP_GUIDA);
        g_out_y = y; y += 26;
        layout_chips(K_OUT, &y, RT_CAP_SUONA);
        g_mode_y = y; y += 26;
        add(K_MODE, RT_MODO_TUTTE, 0, NET_RX, y, NET_RW, 42); y += 48;
        add(K_MODE, RT_MODO_UNA_USCITA, 0, NET_RX, y, NET_RW, 42); y += 52;
        g_grp_y = y + 44 <= TAB_Y - 30 ? y : -1;        // con tante schede il gruppo (di rado cambiato) lascia il posto
        if (g_grp_y >= 0) {
            add(K_GRP_DN, 0, 0, NET_RX + NET_RW - 172, y, 52, 44);
            add(K_GRP_UP, 0, 0, NET_RX + NET_RW - 52, y, 52, 44);
        }
    }
    for (int v = 0; v < V_N; v++) add(K_TAB, v, 0, 8 + v * TAB_STEP, TAB_Y + 6, TAB_W, 42);
}
static int ctl_at(int x, int y) {
    for (int i = 0; i < g_nc; i++) {
        const Ctl *c = &g_ctl[i];
        if (x >= c->x && x < c->x + c->w && y >= c->y && y < c->y + c->h) return i;
    }
    return -1;
}

// ---- il trasporto --------------------------------------------------------------------------------------------------
static void bottone(int x, int y, int w, int h, int on, int acceso) { panel(x, y, w, h, 4, on ? acceso : C_RAISED); }
// campo del trasporto: etichetta piccola sopra, valore sotto (come i display di Live)
static void campo(int x, int w, const char *label, const char *val, int f, int col) {
    text_box(x + 6, 10, w - 12, 14, label, F_S, C_DIM, 0, 1);
    text_box(x + 6, 28, w - 12, 26, val, f, col, 0, 1);
}

static void draw_top(int64_t now) {
    rect(0, 0, W, TOP_H, C_BAR);
    rect(0, TOP_H - 1, W, 1, C_DARK);
    const int vivo = regia_viva(now), ink = vivo ? C_INK : C_FAINT;
    char b[24];
    // il tempo: - [BPM 120] +, un gruppo solo
    panel(8, 6, 220, 52, 6, C_INSET);
    panel(10, 8, 44, 48, 4, C_RAISED);
    text_box(10, 8, 44, 48, "–", F_L, ink, 0, 1);
    panel(182, 8, 44, 48, 4, C_RAISED);
    text_box(182, 8, 44, 48, "+", F_L, ink, 0, 1);
    const int bpm = g_st.valido ? g_st.bpm : (int)(rete_milli_bpm(&R) / 1000);
    fmt_int(b, sizeof b, bpm);
    campo(56, 124, "BPM", b, F_L, vivo ? C_OR : C_FAINT);
    // i battiti della battuta, dall'orologio di rete
    for (int i = 0; i < 4; i++) {
        const int on = g_beat == i;
        panel(240 + i * 19, 24, 15, 15, 3, on ? (g_flash ? C_OR_HI : (i == 0 ? C_OR : C_AMBER)) : C_INSET);
    }
    // suona / ferma
    const int suona = g_st.valido && g_st.suona;
    bottone(324, 6, 64, 52, suona, RGB(60, 84, 56));
    tri_play(344, 20, 24, suona ? C_GREEN : ink);
    bottone(392, 6, 64, 52, 0, 0);
    rect(414, 22, 20, 20, suona ? C_INK : C_DIM);
    // dove si trova il brano: scena.riga (e il pattern, piccolo)
    panel(468, 6, 212, 52, 6, C_INSET);
    if (g_st.valido) nv_snprintf(b, sizeof b, "%d.%d", g_st.ord + 1, g_st.riga); else s_cpy(b, "–", sizeof b);
    campo(468, 140, T(S_POS), b, F_L, ink);
    rect(608, 14, 1, 36, C_RAISED);
    if (g_st.valido) fmt_int(b, sizeof b, g_st.pattern); else s_cpy(b, "–", sizeof b);
    campo(608, 72, "PAT", b, F_L, ink);
    // CPU della regia
    panel(692, 6, 96, 52, 6, C_INSET);
    text_box(696, 10, 88, 14, "CPU", F_S, C_DIM, 0, 1);
    if (g_st.valido) nv_snprintf(b, sizeof b, "%d%%", g_st.cpu); else s_cpy(b, "–", sizeof b);
    text_box(696, 26, 88, 20, b, F_M, g_st.valido && g_st.cpu >= 85 ? C_RED : ink, 0, 1);
    rect(704, 49, 72, 4, C_RAISED);
    if (g_st.valido && g_st.cpu) {
        const int cw = g_st.cpu >= 100 ? 72 : g_st.cpu * 72 / 100;
        rect(704, 49, cw, 4, g_st.cpu >= 85 ? C_RED : g_st.cpu >= 65 ? C_YEL : C_GREEN);
    }
    // chi comanda (la regia, o "solo") e il pallino del sincronismo: verde agganciato, rosso senza rete. Tocco: RETE
    const int sel = g_view == V_RETE;
    bottone(800, 6, 216, 52, sel, C_RAISED);
    if (sel) rect(800, 55, 216, 3, C_OR);
    const int sincro = g_net_ok && rete_sincronizzato(&R);
    nv_gfx_circle(816, 17, 5, !g_net_ok ? C_RED : sincro ? C_GREEN : C_FAINT);
    text_box(828, 10, 180, 14, T(S_CONTROL), F_S, C_DIM, 0, 0);
    const RtNodo *rg = g_regia ? rete_trova(&R, g_regia) : 0;
    int col = C_INK;
    if (!g_net_ok) { s_cpy(b, T(S_OFFLINE), sizeof b); col = C_RED; }
    else if (vivo) s_cpy(b, rg && rg->nome[0] ? rg->nome : "Studio", sizeof b);
    else if (g_st.valido) { s_cpy(b, T(S_QUIET), sizeof b); col = C_RED; }
    else { s_cpy(b, T(S_ALONE), sizeof b); col = C_DIM; }
    const int k = g_net_ok ? rete_nodi(&R) : 0;
    text_box(808, 26, k ? 150 : 200, 28, b, F_M, col, 0, 0);
    if (k) {                                            // quante schede, P4 compreso
        char n[8]; fmt_int(n, sizeof n, k + 1);
        panel(970, 28, 36, 24, 12, C_INSET);
        text_box(970, 28, 36, 24, n, F_S, C_INK, 0, 1);
    }
}

static void draw_tabs(int64_t now) {
    (void)now;
    rect(0, TAB_Y, W, H - TAB_Y, C_BAR);
    rect(0, TAB_Y, W, 1, C_DARK);
    const int nomi[V_N] = { S_SESSION, S_MIXER, S_DEVICE, S_MAGIC, S_CREATE, S_NETWORK };
    for (int v = 0; v < V_N; v++) {
        const int x = 8 + v * TAB_STEP, sel = g_view == v;
        panel(x, TAB_Y + 6, TAB_W, 42, 4, sel ? C_RAISED : C_PANEL);
        if (sel) rect(x, TAB_Y + 45, TAB_W, 3, C_OR);
        text_box(x + 4, TAB_Y + 6, TAB_W - 8, 42, T(nomi[v]), F_M, sel ? C_INK : C_DIM, 0, 1);
    }
}
// l'avviso breve (2,5 s) o, se manca la regia, lo stato della band: un riquadro in basso a destra sopra la vista
static void draw_avviso(int64_t now) {
    const char *m = 0;
    int col = C_OR_HI;
    if (g_msg[0] && now < g_msg_until) m = g_msg;
    else if (g_view == V_RETE || g_view == V_CREA) return;   // la plancia e CREA lo dicono gia' a modo loro
    else if (!g_net_ok) { m = T(S_NONET); col = C_RED; }
    else if (!g_st.valido) { m = T(S_WAIT); col = C_INK; }
    else if (!regia_viva(now)) { m = T(S_SILENT); col = C_RED; }
    if (!m) return;
    if (g_view == V_RETE) {                            // la riga del titolo della plancia, a sinistra
        panel(NET_LX, BODY_Y + 2, 2 * CARD_W + 8, 26, 4, C_BAR);
        text_box(NET_LX + 10, BODY_Y + 2, 2 * CARD_W - 12, 26, m, F_S, col, 0, 0);
        return;
    }
    int w = text_w(m, F_M) + 40;
    if (w > W - 40) w = W - 40;
    const int x = (W - w) / 2, y = BODY_Y + 2;
    panel(x, y, w, 32, 6, C_BAR);
    frame(x, y, w, 32, 1, C_OR_LO);
    text_box(x + 20, y, w - 40, 32, m, F_M, col, 0, 1);
}

// ---- SESSION ------------------------------------------------------------------------------------------------------------
static void attivatore(int x, int y, int w, int h, int t, int vivo, int muto) {
    char b[8];
    fmt_int(b, sizeof b, t + 1);
    const int acceso = vivo && !muto;
    panel(x + 4, y, w - 8, h, 4, acceso ? C_AMBER : C_RAISED);
    text_box(x + 4, y, w - 8, h, b, F_M, acceso ? C_AMBER : C_FAINT, acceso ? 1 : 0, 1);
}
static void testata(int x, int w, int t, int vivo) {     // la testata colorata della traccia
    char b[24];
    const int col = vivo ? tinta(t) : C_RAISED;
    rect(x, HEAD_Y, w, HEAD_H, col);
    const int altrove = g_st.valido && (g_st.altrove >> t) & 1, posto = altrove ? 16 : 0;   // il pallino ha il suo posto
    if (w >= 96) nv_snprintf(b, sizeof b, T(S_TRACK_N), t + 1); else fmt_int(b, sizeof b, t + 1);
    text_box(x + 6, HEAD_Y, w - 12 - posto, HEAD_H, b, F_S, vivo ? col : C_DIM, vivo ? 1 : 0, w >= 96 ? 0 : 1);
    if (altrove) {                                       // la suona un'altra scheda
        nv_gfx_circle(x + w - 10, HEAD_Y + HEAD_H / 2, 5, C_DARK);
        nv_gfx_circle(x + w - 10, HEAD_Y + HEAD_H / 2, 2, col);
    }
}
static void draw_session(int64_t now) {
    const int vivo = regia_viva(now), n = tracce_n();
    const uint16_t muti = muti_visti();
    char b[32];
    for (int t = 0; t < n; t++) {
        int x, w;
        col_rect(t, n, TRK_X, TRK_W, &x, &w);
        const int muto = (muti >> t) & 1;
        testata(x, w, t, vivo);
        for (int r = 0; r < ROWS; r++) {
            const int s = g_scene_page * ROWS + r, y = ROW_Y + r * ROW_STEP, h = ROW_STEP - 3;
            const int p = g_ordpat[s];
            const int gioca = vivo && clip_suona(t, s), attesa = g_clip_want[t] == s && !gioca;
            if (p < 0) {                                // clip non ancora conosciuta: casella vuota
                rect(x, y, w, h, C_SLOT);
                rect(x + w / 2 - 4, y + h / 2 - 4, 8, 8, C_PANEL);
            } else {
                const int col = vivo ? (muto ? C_RAISED : tinta(t)) : C_RAISED;
                rect(x, y, w, h, col);
                // il bottone della clip: triangolo verde se suona
                panel(x + 4, y + 6, 26, h - 12, 3, C_DARK);
                tri_play(x + 10, y + h / 2 - 7, 14, gioca ? C_GREEN : (vivo ? col : C_FAINT));
                if (w >= 70) {
                    nv_snprintf(b, sizeof b, "P%d", p);
                    text_box(x + 34, y, w - 40, h, b, F_S, col, 1, 0);
                }
                if (gioca) rect(x, y + h - 3, w * (g_st.riga % 64 + 1) / 64, 3, C_GREEN);   // dove si trova nel pattern
            }
            if (attesa) frame(x, y, w, h, 2, C_OR);         // lanciata: aspetta la battuta
        }
        // stop della traccia: quadrato pieno se suona qualcosa, vuoto se e' ferma
        const int ferma = !g_st.suona || clip_di(t) == -2;
        rect(x, STOP_Y, w, STOP_H, C_PANEL);
        if (ferma) frame(x + w / 2 - 7, STOP_Y + STOP_H / 2 - 7, 14, 14, 2, C_FAINT);
        else rect(x + w / 2 - 7, STOP_Y + STOP_H / 2 - 7, 14, 14, g_clip_want[t] == -2 ? C_OR : C_DIM);
        attivatore(x, ACT_Y, w, ACT_H, t, vivo, muto);
    }
    // la colonna delle scene
    rect(MCOL_X, HEAD_Y, MCOL_W, HEAD_H, C_RAISED);
    nv_snprintf(b, sizeof b, "%s %d–%d", T(S_SCENES), g_scene_page * ROWS + 1, g_scene_page * ROWS + ROWS);
    text_box(MCOL_X + 10, HEAD_Y, MCOL_W - 20, HEAD_H, b, F_S, C_INK, 0, 0);
    for (int r = 0; r < ROWS; r++) {
        const int s = g_scene_page * ROWS + r, y = ROW_Y + r * ROW_STEP, h = ROW_STEP - 3;
        const int cur = g_st.valido && g_st.ord == s, want = g_scene_want == s && !cur;
        rect(MCOL_X, y, MCOL_W, h, cur ? C_RAISED : C_PANEL);
        if (cur) rect(MCOL_X, y, 4, h, vivo ? C_OR : C_OR_LO);
        tri_play(MCOL_X + 14, y + h / 2 - 9, 18, want ? C_OR : cur && g_st.suona && vivo ? C_GREEN : cur ? C_INK : C_FAINT);
        nv_snprintf(b, sizeof b, T(S_SCENE_N), s + 1);
        text_box(MCOL_X + 42, y, MCOL_W - 42 - 52, h, b, F_M, cur ? C_INK : (vivo ? C_DIM : C_FAINT), 0, 0);
        if (g_ordpat[s] >= 0) { nv_snprintf(b, sizeof b, "P%d", g_ordpat[s]); text_box(MCOL_X + MCOL_W - 50, y, 40, h, b, F_S, C_DIM, 0, 2); }
        if (want) frame(MCOL_X, y, MCOL_W, h, 2, C_OR);
    }
    rect(MCOL_X, STOP_Y, MCOL_W, STOP_H, C_PANEL);
    rect(MCOL_X + 14, STOP_Y + STOP_H / 2 - 7, 14, 14, C_DIM);
    text_box(MCOL_X + 40, STOP_Y, MCOL_W - 50, STOP_H, T(S_STOP_ALL), F_S, C_INK, 0, 0);
    const int prev = g_scene_page > 0, next = g_scene_page < SC_PAGES - 1;
    bottone(MCOL_X, ACT_Y, MCOL_W / 2 - 2, ACT_H, 0, 0);
    text_box(MCOL_X, ACT_Y, MCOL_W / 2 - 2, ACT_H, "↑", F_L, prev ? C_INK : C_FAINT, 0, 1);
    bottone(MCOL_X + MCOL_W / 2 + 2, ACT_Y, MCOL_W / 2 - 2, ACT_H, 0, 0);
    text_box(MCOL_X + MCOL_W / 2 + 2, ACT_Y, MCOL_W / 2 - 2, ACT_H, "↓", F_L, next ? C_INK : C_FAINT, 0, 1);
}

// ---- MIXER -----------------------------------------------------------------------------------------------------------------
// meter a segmenti: verde, giallo in cima, rosso all'ultimo
static void meter(int x, int y, int w, int h, int lv, int spento) {
    panel(x, y, w, h, 2, C_INSET);
    const int seg = 6, n = (h - 4) / seg, acc = lv * n / 255;
    for (int i = 0; i < n; i++) {
        const int sy = y + h - 2 - (i + 1) * seg + 2;
        const int c = i >= acc ? C_METER_OFF : spento ? C_FAINT : i >= n * 9 / 10 ? C_RED : i >= n * 7 / 10 ? C_YEL : C_GREEN;
        rect(x + 2, sy, w - 4, seg - 2, c);
    }
}
static int fader_y(int v) { return FZ_Y + 14 + (VOL_MAX - v) * (FZ_H - 28) / VOL_MAX; }
static void fader(int x, int w, int v, int lv, int spento, int col) {   // meter e fader nella zona del fader di una striscia
    const int mw = w >= 80 ? 12 : 8;
    const int mx = x + w / 2 - mw - 6, gx = x + w / 2 + 8;
    meter(mx, FZ_Y + 6, mw, FZ_H - 12, lv, spento);
    // tacche: 0, -6, -12, -24 dB
    const int tacche[4] = { 64, 32, 16, 4 };
    for (int i = 0; i < 4; i++) rect(gx - 8, fader_y(tacche[i]), 20, 1, C_LINE);
    rect(gx, FZ_Y + 14, 4, FZ_H - 28, C_INSET);
    const int fy = fader_y(v);
    rect(gx, fy, 4, FZ_Y + FZ_H - 14 - fy, col);        // la parte accesa sotto il cursore
    int cw = w / 2 - 6; if (cw > 34) cw = 34; if (cw < 18) cw = 18;
    panel(gx + 2 - cw / 2, fy - 10, cw, 20, 3, C_INK);
    rect(gx + 2 - cw / 2 + 3, fy, cw - 6, 1, C_DARK);
}
static void draw_mixer(int64_t now) {
    const int vivo = regia_viva(now), n = tracce_n(), ink = vivo ? C_INK : C_FAINT;
    const uint16_t muti = muti_visti();
    char b[16];
    int picco = 0;
    for (int t = 0; t < n; t++) {
        int x, w;
        col_rect(t, n, TRK_X, MIX_W, &x, &w);
        const int muto = (muti >> t) & 1, v = vol_di(t);
        rect(x, HEAD_Y, w, MACT_Y + ACT_H + 2 - HEAD_Y, C_PANEL);
        testata(x, w, t, vivo);
        fmt_db(b, sizeof b, v);
        panel(x + 4, DB_Y, w - 8, 26, 3, C_INSET);
        text_box(x + 6, DB_Y, w - 12, 26, b, F_S, g_vloc[t] >= 0 ? C_OR_HI : ink, 0, 1);
        const int lv = vivo && g_st.suona && t < 15 ? g_st.livello[t] : 0;
        if (!muto && lv > picco) picco = lv;
        fader(x, w, v, lv, muto, vivo && !muto ? tinta(t) : C_FAINT);
        attivatore(x, MACT_Y, w, ACT_H, t, vivo, muto);
    }
    // il master: volume generale; il meter e' il picco delle tracce (lo Studio non manda il livello del mix)
    rect(MST_X, HEAD_Y, MST_W, MACT_Y + ACT_H + 2 - HEAD_Y, C_PANEL);
    rect(MST_X, HEAD_Y, MST_W, HEAD_H, C_RAISED);
    text_box(MST_X + 8, HEAD_Y, MST_W - 16, HEAD_H, T(S_MASTER), F_S, C_INK, 0, 1);
    const int vg = vol_di(TRACCE_MAX);
    fmt_db(b, sizeof b, vg);
    panel(MST_X + 4, DB_Y, MST_W - 8, 26, 3, C_INSET);
    text_box(MST_X + 6, DB_Y, MST_W - 12, 26, b, F_S, g_vloc[TRACCE_MAX] >= 0 ? C_OR_HI : ink, 0, 1);
    fader(MST_X, MST_W, vg, picco, 0, vivo ? C_OR : C_FAINT);
    text_box(MST_X + 4, MACT_Y, MST_W - 8, ACT_H, T(S_LEVELS_NOTE), F_S, C_FAINT, 0, 1);
}

// ---- DEVICE --------------------------------------------------------------------------------------------------------------
static const signed char k_anello[25][2] = {
    {-23,23}, {-27,18}, {-30,12}, {-31,6}, {-32,0}, {-31,-6}, {-30,-12}, {-27,-18}, {-23,-23}, {-18,-27}, {-12,-30},
    {-6,-31}, {0,-32}, {6,-31}, {12,-30}, {18,-27}, {23,-23}, {27,-18}, {30,-12}, {31,-6}, {32,0}, {31,6}, {30,12},
    {27,18}, {23,23} };                                // l'anello della manopola: 270 gradi, da sinistra in basso
static void manopola(int cx, int cy, int v, int top, int vivo) {
    const int acc = top > 0 ? (v * 24 + top / 2) / top : 0;
    for (int i = 0; i < 25; i++) {                      // l'anello: i punti della tabella e quelli in mezzo, senza buchi
        const int c = i <= acc && v > 0 ? (vivo ? C_OR : C_OR_LO) : C_RAISED;
        nv_gfx_circle(cx + k_anello[i][0], cy + k_anello[i][1], 3, c);
        if (i < 24) {
            const int c2 = i < acc && v > 0 ? (vivo ? C_OR : C_OR_LO) : C_RAISED;
            nv_gfx_circle(cx + (k_anello[i][0] + k_anello[i + 1][0]) / 2, cy + (k_anello[i][1] + k_anello[i + 1][1]) / 2, 3, c2);
        }
    }
    nv_gfx_circle(cx, cy, 22, C_PANEL);
    nv_gfx_circle(cx, cy, 20, C_RAISED);
    const int a = acc > 24 ? 24 : acc;                  // la lancetta
    nv_gfx_line(cx, cy, cx + k_anello[a][0] * 18 / 32, cy + k_anello[a][1] * 18 / 32, C_INK);
    nv_gfx_line(cx + 1, cy, cx + 1 + k_anello[a][0] * 18 / 32, cy + k_anello[a][1] * 18 / 32, C_INK);
}
static void draw_device(int64_t now) {
    const int vivo = regia_viva(now) || g_net_ok;
    char b[48];
    if (!g_ndev) {
        text_box(40, BODY_Y + 150, W - 80, 40, T(S_NO_DEVICES), F_L, C_DIM, 0, 1);
        text_box(40, BODY_Y + 200, W - 80, 30, T(S_NO_DEVICES2), F_S, C_FAINT, 0, 1);
    }
    for (int d = 0; d < g_ndev; d++) {
        const int y = g_dev_y[d], h = g_dev_h[d];
        panel(8, y, W - 16, h, 4, C_PANEL);
        rect(8, y, W - 16, DEV_TITLE - 4, C_BAR);
        nv_gfx_circle(26, y + 17, 7, C_OR);             // l'attivatore del device (la scheda c'e')
        text_box(42, y, 400, DEV_TITLE - 4, nome_di(g_rem[g_dev_k[d]].nodo), F_M, C_INK, 0, 0);
    }
    for (int i = 0; i < g_nc; i++) {
        const Ctl *c = &g_ctl[i];
        if (c->kind != K_CMD) continue;
        const Remoto *r = &g_rem[c->idx];
        const int x = c->x, y = c->y, w = c->w, mio = now < r->mio_fino;
        text_box(x + 4, y + 2, w - 8, 22, r->nome, F_S, C_INK, 0, 1);
        valore_testo(b, sizeof b, r);
        if (r->tipo == CM_MANOPOLA) {
            manopola(x + w / 2, y + 58, r->valore, r->massimo, vivo);
            text_box(x + 4, y + 88, w - 8, 22, b, F_S, mio ? C_OR_HI : C_DIM, 0, 1);
        } else if (r->tipo == CM_INTERRUTTORE) {
            const int on = r->valore != 0;
            panel(x + 14, y + 38, w - 28, 44, 4, on ? C_OR : C_RAISED);
            text_box(x + 14, y + 38, w - 28, 44, b, F_M, on ? C_OR : C_DIM, on ? 1 : 0, 1);
        } else if (r->tipo == CM_SCELTA) {
            const int nv = r->voci ? r->voci : r->massimo + 1, n = nv > 8 ? 8 : nv;
            const int pw = (w - 28 - (n - 1) * 3) / (n ? n : 1);
            for (int k = 0; k < n; k++) panel(x + 14 + k * (pw + 3), y + 38, pw, 28, 3, k == r->valore ? C_OR : C_RAISED);
            text_box(x + 4, y + 72, w - 8, 22, b, F_S, mio ? C_OR_HI : C_DIM, 0, 1);
        } else {
            panel(x + 14, y + 38, w - 28, 44, 22, mio ? C_OR : C_RAISED);
            text_box(x + 14, y + 38, w - 28, 44, r->nome, F_S, mio ? C_OR : C_INK, mio ? 1 : 0, 1);
        }
    }
    if (g_dev_nascoste) {
        nv_snprintf(b, sizeof b, T(S_HIDDEN), g_dev_nascoste);
        text_box(16, TAB_Y - 30, W - 32, 24, b, F_S, C_FAINT, 0, 2);
    }
}

// ---- MAGIA ---------------------------------------------------------------------------------------------------------------
static void pad_xy(int *px, int *py) {
    *px = PAD_X + (g_pad_x + 127) * (PAD_W - 1) / 254;
    *py = PAD_Y + (255 - g_pad_y) * (PAD_H - 1) / 255;
}
static void draw_magia(int64_t now) {
    (void)now;
    char b[64];
    panel(8, BODY_Y + 4, W - 16, 54, 4, C_BAR);
    nv_gfx_circle(30, BODY_Y + 31, 9, g_pad_on ? C_OR : C_RAISED);   // l'attivatore del device
    text_box(48, BODY_Y + 4, 200, 54, T(S_MAGIC), F_L, C_INK, 0, 0);
    if (g_pad_on) nv_snprintf(b, sizeof b, "%s %d   ·   %s %d%%", T(S_FILTER), g_pad_x, T(S_ECHO), g_pad_y * 100 / 255);
    else nv_snprintf(b, sizeof b, "%s ↔     %s ↕", T(S_FILTER), T(S_ECHO));
    text_box(260, BODY_Y + 4, W - 260 - 170, 54, b, F_M, g_pad_on ? C_OR_HI : C_DIM, 0, 1);
    bottone(W - 16 - 132, BODY_Y + 8, 132, 46, g_pad_hold, C_OR);
    text_box(W - 16 - 132, BODY_Y + 8, 132, 46, T(S_HOLD), F_M, g_pad_hold ? C_OR : C_INK, g_pad_hold ? 1 : 0, 1);
    panel(PAD_X, PAD_Y, PAD_W, PAD_H, 6, C_INSET);
    for (int i = 1; i < 8; i++) rect(PAD_X + i * PAD_W / 8, PAD_Y + 8, 1, PAD_H - 16, i == 4 ? C_RAISED : C_GRID);
    for (int i = 1; i < 4; i++) rect(PAD_X + 8, PAD_Y + i * PAD_H / 4, PAD_W - 16, 1, C_GRID);
    nv_snprintf(b, sizeof b, "← %s →", T(S_FILTER));
    text_box(PAD_X, PAD_Y + PAD_H - 36, PAD_W, 30, b, F_M, C_FAINT, 0, 1);
    nv_snprintf(b, sizeof b, "%s ↑", T(S_ECHO));
    text_box(PAD_X + 16, PAD_Y + 8, 200, 30, b, F_M, C_FAINT, 0, 0);
    if (g_pad_on) {
        int px, py;
        pad_xy(&px, &py);
        rect(px, PAD_Y + 4, 1, PAD_H - 8, C_OR_LO);
        rect(PAD_X + 4, py, PAD_W - 8, 1, C_OR_LO);
        nv_gfx_circle(px, py, 30, C_OR);
        nv_gfx_circle(px, py, 25, C_INSET);
        nv_gfx_circle(px, py, 12, C_OR_HI);
    }
}

// ---- CREA ----------------------------------------------------------------------------------------------------------------
static void scelta(const Ctl *c, const char *lab, int sel) {   // un "chip" grande da toccare
    panel(c->x, c->y, c->w, c->h, 4, sel ? C_OR : C_PANEL);
    text_box(c->x + 10, c->y, c->w - 20, c->h, lab, F_M, sel ? C_OR : C_INK, sel ? 1 : 0, 1);
}
static void draw_crea(int64_t now) {
    const int vivo = regia_viva(now);
    text_box(CR_X, BODY_Y + 6, 400, 26, T(S_GENRE), F_S, C_DIM, 0, 0);
    text_box(CR_X, BODY_Y + 150, 400, 26, T(S_MOOD), F_S, C_DIM, 0, 0);
    text_box(CR_X, BODY_Y + 236, 400, 26, T(S_ENERGY), F_S, C_DIM, 0, 0);
    for (int i = 0; i < g_nc; i++) {
        const Ctl *c = &g_ctl[i];
        if (c->kind == K_GENRE) scelta(c, k_generi[g_lang][c->idx], g_cr_genere == c->idx);
        else if (c->kind == K_MOOD) scelta(c, k_umori[g_lang][c->idx], c->idx == 0 ? g_cr_umore == 255 : g_cr_umore == c->idx - 1);
        else if (c->kind == K_ENERGY) scelta(c, k_energie[g_lang][c->idx], g_cr_energia == c->idx);
        else if (c->kind == K_CREA) {
            panel(c->x, c->y, c->w, c->h, 6, vivo ? C_OR : C_OR_LO);
            text_box(c->x, c->y, c->w, c->h, T(S_CREATE_SONG), F_L, vivo ? C_OR : C_OR_LO, 1, 1);
        } else if (c->kind == K_VARIANT) {
            panel(c->x, c->y, c->w, c->h, 6, C_RAISED);
            text_box(c->x, c->y, c->w, c->h, T(S_VARIATION), F_L, g_cr_fatto ? C_INK : C_FAINT, 0, 1);
        }
    }
    text_box(CR_X, BODY_Y + 322, CR_W, 34, vivo ? T(S_CREA_BY) : T(S_CREA_NEED), F_M, vivo ? C_DIM : C_RED, 0, 1);
}

// ---- RETE: la plancia ---------------------------------------------------------------------------------------------------
static void caps_text(char *o, int cap, uint8_t c) {
    o[0] = 0;
    const int s[4] = { S_CAP_PLAY, S_CAP_CTRL, S_CAP_SCREEN, S_CAP_LEAD };
    const uint8_t m[4] = { RT_CAP_SUONA, RT_CAP_COMANDA, RT_CAP_SCHERMO, RT_CAP_GUIDA };
    for (int i = 0; i < 4; i++) if (c & m[i]) {
        char t[96];
        nv_snprintf(t, sizeof t, o[0] ? "%s · %s" : "%s%s", o, T(s[i]));
        s_cpy(o, t, cap);
    }
}
static const StoriaCpu *storia_di(uint32_t id) {
    for (int i = 0; i < QUADRO_MAX; i++) if (g_storia[i].id == id && g_storia[i].n) return &g_storia[i];
    return 0;
}
// un riquadro della plancia, cinque righe: nome e sincronia; ruoli e uscita; CPU (numero e grafico nel tempo) e RAM;
// le 16 tracce che suona coi loro colori; risorse e comandi pubblicati
static void riquadro(int x, int y, uint32_t id, const char *nome, int io, const Scheda *q, uint8_t cap, int sincro_nodo) {
    char b[96];
    panel(x, y, CARD_W, CARD_H, 5, io ? C_RAISED : C_PANEL);
    if (io) rect(x, y + 6, 3, CARD_H - 12, C_OR);
    // 1. nome, e a destra la sincronia: verde sotto 2 ms, giallo sotto 10, rosso oltre
    int sc = C_FAINT;
    if (q) {
        const int a = q->scarto < 0 ? -q->scarto : q->scarto;
        sc = a < 20 ? C_GREEN : a < 100 ? C_YEL : C_RED;
        nv_snprintf(b, sizeof b, "%s%d,%d ms", q->scarto < 0 ? "-" : "+", a / 10, a % 10);
    } else if (io && sincro_nodo && R.id_capo != R.id) {   // il P4: la precisione del suo orologio (dispersione misurata)
        const int d = (int)(R.dispersione / 100);       // decimi di ms
        sc = d < 20 ? C_GREEN : d < 100 ? C_YEL : C_RED;
        nv_snprintf(b, sizeof b, "±%d,%d ms", d / 10, d % 10);
    } else if (sincro_nodo) { sc = C_GREEN; s_cpy(b, "ok", sizeof b); }
    else s_cpy(b, "–", sizeof b);
    const int sw = text_w(b, F_S);
    text_box(x + CARD_W - 10 - sw, y + 6, sw, 26, b, F_S, C_INK, 0, 2);
    nv_gfx_circle(x + CARD_W - 20 - sw, y + 19, 6, sc);
    text_box(x + 12, y + 4, CARD_W - 52 - sw, 30, nome, F_M, C_INK, 0, 0);
    // 2. ruoli (badge colorati) e, a destra, l'uscita
    static const int ruoli_s[5] = { S_ROLE_REGIA, S_ROLE_OUT, S_ROLE_TEMPO, S_ROLE_PONTE, S_ROLE_CALC };
    static const int ruoli_c[5] = { 0xFC60, 0x5E89, 0xFEA0, 0x3EBF, 0xB4BF };
    uint8_t ruoli = q ? q->ruoli : 0;
    if (!q) {                                           // senza quadro: quello che si sa dagli annunci
        if (id == R.id_capo) ruoli |= RU_TEMPO;
        if (cap & RT_CAP_CALCOLA) ruoli |= RU_CALCOLO;
        if (cap & RT_CAP_PONTE) ruoli |= RU_PONTE;
        if (id == g_regia) ruoli |= RU_REGIA;
        if (id == R.nom.uscita) ruoli |= RU_MASTER;
    }
    static const int usc[4] = { S_OUT_NONE, S_OUT_SPK, S_OUT_J8, S_OUT_J16 };
    const int ha_uscita = q ? q->uscita : (cap & RT_CAP_SUONA) != 0;
    s_cpy(b, T(usc[q ? q->uscita & 3 : ha_uscita ? 1 : 0]), sizeof b);
    const int uw = text_w(b, F_S);
    text_box(x + CARD_W - 10 - uw, y + 36, uw, 22, b, F_S, ha_uscita ? C_INK : C_FAINT, 0, 2);
    int xb = x + 12;
    for (int i = 0; i < 5; i++) if (ruoli >> i & 1) {
        const int tw = text_w(T(ruoli_s[i]), F_S) + 12;
        if (xb + tw > x + CARD_W - 18 - uw) break;
        panel(xb, y + 36, tw, 22, 4, ruoli_c[i]);
        text_box(xb, y + 36, tw, 22, T(ruoli_s[i]), F_S, ruoli_c[i], 1, 1);
        xb += tw + 4;
    }
    // 3. CPU: numero, grafico nel tempo; RAM
    text_box(x + 12, y + 64, 60, 16, "CPU", F_S, C_DIM, 0, 0);
    if (q) nv_snprintf(b, sizeof b, "%d%%", q->carico); else s_cpy(b, "–", sizeof b);
    text_box(x + 12, y + 80, 64, 22, b, F_M, q && q->carico >= 85 ? C_RED : C_INK, 0, 0);
    const int gx = x + 80, gy = y + 64, gw = 124, gh = 38;
    panel(gx, gy, gw, gh, 3, C_INSET);
    const StoriaCpu *h = q ? storia_di(id) : 0;
    if (h) for (int i = 0; i < h->n; i++) {             // il piu' vecchio a sinistra
        const int v = h->v[(h->pos - h->n + i + STORIA) % STORIA], bh = v * (gh - 6) / 100;
        const int bw = (gw - 6) / STORIA, bx = gx + 3 + i * bw;
        if (bh > 0) rect(bx, gy + gh - 3 - bh, bw > 1 ? bw - 1 : 1, bh, v >= 85 ? C_RED : v >= 65 ? C_YEL : C_GREEN);
    }
    if (io) {                                           // il P4 non ha un carico da mostrare: il giro dell'orologio
        text_box(x + 214, y + 64, CARD_W - 222, 16, T(S_ROUNDTRIP), F_S, C_DIM, 0, 0);
        if (sincro_nodo && R.giro_min) nv_snprintf(b, sizeof b, "%d ms", (int)((R.giro_min + 500) / 1000)); else s_cpy(b, "–", sizeof b);
        text_box(x + 214, y + 80, CARD_W - 222, 22, b, F_M, C_INK, 0, 0);
    } else text_box(x + 214, y + 64, CARD_W - 222, 16, "RAM", F_S, C_DIM, 0, 0);
    if (io) {}
    else if (!q) s_cpy(b, "–", sizeof b);
    else if (q->ram_kb >= 1000) nv_snprintf(b, sizeof b, "%d,%d MB", q->ram_kb / 1024, q->ram_kb % 1024 * 10 / 1024);
    else nv_snprintf(b, sizeof b, "%d KB", q->ram_kb);
    if (!io) text_box(x + 214, y + 80, CARD_W - 222, 22, b, F_M, C_INK, 0, 0);
    // 4. le 16 tracce che suona
    for (int t = 0; t < TRACCE_MAX; t++) {
        const int on = q && (q->tracce >> t & 1);
        rect(x + 12 + t * 19, y + 108, 16, 12, on ? tinta(t) : C_SLOT);
    }
    // 5. risorse e comandi pubblicati
    int mot = 0, kit = 0, cmd = 0;
    for (int i = 0; i < g_nris; i++) if (g_ris[i].nodo == id) { if (g_ris[i].tipo == RS_KIT) kit++; else mot++; }
    for (int i = 0; i < g_nrem; i++) if (g_rem[i].nodo == id) cmd++;
    nv_snprintf(b, sizeof b, "%s %d  ·  %s %d  ·  %s %d", T(S_ENGINES), mot, T(S_KITS), kit, T(S_CMDS), cmd);
    text_box(x + 12, y + 122, CARD_W - 24, 20, b, F_S, C_DIM, 0, 0);
}
static void draw_rete(int64_t now) {
    char b[96], cap[96];
    // a sinistra la plancia: questo P4, poi le schede del quadro della regia (o, senza, come si annunciano)
    const int dal_quadro = g_nquadro && now - g_quadro_t < 3000000;
    int n = 0, nascoste = 0;
    caps_text(cap, sizeof cap, R.cap);
    riquadro(NET_LX, BODY_Y + 30, R.id, NOME_NODO, 1, 0, R.cap, g_net_ok && rete_sincronizzato(&R));
    n = 1;
    text_box(NET_LX, BODY_Y + 4, 2 * CARD_W, 22, dal_quadro ? T(S_FROM_REGIA) : T(S_FROM_NODES), F_S, C_DIM, 0, 0);
    if (dal_quadro) {
        for (int i = 0; i < g_nquadro; i++) {
            const Scheda *q = &g_quadro[i];
            if (q->id == R.id) continue;
            if (n >= 6) { nascoste++; continue; }
            const RtNodo *nd = rete_trova(&R, q->id);
            riquadro(NET_LX + (n % 2) * (CARD_W + 8), BODY_Y + 30 + (n / 2) * (CARD_H + 4), q->id, nd ? nome_nodo(nd) : "?", 0, q,
                     nd ? nd->capacita : 0, nd && nd->sincro);
            n++;
        }
    }
    for (int i = 0; i < RT_NODI; i++) {                 // le schede che il quadro non ha (P4 escluso: c'e' gia')
        const RtNodo *nd = &R.nd[i];
        if (!nd->attivo) continue;
        int nel = 0;
        if (dal_quadro) for (int k = 0; k < g_nquadro; k++) if (g_quadro[k].id == nd->id) nel = 1;
        if (nel) continue;
        if (n >= 6) { nascoste++; continue; }
        riquadro(NET_LX + (n % 2) * (CARD_W + 8), BODY_Y + 30 + (n / 2) * (CARD_H + 4), nd->id, nome_nodo(nd), 0, 0, nd->capacita,
                 nd->sincro || R.id_capo == nd->id);
        n++;
    }
    if (nascoste) { nv_snprintf(b, sizeof b, T(S_HIDDEN), nascoste); text_box(NET_LX, TAB_Y - 22, 2 * CARD_W, 20, b, F_S, C_FAINT, 0, 2); }
    // a destra la nomina: chi tiene il tempo, chi e' l'uscita, come suona la band, il gruppo
    text_box(NET_RX, g_clock_y, NET_RW, 22, T(S_CLOCK), F_S, C_DIM, 0, 0);
    text_box(NET_RX, g_out_y, NET_RW, 22, T(S_OUTPUT), F_S, C_DIM, 0, 0);
    text_box(NET_RX, g_mode_y, NET_RW, 22, T(S_MODE), F_S, C_DIM, 0, 0);
    for (int i = 0; i < g_nc; i++) {
        const Ctl *c = &g_ctl[i];
        const char *lab = 0;
        int sel = 0;
        if (c->kind == K_CLOCK || c->kind == K_OUT) {
            const uint32_t id = c->idx ? R.nd[c->idx - 1].id : 0;
            lab = c->idx ? nome_nodo(&R.nd[c->idx - 1]) : (c->kind == K_CLOCK ? T(S_AUTO) : T(S_NONE));
            sel = (c->kind == K_CLOCK ? R.nom.capo : R.nom.uscita) == id;
        } else if (c->kind == K_MODE) {
            lab = c->idx == RT_MODO_TUTTE ? T(S_MODE_ALL) : T(S_MODE_ONE);
            sel = R.nom.modo == c->idx;
        } else continue;
        panel(c->x, c->y, c->w, c->h, 4, sel ? C_OR : C_PANEL);
        text_box(c->x + 10, c->y, c->w - 20, c->h, lab, F_S, sel ? C_OR : C_INK, sel ? 1 : 0, c->kind == K_MODE ? 0 : 1);
    }
    nv_snprintf(b, sizeof b, T(S_COUNTERS), R.ricevuti, R.inviati, g_stati_ricevuti, g_telecomandi);
#ifdef ARC_MOTORE
    if (g_motore == 0) s_cpy(b, T(S_SOUND_SLOW), sizeof b);   // il nodo che suona, al posto dei contatori (sono nel registro)
    else if (g_motore > 0) {
        AmInfo a; am_info(&a);
        int nt = 0; for (int t = 0; t < 16; t++) nt += a.tracce >> t & 1;
        if (nt) nv_snprintf(b, sizeof b, T(S_SOUND), nt, a.carico, a.au_mandati); else s_cpy(b, T(S_SOUND_WAIT), sizeof b);
    }
#endif
    text_box(NET_RX, TAB_Y - 24, NET_RW, 20, b, F_S, C_FAINT, 0, 2);
    if (g_grp_y < 0) return;                            // gruppo: sessioni separate nella stessa rete
    text_box(NET_RX, g_grp_y, NET_RW - 180, 44, T(S_GROUP), F_M, C_INK, 0, 0);
    bottone(NET_RX + NET_RW - 172, g_grp_y, 52, 44, 0, 0);
    text_box(NET_RX + NET_RW - 172, g_grp_y, 52, 44, "–", F_L, C_INK, 0, 1);
    panel(NET_RX + NET_RW - 116, g_grp_y, 60, 44, 4, C_INSET);
    fmt_int(b, sizeof b, g_gruppo);
    text_box(NET_RX + NET_RW - 116, g_grp_y, 60, 44, b, F_L, C_OR, 0, 1);
    bottone(NET_RX + NET_RW - 52, g_grp_y, 52, 44, 0, 0);
    text_box(NET_RX + NET_RW - 52, g_grp_y, 52, 44, "+", F_L, C_INK, 0, 1);
}

static void focus_ring(void) {
    if (!g_kbd || g_focus < 0 || g_focus >= g_nc) return;
    const Ctl *c = &g_ctl[g_focus];
    frame(c->x - 2, c->y - 2, c->w + 4, c->h + 4, 2, C_OR);
}
static int64_t g_draw_max, g_draw_ult;
static uint32_t g_draws;
static void draw(int64_t now) {
    const int64_t t0 = ora_us();
    layout();
    if (g_dirty & D_TOP) draw_top(now);
    if (g_dirty & D_BODY) {
        rect(0, BODY_Y, W, BODY_H, C_BG);
        if (g_view == V_SESSION) draw_session(now);
        else if (g_view == V_MIXER) draw_mixer(now);
        else if (g_view == V_DEVICE) draw_device(now);
        else if (g_view == V_MAGIA) draw_magia(now);
        else if (g_view == V_CREA) draw_crea(now);
        else draw_rete(now);
        draw_avviso(now);
    }
    if (g_dirty & D_TABS) draw_tabs(now);
    focus_ring();
    g_dirty = 0;
    g_draw_ult = ora_us() - t0;
    if (g_draw_ult > g_draw_max) g_draw_max = g_draw_ult;
    g_draws++;
}

// ---- azioni ---------------------------------------------------------------------------------------------------------------
static void vista(int v) {
    if (v == g_view) return;
    g_view = v;
    g_focus = -1;
    g_dirty = D_ALL;
}
static void gruppo(int d) {
    int g = g_gruppo + d;
    if (g < 0) g = 0;
    if (g > 255) g = 255;
    if (g == g_gruppo) return;
    g_gruppo = g;
    nv_save("gruppo", &g_gruppo, sizeof g_gruppo);
    if (g_net_ok) { rete_lascia(&R); sessione_avvia(); }
    char m[32];
    nv_snprintf(m, sizeof m, T(S_M_GROUP), g);
    messaggio(m);
    g_dirty = D_ALL;
}
static void pad_metti(int x, int y) {          // dal punto dello schermo ai valori del pad
    if (x < PAD_X) x = PAD_X;
    if (x > PAD_X + PAD_W - 1) x = PAD_X + PAD_W - 1;
    if (y < PAD_Y) y = PAD_Y;
    if (y > PAD_Y + PAD_H - 1) y = PAD_Y + PAD_H - 1;
    g_pad_x = (x - PAD_X) * 254 / (PAD_W - 1) - 127;
    g_pad_y = (PAD_Y + PAD_H - 1 - y) * 255 / (PAD_H - 1);
    g_dirty |= D_BODY;
}
static void pad_spegni(int64_t now) {
    if (!g_pad_on) return;
    g_pad_on = 0;
    pad_manda(now, 1);
    g_dirty |= D_BODY;
}

// esegue il controllo i (tocco o tastiera)
static void attiva(int i, int64_t now) {
    if (i < 0 || i >= g_nc) return;
    const Ctl *c = &g_ctl[i];
    switch (c->kind) {
    case K_PLAY: suona_ferma(1); break;
    case K_STOP: suona_ferma(0); break;
    case K_BPM_DN: tempo(0); break;
    case K_BPM_UP: tempo(1); break;
    case K_BOARDS: vista(V_RETE); break;
    case K_TAB: vista(c->idx); break;
    case K_CLIP: clip(c->idx, g_scene_page * ROWS + c->sub, now); break;
    case K_STOPTR: clip(c->idx, -1, now); break;
    case K_STOPALL: ferma_tutte(now); break;
    case K_ACT: muta(c->idx, now); break;
    case K_SCENE: scena(g_scene_page * ROWS + c->idx, now); break;
    case K_PG_PREV: if (g_scene_page > 0) { g_scene_page--; g_dirty |= D_BODY; } break;
    case K_PG_NEXT: if (g_scene_page < SC_PAGES - 1) { g_scene_page++; g_dirty |= D_BODY; } break;
    case K_FADER: volume(c->idx, vol_di(c->idx) >= VOL_MAX ? 0 : vol_di(c->idx) + 4, now, 1); break;   // da tastiera: Invio sale
    case K_HOLD:
        g_pad_hold = !g_pad_hold;
        if (!g_pad_hold) pad_spegni(now);
        g_dirty |= D_BODY;
        break;
    case K_PAD:                                         // da tastiera: Invio accende al centro o spegne
        if (g_pad_on) pad_spegni(now);
        else { g_pad_on = 1; g_pad_x = 0; g_pad_y = 128; pad_manda(now, 1); g_dirty |= D_BODY; }
        break;
    case K_CLOCK: nomina(c->idx ? R.nd[c->idx - 1].id : 0, R.nom.uscita, R.nom.modo); break;
    case K_OUT: nomina(R.nom.capo, c->idx ? R.nd[c->idx - 1].id : 0, R.nom.modo); break;
    case K_MODE:
        if (c->idx == RT_MODO_UNA_USCITA && !R.nom.uscita) { messaggio(T(S_NEED_OUT)); break; }
        nomina(R.nom.capo, R.nom.uscita, c->idx);
        break;
    case K_GRP_DN: gruppo(-1); break;
    case K_GRP_UP: gruppo(1); break;
    case K_GENRE: g_cr_genere = c->idx; crea_salva(); g_dirty |= D_BODY; break;
    case K_MOOD: g_cr_umore = c->idx ? c->idx - 1 : 255; crea_salva(); g_dirty |= D_BODY; break;
    case K_ENERGY: g_cr_energia = c->idx; crea_salva(); g_dirty |= D_BODY; break;
    case K_CREA: crea(0); break;
    case K_VARIANT: crea(1); break;
    case K_CMD: {                                       // tocco su un comando: interruttore, scelta e pulsante agiscono subito
        const Remoto *r = &g_rem[c->idx];
        const int nv = r->voci ? r->voci : r->massimo + 1;
        if (r->tipo == CM_INTERRUTTORE) regola(c->idx, !r->valore, now, 1);
        else if (r->tipo == CM_SCELTA) regola(c->idx, (r->valore + 1) % (nv ? nv : 1), now, 1);
        else if (r->tipo == CM_PULSANTE) regola(c->idx, 1, now, 1);
        else regola(c->idx, r->valore >= r->massimo ? 0 : r->valore + (r->massimo + 9) / 10, now, 1);   // manopola da tastiera
        break;
    }
    }
}

// ---- tocco ----------------------------------------------------------------------------------------------------------------
static int g_prev, g_down_ctl = -1, g_pad_drag, g_fader = -1, g_fader_v0, g_fader_y0, g_knob = -1, g_knob_v0, g_knob_y0;
static int64_t g_rep_t;
static int subito(int kind) {                   // questi agiscono appena il dito tocca (suonare non aspetta)
    return kind == K_PLAY || kind == K_STOP || kind == K_BPM_DN || kind == K_BPM_UP || kind == K_CLIP ||
           kind == K_STOPTR || kind == K_STOPALL || kind == K_ACT || kind == K_SCENE || kind == K_CMD;
}
static int64_t g_toccato_t;              // l'ultimo tocco o tasto (chi guarda lo schermo lo usa)
static void tocco(int64_t now) {
    int x, y;
    const int down = nv_touch(&x, &y);
    if (down) g_toccato_t = now;
    if (down && !g_prev) {                              // il dito arriva
        layout();
        if (g_kbd) { g_kbd = 0; g_dirty = D_ALL; }
        g_down_ctl = ctl_at(x, y);
        if (g_down_ctl >= 0) {
            const Ctl *c = &g_ctl[g_down_ctl];
            if (c->kind == K_PAD) {
                g_pad_drag = 1; g_pad_on = 1;
                pad_metti(x, y);
                pad_manda(now, 0);
            } else if (c->kind == K_CMD && g_rem[c->idx].tipo == CM_MANOPOLA) {   // la manopola gira trascinando su e giu'
                g_knob = c->idx; g_knob_v0 = g_rem[c->idx].valore; g_knob_y0 = y;
            } else if (c->kind == K_CMD) {
                attiva(g_down_ctl, now);
            } else if (c->kind == K_FADER) {            // il fader si trascina (relativo: non salta sotto il dito)
                g_fader = c->idx; g_fader_v0 = vol_di(c->idx); g_fader_y0 = y;
            } else if (subito(c->kind)) {
                attiva(g_down_ctl, now);
                g_rep_t = now + 450000;
            }
        }
    } else if (down && g_prev) {                        // il dito si muove o resta
        if (g_pad_drag) { pad_metti(x, y); pad_manda(now, 0); }
        else if (g_fader >= 0) volume(g_fader, g_fader_v0 + (g_fader_y0 - y) * VOL_MAX / (FZ_H - 28), now, 0);
        else if (g_knob >= 0) regola(g_knob, g_knob_v0 + (g_knob_y0 - y) * g_rem[g_knob].massimo / 200, now, 0);   // 200 px = tutta la corsa
        else if (g_down_ctl >= 0 && g_down_ctl < g_nc && now >= g_rep_t) {
            const int k = g_ctl[g_down_ctl].kind;
            if ((k == K_BPM_DN || k == K_BPM_UP) && ctl_at(x, y) == g_down_ctl) { attiva(g_down_ctl, now); g_rep_t = now + 250000; }
        }
    } else if (!down && g_prev) {                       // il dito se ne va
        if (g_pad_drag) {
            g_pad_drag = 0;
            if (g_pad_hold) pad_manda(now, 1);          // resta acceso: l'ultimo valore, in piu' copie
            else pad_spegni(now);
        } else if (g_fader >= 0) {
            volume(g_fader, vol_di(g_fader), now, 1);   // il valore finale, in piu' copie
            g_fader = -1;
        } else if (g_knob >= 0) {
            if (g_knob < g_nrem) regola(g_knob, g_rem[g_knob].valore, now, 1);
            g_knob = -1;
        } else if (g_down_ctl >= 0) {
            layout();
            if (ctl_at(x, y) == g_down_ctl && g_down_ctl < g_nc && !subito(g_ctl[g_down_ctl].kind)) attiva(g_down_ctl, now);
        }
        g_down_ctl = -1;
    }
    g_prev = down;
}

// ---- tastiera -----------------------------------------------------------------------------------------------------------
static void focus_set(int i) { g_focus = i; g_dirty = D_ALL; }
static void sposta(int dx, int dy) {
    if (!g_nc) return;
    if (g_focus < 0 || g_focus >= g_nc) { focus_set(0); return; }
    const Ctl *f = &g_ctl[g_focus];
    const int fx = f->x + f->w / 2, fy = f->y + f->h / 2;
    int best = -1, bs = 0x7fffffff;
    for (int i = 0; i < g_nc; i++) {
        if (i == g_focus) continue;
        const Ctl *c = &g_ctl[i];
        const int ex = c->x + c->w / 2 - fx, ey = c->y + c->h / 2 - fy;
        const int along = dx ? ex * dx : ey * dy, across = dx ? (ey < 0 ? -ey : ey) : (ex < 0 ? -ex : ex);
        if (along <= 8) continue;
        const int score = along + across * 3;
        if (score < bs) { bs = score; best = i; }
    }
    if (best >= 0) focus_set(best);
}
static int g_quit;
static int64_t g_esc_t;
static void tasto(int u, int mods, int64_t now) {
    layout();
    const int shift = mods & 0x22;
    if (!g_kbd) { g_kbd = 1; g_dirty = D_ALL; }
    const Ctl *f = g_focus >= 0 && g_focus < g_nc ? &g_ctl[g_focus] : 0;
    // sul pad acceso le frecce muovono il punto, su un fader su e giu' il volume (Tab porta fuori)
    if (f && f->kind == K_PAD && g_pad_on && u >= 0x4F && u <= 0x52) {
        if (u == 0x4F) g_pad_x += 16;
        if (u == 0x50) g_pad_x -= 16;
        if (u == 0x52) g_pad_y += 16;
        if (u == 0x51) g_pad_y -= 16;
        g_pad_x = g_pad_x < -127 ? -127 : g_pad_x > 127 ? 127 : g_pad_x;
        g_pad_y = g_pad_y < 0 ? 0 : g_pad_y > 255 ? 255 : g_pad_y;
        pad_manda(now, 1);
        g_dirty |= D_BODY;
        return;
    }
    if (f && f->kind == K_CMD && g_rem[f->idx].tipo == CM_MANOPOLA && (u == 0x52 || u == 0x51)) {
        const Remoto *r = &g_rem[f->idx];
        regola(f->idx, r->valore + (u == 0x52 ? 1 : -1) * ((r->massimo + 19) / 20), now, 1);
        return;
    }
    if (f && f->kind == K_FADER && (u == 0x52 || u == 0x51)) { volume(f->idx, vol_di(f->idx) + (u == 0x52 ? 2 : -2), now, 1); return; }
    switch (u) {
    case 0x29:                                          // Esc: indietro (alla Session, poi fuori)
        g_esc_t = now;
        if (g_view != V_SESSION) vista(V_SESSION); else g_quit = 1;
        break;
    case 0x2B:                                          // Tab / Maiusc+Tab
        if (g_nc) focus_set(g_focus < 0 ? (shift ? g_nc - 1 : 0) : (g_focus + (shift ? g_nc - 1 : 1)) % g_nc);
        break;
    case 0x4F: sposta(1, 0); break;
    case 0x50: sposta(-1, 0); break;
    case 0x51: sposta(0, 1); break;
    case 0x52: sposta(0, -1); break;
    case 0x28: case 0x58:                               // Invio
        if (g_focus < 0) focus_set(0); else attiva(g_focus, now);
        break;
    case 0x2C:                                          // Spazio: il controllo scelto, se no suona/ferma
        if (g_focus >= 0) attiva(g_focus, now);
        else suona_ferma(!(g_st.valido && g_st.suona));
        break;
    case 0x2E: case 0x57: tempo(1); break;              // + (anche = e tastierino)
    case 0x2D: case 0x56: tempo(0); break;              // -
    case 0x16: vista(V_SESSION); break;                 // S
    case 0x10: vista(V_MIXER); break;                   // M
    case 0x07: vista(V_DEVICE); break;                  // D
    case 0x0A: vista(V_MAGIA); break;                   // G
    case 0x06: vista(V_CREA); break;                    // C
    case 0x15: case 0x05: vista(V_RETE); break;         // R, B
    case 0x4B: if (g_scene_page > 0) { g_scene_page--; g_dirty |= D_BODY; } break;              // PgSu
    case 0x4E: if (g_scene_page < SC_PAGES - 1) { g_scene_page++; g_dirty |= D_BODY; } break;   // PgGiu
    default:
        if (u >= 0x1E && u <= 0x27) muta(u == 0x27 ? 9 : u - 0x1E, now);   // 1..9, 0: muto delle tracce 1..10
        break;
    }
}

static uint8_t g_kb[8], g_kprev[8];
static int g_nprev, g_rep_key;
static int64_t g_rep_key_t;
static void tastiera(int64_t now) {
    const int nk = nv_kbd_state(g_kb, sizeof g_kb);
    if (nk < 0) return;
    if (nk > 0) g_toccato_t = now;
    for (int i = 1; i <= nk && i < 7; i++) {
        int era = 0;
        for (int j = 1; j <= g_nprev && j < 7; j++) if (g_kprev[j] == g_kb[i]) era = 1;
        if (!era && g_kb[i] > 3) {
            tasto(g_kb[i], g_kb[0], now);
            if (g_kb[i] >= 0x4F && g_kb[i] <= 0x52) { g_rep_key = g_kb[i]; g_rep_key_t = now + 380000; }
        }
    }
    int tenuto = 0;
    for (int i = 1; i <= nk && i < 7; i++) if (g_kb[i] == g_rep_key) tenuto = 1;
    if (!tenuto) g_rep_key = 0;
    else if (now >= g_rep_key_t) { tasto(g_rep_key, g_kb[0], now); g_rep_key_t = now + 110000; }
    for (int i = 0; i < 8; i++) g_kprev[i] = g_kb[i];
    g_nprev = nk;
}

// ---- il tempo che passa -----------------------------------------------------------------------------------------------------
static int g_vivo_prima = -1, g_sincro_prima = -1, g_nodi_prima = -1, g_msg_vivo;
static int64_t g_rete_t, g_log_t;
// una riga ogni 2 s nel registro dell'OS (e delle prove sul PC): cosa vede l'app
static void log_stato(int64_t now) {
    char m[220];
    const int64_t rete_ms = rete_ora(&R, now) / 1000;
    nv_snprintf(m, sizeof m, "stato: regia %x vivo %d suona %d scena %d riga %d bpm %d muti %x vol %d/%d clip %d | orologio %d capo %x fonte %x giro %d us salti %d disp %d us | rete %d ms",
                g_regia, regia_viva(now), g_st.suona, g_st.ord, g_st.riga, g_st.bpm, g_st.muti, g_st.vol[0], g_st.vol_gen,
                g_st.clip[1], g_net_ok && rete_sincronizzato(&R), R.id_capo, rete_fonte_ora(&R), (int)R.giro_min, (int)R.salti, (int)R.dispersione, (int)rete_ms);
    nv_log(NV_LOG_INFO, m);
    nv_snprintf(m, sizeof m, "misure: disegni %u ultimo %d ms max %d ms | rete: pacchetti %u buco max %d ms invii falliti %u socket ricreato %u | stati %u",
                g_draws, (int)(g_draw_ult / 1000), (int)(g_draw_max / 1000), g_pacchetti, (int)(g_buco_max / 1000),
                g_invii_falliti, g_socket_ricreato, g_stati_ricevuti);
    nv_log(NV_LOG_INFO, m);
    g_draw_max = 0; g_buco_max = 0;
}
#ifdef ARC_MOTORE
// il nodo che suona nel registro: ogni 2 s e SUBITO quando cambiano le tracce, la regia o lo stato della Band (la regia che
// lo da' per perso dopo 6 s di silenzio del Wi-Fi e se ne riprende le tracce, la partenza di rientro quando torna)
static void motore_registro(int sempre) {
    if (g_motore <= 0) return;
    AmInfo a; am_info(&a);
    g_motore_tracce = a.tracce && a.brano_ok;
    static uint32_t tracce_prima = 0xFFFFFFFFu, regia_prima = 0xFFFFFFFFu;
    static char stato_prima[64];
    const int cambia = a.tracce != tracce_prima || a.regia != regia_prima || !s_eq(a.stato, stato_prima);
    if (!sempre && !cambia) return;
    tracce_prima = a.tracce; regia_prima = a.regia; s_cpy(stato_prima, a.stato, sizeof stato_prima);
    char m[320];
    // due righe: il registro di sistema tronca a ~240 caratteri, e i contatori degli 'AU' stavano in fondo
    nv_snprintf(m, sizeof m, "motore%s: tracce %x brano %d campioni %d diretto %d sincro %d regia %x ponte %x master %x | carico %d%% giro %d%% costo %d max %d us errore %d us",
                cambia ? " CAMBIA" : "", a.tracce, a.brano_ok, a.campioni, a.au_diretto, a.sincro, a.regia, a.ponte, a.master, a.carico, a.carico_giro, a.costo,
                (int)a.max_blocco_us, (int)a.errore_us);
    nv_log(NV_LOG_INFO, m);
    nv_snprintf(m, sizeof m, "motore flusso: blocchi %u ritardo %u saltati %u | AU %u rimandati %u persi %u (ponte0 %u send<0 %u pausa %u AM %u) ctrl %u/%u/%u | scala %u.%02u vuoto %u%% cpu %u%% pieno %u",
                a.blocchi, a.in_ritardo, a.saltati, a.au_mandati, a.au_rimandati, a.au_buttati, a.no_ponte, a.no_send, a.no_pausa, a.grappoli, s_ctrl_falliti, s_ctrl_ripresi, s_ctrl_persi, a.scala_costo / 256,
                (a.scala_costo % 256) * 100 / 256, a.vuoto, a.carico_cpu, a.pieno);
    nv_log(NV_LOG_INFO, m);
    nv_snprintf(m, sizeof m, "motore stato: %s | libreria %u provato %08x | a tempo %u, fuori tempo %u", a.stato,
                a.brani_locali, (unsigned)a.provato_locale, a.a_tempo, a.no_tempo);
    nv_log(NV_LOG_INFO, m);
    {   // la stessa apertura che fa la Band (diagnosi della libreria dei brani), una volta per impronta provata
        static uint32_t vista = 0;
        if (a.provato_locale && a.provato_locale != vista) {
            vista = a.provato_locale;
            char p[64]; nv_snprintf(p, sizeof p, "/brani/%08x.ars", (unsigned)a.provato_locale);
            const long n = am_prova_file(p);
            nv_snprintf(m, sizeof m, "motore libreria: %s %s (%ld byte)", p, n >= 0 ? "aperto" : "NON si apre", n);
            nv_log(NV_LOG_INFO, m);
        }
    }
}
#endif
static int64_t g_avvio, g_ridisegno_t;
static void band_passo(int64_t now) {
    if (now >= g_log_t) {
        g_log_t = now + 2000000; log_stato(now);
#ifdef ARC_MOTORE
        motore_registro(1);
        // la scala del costo nel file dati "scala" (ogni 30 s se e' cambiata), riletta all'avvio del motore
        if (g_motore > 0) {
            static uint32_t salvata = 0; static int64_t salvata_t = 0;
            const uint32_t sc = am_scala_costo();
            if (sc != salvata && now - salvata_t >= 30000000) { nv_save("scala", &sc, sizeof sc); salvata = sc; salvata_t = now; }
        }
        // tracce chieste da fuori (file dati "chiedi": 4 byte, la maschera; si azzera dopo l'invio), per le prove
        if (g_motore > 0) {
            uint32_t ch = 0;
            if (nv_load("chiedi", &ch, sizeof ch) == (int)sizeof ch && ch) {
                am_chiedi_tracce(ch);
                const uint32_t zero = 0; nv_save("chiedi", &zero, sizeof zero);
                char m[64]; nv_snprintf(m, sizeof m, "motore: chieste alla regia le tracce %x", (unsigned)ch);
                nv_log(NV_LOG_INFO, m);
            }
        }
#endif
    }
#ifdef ARC_MOTORE
    else motore_registro(0);
#endif
    // l'ora si chiede al ponte (CAP_PONTE) se c'e': un solo passaggio di Wi-Fi invece del giro fino al capo
    if (g_net_ok) {
        uint32_t ponte = 0;
        for (int i = 0; i < RT_NODI; i++) if (R.nd[i].attivo && (R.nd[i].capacita & RT_CAP_PONTE) && (!ponte || R.nd[i].id < ponte)) ponte = R.nd[i].id;
        rete_chiedi_ora_a(&R, ponte);
    }
    // col buffer persistente il sistema mostra solo le zone ridisegnate: i primi fotogrammi (mentre la finestra del
    // gioco si apre) possono andare persi e lasciare il fondo grigio. Si ridisegna tutto nel primo secondo e mezzo e poi
    // ogni 5 s (un disegno completo costa ~15 ms sul P4)
    if (!g_avvio) g_avvio = now;
    if (now >= g_ridisegno_t) { g_dirty = D_ALL; g_ridisegno_t = now + (now - g_avvio < 1500000 ? 250000 : 5000000); }
    if (g_mute_flip && now >= g_mute_until) { g_mute_flip = 0; g_dirty |= D_BODY; }
    if (g_scene_want >= 0 && now >= g_scene_until) { g_scene_want = -1; g_dirty |= D_BODY; }
    for (int t = 0; t <= TRACCE_MAX; t++) {
        if (t < TRACCE_MAX && g_clip_want[t] > -3 && now >= g_clip_until[t]) { g_clip_want[t] = -3; g_dirty |= D_BODY; }
        if (g_vloc[t] >= 0 && now >= g_vloc_until[t] && g_fader != t) { g_vloc[t] = -1; g_dirty |= D_BODY; }
    }
    const int vivo = regia_viva(now);
    if (vivo != g_vivo_prima) { g_vivo_prima = vivo; g_dirty = D_ALL; }
    const int sincro = g_net_ok && rete_sincronizzato(&R);
    const int nodi = g_net_ok ? rete_nodi(&R) : -1;
    if (sincro != g_sincro_prima && g_sincro_prima >= 0) log_stato(now);   // agganciato o perso: subito nel registro
    if (sincro != g_sincro_prima || nodi != g_nodi_prima) {
        g_sincro_prima = sincro; g_nodi_prima = nodi;
        g_dirty |= D_TOP | D_TABS | (g_view == V_RETE ? D_BODY : 0);
    }
    const int msg_vivo = g_msg[0] && now < g_msg_until;
    if (msg_vivo != g_msg_vivo) { g_msg_vivo = msg_vivo; g_dirty |= D_BODY; }
    // schede che entrano ed escono: un avviso (non nei primi 4 s, mentre la band si presenta tutta insieme)
    static uint32_t visti[RT_NODI];
    static char visti_nome[RT_NODI][16];
    static int nvisti;
    static int64_t calmo;
    if (!calmo) calmo = now + 4000000;
    uint32_t ora_id[RT_NODI]; int no = 0;
    for (int i = 0; i < RT_NODI; i++) if (g_net_ok && R.nd[i].attivo && R.nd[i].nome[0]) ora_id[no++] = R.nd[i].id;
    if (now >= calmo) {
        char m[64];
        for (int i = 0; i < no; i++) {
            int c = 0; for (int j = 0; j < nvisti; j++) if (visti[j] == ora_id[i]) c = 1;
            if (!c) { nv_snprintf(m, sizeof m, T(S_M_ENTRA), nome_di(ora_id[i])); messaggio(m); }
        }
        for (int j = 0; j < nvisti; j++) {
            int c = 0; for (int i = 0; i < no; i++) if (visti[j] == ora_id[i]) c = 1;
            if (!c) { nv_snprintf(m, sizeof m, T(S_M_ESCE), visti_nome[j]); messaggio(m); }
        }
    }
    for (int i = 0; i < no; i++) { visti[i] = ora_id[i]; s_cpy(visti_nome[i], nome_di(ora_id[i]), sizeof visti_nome[i]); }
    nvisti = no;
    // il battito della battuta, dalla linea del tempo condivisa (le battute partono a multipli di 4 battiti)
    int beat = -1, flash = 0;
    const int suona = vivo ? g_st.suona : R.tr.suona;
    if (sincro && suona && R.linea.milli_bpm >= 1000) {
        const int64_t mb = rete_micro_battito(&R, now);
        int64_t q = mb / RT_MICRO, fr = mb % RT_MICRO;
        if (fr < 0) { fr += RT_MICRO; q--; }
        beat = (int)(((q % 4) + 4) % 4);
        const int64_t beat_us = 60000000000LL / R.linea.milli_bpm;
        flash = fr * beat_us / RT_MICRO < 120000;
    }
    if (beat != g_beat || flash != g_flash) { g_beat = beat; g_flash = flash; g_dirty |= D_TOP; }
    if (g_view == V_RETE && now >= g_rete_t) { g_rete_t = now + 500000; g_dirty |= D_BODY; }
    if (g_pad_on && g_pad_drag) pad_manda(now, 0);       // l'ultimo spostamento, se era stato trattenuto
    if (g_fader >= 0) volume(g_fader, vol_di(g_fader), now, 0);
}

#ifdef NV_SIM
// solo per le prove sul PC (test/host.c): il centro di un controllo per nome, cosi' il copione non dipende dalle
// coordinate. "play" "stop" "bpm-" "bpm+" "schede" "vista:N" (0 session 1 mixer 2 device 3 magia 4 crea 5 rete) "clip:T:S" "stop:T"
// "stoptutto" "attiva:T" "scena:S" "fader:T" ("fader:M" il generale; il punto e' sul cursore) "su" "giu" "tieni" "pad"
// "orologio:NOME|auto" "uscita:NOME|nessuna" "modo:0|1" "cmd:SCHEDA:COMANDO" "genere:N" "umore:N" "energia:N" "crea"
// "variante"; tracce e scene contate da 1
int arcband_trova(const char *chi, int *x, int *y) {
    layout();
    for (int i = 0; i < g_nc; i++) {
        const Ctl *c = &g_ctl[i];
        char nome[48];
        const char *nodo = (c->kind == K_CLOCK || c->kind == K_OUT) && c->idx ? R.nd[c->idx - 1].nome : 0;
        switch (c->kind) {
        case K_PLAY: s_cpy(nome, "play", sizeof nome); break;
        case K_STOP: s_cpy(nome, "stop", sizeof nome); break;
        case K_BPM_DN: s_cpy(nome, "bpm-", sizeof nome); break;
        case K_BPM_UP: s_cpy(nome, "bpm+", sizeof nome); break;
        case K_BOARDS: s_cpy(nome, "schede", sizeof nome); break;
        case K_TAB: nv_snprintf(nome, sizeof nome, "vista:%d", c->idx); break;
        case K_CLIP: nv_snprintf(nome, sizeof nome, "clip:%d:%d", c->idx + 1, g_scene_page * ROWS + c->sub + 1); break;
        case K_STOPTR: nv_snprintf(nome, sizeof nome, "stop:%d", c->idx + 1); break;
        case K_STOPALL: s_cpy(nome, "stoptutto", sizeof nome); break;
        case K_ACT: nv_snprintf(nome, sizeof nome, "attiva:%d", c->idx + 1); break;
        case K_SCENE: nv_snprintf(nome, sizeof nome, "scena:%d", g_scene_page * ROWS + c->idx + 1); break;
        case K_PG_PREV: s_cpy(nome, "su", sizeof nome); break;
        case K_PG_NEXT: s_cpy(nome, "giu", sizeof nome); break;
        case K_FADER:
            if (c->idx == TRACCE_MAX) s_cpy(nome, "fader:M", sizeof nome);
            else nv_snprintf(nome, sizeof nome, "fader:%d", c->idx + 1);
            break;
        case K_HOLD: s_cpy(nome, "tieni", sizeof nome); break;
        case K_PAD: s_cpy(nome, "pad", sizeof nome); break;
        case K_CLOCK: nv_snprintf(nome, sizeof nome, "orologio:%s", nodo ? nodo : "auto"); break;
        case K_OUT: nv_snprintf(nome, sizeof nome, "uscita:%s", nodo ? nodo : "nessuna"); break;
        case K_MODE: nv_snprintf(nome, sizeof nome, "modo:%d", c->idx); break;
        case K_CMD: nv_snprintf(nome, sizeof nome, "cmd:%s:%s", nome_di(g_rem[c->idx].nodo), g_rem[c->idx].nome); break;
        case K_GENRE: nv_snprintf(nome, sizeof nome, "genere:%d", c->idx); break;
        case K_MOOD: nv_snprintf(nome, sizeof nome, "umore:%d", c->idx); break;
        case K_ENERGY: nv_snprintf(nome, sizeof nome, "energia:%d", c->idx); break;
        case K_CREA: s_cpy(nome, "crea", sizeof nome); break;
        case K_VARIANT: s_cpy(nome, "variante", sizeof nome); break;
        default: nome[0] = 0; break;
        }
        if (s_eq(nome, chi)) {
            *x = c->x + c->w / 2; *y = c->y + c->h / 2;
            if (c->kind == K_FADER) *y = fader_y(vol_di(c->idx));   // sul cursore
            if (c->kind == K_CMD) *y = c->y + 58;                    // sulla manopola
            return 1;
        }
    }
    return 0;
}
#endif

NV_EXPORT("run")
void run(void) {
    W = nv_gfx_width();
    H = nv_gfx_height();
    char lang[8] = "";
    nv_lang(lang, sizeof lang);
    g_lang = s_eq(lang, "it") ? 0 : 1;
#ifndef OROLOGIO_US
    g_ms_last = (uint32_t)nv_millis();
    g_ms_base = g_ms_last;
#endif
    for (int t = 0; t <= TRACCE_MAX; t++) g_vloc[t] = -1;
    for (int t = 0; t < TRACCE_MAX; t++) { g_clip_want[t] = -3; g_st.clip[t] = -1; g_st.vol[t] = VOL_MAX; }
    g_st.vol_gen = VOL_MAX;
    for (int i = 0; i < ORDINE_MAX; i++) g_ordpat[i] = -1;
    // un id fisso per questo P4 (sceglie il capo e scarta i propri pacchetti): a caso la prima volta, poi salvato
    if (nv_load("id", &g_id, sizeof g_id) != (int)sizeof g_id || !g_id) {
        g_id = (uint32_t)nv_rand() ^ ((uint32_t)nv_millis() * 2654435761u);
        if (!g_id) g_id = 0x50345034u;
        nv_save("id", &g_id, sizeof g_id);
    }
    if (nv_load("gruppo", &g_gruppo, sizeof g_gruppo) != (int)sizeof g_gruppo || g_gruppo < 0 || g_gruppo > 255) g_gruppo = 0;
    { uint8_t c[3]; if (nv_load("crea", c, 3) == 3) { g_cr_genere = c[0] & 7; g_cr_umore = c[1] == 255 || c[1] < 3 ? c[1] : 255; g_cr_energia = c[2] & 3; } }
    if (nv_load("vista", &g_view, sizeof g_view) != (int)sizeof g_view || g_view < 0 || g_view >= V_N) g_view = V_SESSION;
    nv_gfx_persist(1);
    rete_avvia(&R, g_id, NOME_NODO, RT_CAP_COMANDA | RT_CAP_SCHERMO, (uint8_t)g_gruppo, net_invia, 0, ora_us());
    int64_t prossimo_input = 0, ultimo_present = 0, prossimo_disegno = 0;
    g_toccato_t = ora_us();
    for (;;) {
        const int64_t now = ora_us();
        net_apri(now);
        net_ricevi();
        if (g_net_ok) rete_passo(&R, now);
        copie_passo(now);
        tardive_passo(now);
        net_ricevi();
#ifdef ARC_MOTORE
        if (g_motore > 0 && g_net_ok && s_ctrl_n) am_ritenta();   // prima i messaggi della band rimasti indietro
        if (g_motore > 0 && g_net_ok) am_passo(ora_us());   // sessione, band e i blocchi di suono maturati
#endif
        if (now >= prossimo_input) {
            prossimo_input = now + 8000;
            if (nv_gfx_back() && now - g_esc_t > 400000) {
                if (g_view != V_SESSION) vista(V_SESSION); else break;
            }
            tastiera(now);
            if (g_quit) break;
            tocco(now);
            band_passo(now);
        }
        // mentre una domanda all'orologio aspetta risposta si legge la rete senza fermarsi a disegnare (il present
        // puo' bloccare 16 ms e la risposta arriverebbe in ritardo: giro piu' lungo, ora meno precisa)
        const int attesa = R.ultima_domanda && now - R.ultima_domanda < 60000;
        if (!attesa && g_dirty && now >= prossimo_disegno) {
            draw(now);
#ifdef ARC_MOTORE
            if (g_motore > 0 && g_net_ok) am_passo(ora_us());   // un disegno completo costa fino a ~70 ms: il suono non aspetta
#endif
            if (!nv_gfx_present()) break;
            ultimo_present = prossimo_disegno = ora_us();
            prossimo_disegno += 16000;
#ifdef ARC_MOTORE
            // mentre il P4 suona tracce per la band il suono viene prima: un disegno della vista costa fino a ~65 ms e la
            // regia che suona ne chiede ~10 al secondo (provato sulla scheda: insieme al motore si superava il 100% di un
            // core e i pacchetti arrivavano tardi al master). Il tocco si legge lo stesso a ogni giro:
            //   - nessuno tocca da 20 s (nessuno guarda): 1 disegno al secondo;
            //   - il P4 suona tracce: 2 al secondo (subito dopo un tocco 5, perche' si veda cio' che si fa);
            //   - la band suona e il motore e' acceso: 10 al secondo.
            if (g_motore > 0) {
                const int64_t fermo = now - g_toccato_t;
                if (fermo > 20000000) prossimo_disegno += 984000;
                else if (g_motore_tracce) prossimo_disegno += fermo < 1500000 ? 184000 : 484000;
                else if (g_st.suona) prossimo_disegno += 84000;
            }
#endif
        } else if (!attesa && now - ultimo_present > 100000) {
            if (!nv_gfx_present()) break;               // niente da disegnare: tiene vivo il ciclo dell'OS
            ultimo_present = ora_us();
        } else {
#ifdef ARC_MOTORE
            const int64_t ta = ora_us();
            nv_sleep_ms(1);
            g_attesa_us += ora_us() - ta;
#else
            nv_sleep_ms(1);
#endif
        }
#ifdef ARC_MOTORE
        // il carico VERO del core per la regia: la frazione di tempo in cui il giro non dorme (motore, disegni, rete; e
        // gli altri compiti dell'OS che ci tolgono il core, che cosi' si contano anche loro: stima prudente)
        { const int64_t t = ora_us();
          if (!g_giro_t0) g_giro_t0 = t;
          else if (t - g_giro_t0 >= 1000000) {
              const int pct = 100 - (int)(g_attesa_us * 100 / (t - g_giro_t0));
              if (g_motore > 0) am_carico_giro(pct);
              g_attesa_us = 0; g_giro_t0 = t;
          } }
#endif
    }
    nv_save("vista", &g_view, sizeof g_view);
    if (g_pad_on) { g_pad_on = 0; pad_manda(ora_us(), 1); }
#ifdef ARC_MOTORE
    if (g_motore > 0 && g_net_ok) am_lascia(ora_us());
#endif
    if (g_net_ok) { rete_lascia(&R); nv_net_close(); }
}
