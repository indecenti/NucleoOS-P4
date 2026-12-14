// main.c - ARCADIA Band 1.0: il P4 come grande superficie di controllo della band di ARCADIA 32 (ABI 15, "net").
//
// La band: piu' schede ESP32 suonano lo stesso brano dello Studio (la regia, sulla LilyGO VGA32) e parlano la sessione
// arc_rete (rete.h). Il P4 entra come nodo che comanda e mostra (CAP_COMANDA | CAP_SCHERMO, nome "P4"), si aggancia
// all'orologio di rete come gli altri, legge lo stato dello Studio (EV_STATO, 4 volte al secondo: trasporto, posizione,
// BPM, CPU, livelli e muti delle tracce) e manda i telecomandi (EV_TELECOMANDO: suona/ferma, tempo, muto, scena, pad) e la
// nomina (chi da' l'ora, chi e' l'uscita audio, come si suona). Il P4 non ha ESP-NOW: parla UDP sulla porta 8770 della
// rete di casa, e un ponte ESP-NOW <-> UDP porta i pacchetti alle schede.
//
// Disegno: un solo buffer persistente (nv_gfx_persist) diviso in regioni; si ridisegna solo la regione cambiata.
// Scritte: atlanti Montserrat Bold (art/gen_assets.py). Tocco diretto sul contenuto: la striscia della traccia la
// muta, la cella della scena la lancia, il dito sul pad e' la magia. Tastiera: frecce, Tab, Invio, Esc, Spazio, + -.
#include "nucleo_sdk.h"
#include "band_assets.h"
#include "rete.h"

// ---- la band (firmware/lib/arc_band/band.h di ARCADIA 32) ------------------------------------------------------
#define EV_UTENTE 64
enum { EV_PARTENZA = EV_UTENTE + 1, EV_COMANDO, EV_CELLE, EV_PARTI, EV_IMPRONTA, EV_RICHIESTA, EV_CARICO,
       EV_TELECOMANDO, EV_STATO, EV_TASTO };
enum { TC_SUONA_FERMA = 1, TC_BPM_PIU, TC_BPM_MENO, TC_TRACCE, TC_MUTA, TC_SCENA, TC_PAD };
#define TRACCE_MAX 16
#define REGIA_MUTA_US 3000000LL         // regia zitta da tanto: lo stato e' vecchio
#define NOME_NODO "P4"

// ---- colori: grigi a piu' livelli (fondo, barre, colonne, pulsanti, campi incassati), arancio per la selezione --------
#define RGB(r, g, b) ((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3))
#define C_BG     RGB(30, 30, 30)        // fondo
#define C_BAR    RGB(44, 44, 44)        // barra del trasporto, titoli
#define C_PANEL  RGB(56, 56, 56)        // colonne delle tracce, righe delle scene
#define C_RAISED RGB(76, 76, 76)        // pulsanti, riga scelta
#define C_INSET  RGB(20, 20, 20)        // campi incassati: tempo, posizione, meter, pad
#define C_LINE   RGB(90, 90, 90)
#define C_GRID   RGB(40, 40, 40)
#define C_METER_OFF RGB(36, 36, 36)
#define C_INK    RGB(224, 224, 224)
#define C_DIM    RGB(156, 156, 156)
#define C_FAINT  RGB(104, 104, 104)
#define C_OR     RGB(255, 148, 52)      // selezione, accento
#define C_OR_HI  RGB(255, 200, 150)
#define C_OR_LO  RGB(120, 72, 32)
#define C_AMBER  RGB(255, 186, 56)      // attivatore della traccia acceso
#define C_GREEN  RGB(112, 222, 96)      // suona, agganciato
#define C_YEL    RGB(234, 216, 72)
#define C_RED    RGB(238, 78, 62)
#define C_DARK   RGB(20, 20, 20)
// i colori delle tracce (intestazioni delle colonne)
static const int k_tinta[16] = {
    RGB(255, 148, 52), RGB(255, 198, 70), RGB(226, 222, 92), RGB(166, 216, 84), RGB(92, 198, 112), RGB(82, 206, 172),
    RGB(84, 190, 226), RGB(98, 148, 236), RGB(136, 126, 232), RGB(180, 118, 226), RGB(224, 110, 192), RGB(238, 106, 126),
    RGB(226, 90, 74), RGB(198, 142, 94), RGB(212, 188, 142), RGB(142, 162, 182),
};

// ---- testi (en, it, es, fr, de) -----------------------------------------------------------------------------------
enum {
    S_WAIT, S_SILENT, S_NONET, S_TRACKS, S_SCENES, S_MAGIC, S_FILTER, S_ECHO, S_HOLD, S_SCENE, S_ROW, S_PAT,
    S_BOARDS, S_BOARD1, S_ALONE, S_OFFLINE, S_CLOSE, S_INSESSION, S_CLOCK, S_OUTPUT, S_MODE, S_AUTO, S_NONE,
    S_MODE_ALL, S_MODE_ONE, S_GROUP, S_THIS, S_T_CLOCK, S_T_OUT, S_LOCKED, S_UNLOCKED, S_CAP_PLAY, S_CAP_CTRL,
    S_CAP_SCREEN, S_CAP_LEAD, S_NEED_OUT, S_SENT, S_NO_REGIA, S_MUTE, S_SCENE_N, S_N
};
static const char *const k_str[5][S_N] = {
    { "Waiting for the Studio", "The Studio went quiet", "No network: is Wi-Fi on?", "TRACKS", "SCENES", "MAGIC",
      "FILTER", "ECHO", "HOLD", "SCENE", "ROW", "PAT", "%d boards", "1 board", "alone", "offline", "Close",
      "Boards in the session", "Clock", "Audio output", "How the band plays", "Automatic", "None",
      "Every board plays its own tracks", "One output plays everything", "Group", "this P4", "clock", "output",
      "Clock locked · round trip %d ms", "Clock: waiting for the leader", "plays", "controls", "screen",
      "can lead", "Pick the output first", "Sent to the band", "No Studio in the band yet", "MUTE", "Scene %d" },
    { "In attesa della regia", "La regia tace", "Rete assente: il Wi-Fi è acceso?", "TRACCE", "SCENE", "MAGIA",
      "FILTRO", "ECO", "TIENI", "SCENA", "RIGA", "PAT", "%d schede", "1 scheda", "da solo", "offline", "Chiudi",
      "Schede in sessione", "Orologio", "Uscita audio", "Come suona la band", "Automatico", "Nessuna",
      "Ogni scheda suona le sue tracce", "Una sola uscita suona tutto", "Gruppo", "questo P4", "orologio", "uscita",
      "Orologio agganciato · giro %d ms", "Orologio: aspetto il capo", "suona", "comanda", "schermo",
      "può guidare", "Scegli prima l'uscita", "Mandato alla band", "Nessuna regia nella band", "MUTO", "Scena %d" },
    { "Esperando al Studio", "El Studio no responde", "Sin red: ¿" "está el Wi-Fi activo?", "PISTAS",
      "ESCENAS", "MAGIA", "FILTRO", "ECO", "FIJAR", "ESCENA", "FILA", "PAT", "%d placas", "1 placa", "solo",
      "sin red", "Cerrar", "Placas en la sesión", "Reloj", "Salida de audio", "Cómo toca la banda",
      "Automático", "Ninguna", "Cada placa toca sus pistas", "Una sola salida lo toca todo", "Grupo", "este P4",
      "reloj", "salida", "Reloj enganchado · ida y vuelta %d ms", "Reloj: esperando al líder", "toca",
      "controla", "pantalla", "puede guiar", "Elige primero la salida", "Enviado a la banda",
      "Aún no hay Studio en la banda", "MUTE", "Escena %d" },
    { "En attente du Studio", "Le Studio ne répond plus", "Pas de réseau : le Wi-Fi est-il actif ?",
      "PISTES", "SCÈNES", "MAGIE", "FILTRE", "É" "CHO", "TENIR", "SCÈNE", "LIGNE", "PAT",
      "%d cartes", "1 carte", "seul", "hors ligne", "Fermer", "Cartes dans la session", "Horloge", "Sortie audio",
      "Comment joue le groupe", "Automatique", "Aucune", "Chaque carte joue ses pistes", "Une seule sortie joue tout",
      "Groupe", "ce P4", "horloge", "sortie", "Horloge accroché" "e · aller-retour %d ms",
      "Horloge : en attente du meneur", "joue", "pilote", "é" "cran", "peut mener",
      "Choisissez d'abord la sortie", "Envoyé au groupe", "Pas encore de Studio dans le groupe", "MUET", "Scène %d" },
    { "Warte auf das Studio", "Das Studio schweigt", "Kein Netz: ist WLAN an?", "SPUREN", "SZENEN", "MAGIE",
      "FILTER", "ECHO", "HALTEN", "SZENE", "ZEILE", "PAT", "%d Boards", "1 Board", "allein", "offline",
      "Schließ" "en", "Boards in der Sitzung", "Uhr", "Audioausgang", "Wie die Band spielt", "Automatisch",
      "Keiner", "Jedes Board spielt seine Spuren", "Ein Ausgang spielt alles", "Gruppe", "dieses P4", "Uhr",
      "Ausgang", "Uhr eingerastet · Laufzeit %d ms", "Uhr: warte auf den Taktgeber", "spielt", "steuert",
      "Bildschirm", "kann führen", "Zuerst den Ausgang wählen", "An die Band gesendet",
      "Noch kein Studio in der Band", "STUMM", "Szene %d" },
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
        char t[96];
        nv_snprintf(t, sizeof t, "%s…", o);
        if (text_w(t, f) <= maxw || n == 0) { s_cpy(o, t, cap); return; }
    }
}
// testo dentro una scatola: allineato (0 sinistra, 1 centro, 2 destra), centrato in verticale sulle maiuscole, mai fuori
static void text_box(int x, int y, int w, int h, const char *s, int f, int tint, int fam, int al) {
    char b[96];
    fit(b, sizeof b, s, f, w);
    const int tw = text_w(b, f);
    const int tx = al == 1 ? x + (w - tw) / 2 : al == 2 ? x + w - tw : x;
    text(tx, y + (h - k_caph[f]) / 2 - k_captop[f], b, f, tint, fam);
}

// ---- disegno ----------------------------------------------------------------------------------------------------
static int W = 1024, H = 600;
static void rect(int x, int y, int w, int h, int c) { if (w > 0 && h > 0) nv_gfx_rect(x, y, w, h, c); }
static void panel(int x, int y, int w, int h, int r, int c) { nv_gfx_panel(x, y, w, h, r, c, c, 255); }
static void frame(int x, int y, int w, int h, int t, int c) {
    rect(x, y, w, t, c); rect(x, y + h - t, w, t, c); rect(x, y, t, h, c); rect(x + w - t, y, t, h, c);
}
static void fmt_int(char *o, int cap, int v) { nv_snprintf(o, cap, "%d", v); }

// ---- impaginazione (stile Session view: trasporto in alto, colonne traccia, scene a destra, il pad come device) --------
// trasporto 0..60, tracce 8..792 x 68..334, device (pad) 8..792 x 342..592, scene 800..1016 x 68..592
#define TB_H 60
#define TR_X 8
#define TR_Y 68
#define TR_W 784
#define TR_H 266
#define TR_HEAD 30
#define DEV_X 8
#define DEV_Y 342
#define DEV_W 784
#define DEV_H 250
#define DEV_TITLE 48
#define PAD_X 16
#define PAD_Y 394
#define PAD_W 768
#define PAD_H 190
#define SC_X 800
#define SC_Y 68
#define SC_W 216
#define SC_ROWS 8
#define SC_ROW_Y (SC_Y + 32)
#define SC_STEP 54
#define SC_PAGES 32
#define SC_NAV_Y (SC_ROW_Y + SC_ROWS * SC_STEP)


// ---- stato --------------------------------------------------------------------------------------------------------
static Rete R;
typedef struct {
    int valido;                         // visto almeno una volta
    uint8_t suona, ord, riga, pattern, bpm, cpu, tracce;
    uint16_t ram_kb, muti, altrove;
    uint8_t livello[TRACCE_MAX];
    int64_t quando;
} Stato;
static Stato g_st;
static uint32_t g_regia;                // id della regia (chi manda EV_STATO)
static int g_net_ok;
static int64_t g_net_retry;
static uint32_t g_id;
static int g_gruppo;
static uint32_t g_stati_ricevuti, g_telecomandi;

// tocchi in attesa di conferma dalla regia (si vede subito, poi decide lo stato)
static uint16_t g_mute_flip, g_mute_base;
static int64_t g_mute_until;
static int g_scene_want = -1;
static int64_t g_scene_until;
// pad
static int g_pad_on, g_pad_hold, g_pad_x, g_pad_y = 128;      // x -127..127, y 0..255
static int g_pad_sent = -1;
static int64_t g_pad_t;
// pagine
static int g_band;                      // pagina Band aperta
static int g_scene_page;
static int g_beat = -1, g_flash;        // battito della battuta (0..3) mostrato, lampo del battito
// ridisegno per regioni (buffer persistente)
enum { D_HEAD = 1, D_MIX = 2, D_SCENE = 4, D_PAD = 8, D_BAND = 16, D_ALL = 31 };
static int g_dirty = D_ALL;
static int g_kbd, g_focus = -1;

static int64_t g_ms_base;
static uint32_t g_ms_last;
static int64_t ora_us(void) {           // nv_millis esteso a 64 bit (non ricomincia dopo 24 giorni)
    const uint32_t m = (uint32_t)nv_millis();
    g_ms_base += (uint32_t)(m - g_ms_last);
    g_ms_last = m;
    return g_ms_base * 1000;
}

static int regia_viva(int64_t now) { return g_st.valido && g_regia && now - g_st.quando < REGIA_MUTA_US; }
static int tracce_n(void) {
    int n = g_st.valido ? g_st.tracce : 8;
    return n < 1 ? 1 : n > TRACCE_MAX ? TRACCE_MAX : n;
}
static uint16_t muti_visti(void) { return (uint16_t)(g_st.muti ^ g_mute_flip); }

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
static int net_invia(void *ctx, uint32_t ind, const uint8_t *p, int n) {
    (void)ctx;
    if (!g_net_ok) return 0;
    const int r = ind ? nv_net_send((int32_t)ind, porta_di(ind), p, n) : nv_net_bcast(RT_PORTA, p, n);
    return r > 0;
}

static void su_evento(void *ctx, const RtEvento *e) {
    (void)ctx;
    if (e->tipo != EV_STATO || e->n < 28) return;
    const int64_t now = ora_us();
    if (g_regia && e->da != g_regia && regia_viva(now)) return;   // un'altra regia: si segue la prima finche' parla
    const uint8_t *d = e->dati;
    Stato s = g_st;
    s.valido = 1;
    s.suona = d[0]; s.ord = d[1]; s.riga = d[2]; s.pattern = d[3]; s.bpm = d[4]; s.cpu = d[5]; s.tracce = d[6];
    s.ram_kb = (uint16_t)(d[7] | d[8] << 8); s.muti = (uint16_t)(d[9] | d[10] << 8); s.altrove = (uint16_t)(d[11] | d[12] << 8);
    for (int t = 0; t < 15; t++) s.livello[t] = d[13 + t];
    s.livello[15] = 0;
    s.quando = now;
    // i muti chiesti da qui: quelli che la regia ha gia' cambiato non sono piu' in attesa
    if (g_mute_flip) g_mute_flip &= (uint16_t)~(s.muti ^ g_mute_base);
    if (g_scene_want >= 0 && s.ord == g_scene_want) g_scene_want = -1;
    if (s.suona != g_st.suona || s.ord != g_st.ord || s.riga != g_st.riga || s.pattern != g_st.pattern ||
        s.bpm != g_st.bpm || !g_st.valido || g_regia != e->da) g_dirty |= D_HEAD;
    if (s.ord / SC_ROWS != g_st.ord / SC_ROWS && s.ord / SC_ROWS != g_scene_page) g_scene_page = s.ord / SC_ROWS;   // la griglia segue il brano
    if (s.ord != g_st.ord || !g_st.valido || s.tracce != g_st.tracce) g_dirty |= D_SCENE;
    g_dirty |= D_MIX;
    if (g_regia != e->da) {
        char m[96];
        nv_snprintf(m, sizeof m, "regia %x: %d tracce, %d bpm", e->da, s.tracce, s.bpm);
        nv_log(NV_LOG_INFO, m);
    }
    g_st = s;
    g_regia = e->da;
    g_stati_ricevuti++;
}

static void telecomando(int cosa, int valore, int copie) {
    if (!g_regia) { nv_toast(NV_TOAST_INFO, T(S_NO_REGIA)); return; }
    const uint8_t d[3] = { (uint8_t)cosa, (uint8_t)(valore & 0xFF), (uint8_t)((valore >> 8) & 0xFF) };
    rete_manda(&R, g_regia, EV_TELECOMANDO, -1, d, 3, copie);
    g_telecomandi++;
    if (cosa != TC_PAD || copie > 1) {                  // il pad mentre si muove fa troppe righe
        char m[64];
        nv_snprintf(m, sizeof m, "telecomando %d valore %d", cosa, valore);
        nv_log(NV_LOG_INFO, m);
    }
}

static void sessione_avvia(void) {
    rete_avvia(&R, g_id, NOME_NODO, RT_CAP_COMANDA | RT_CAP_SCHERMO, (uint8_t)g_gruppo, net_invia, 0, ora_us());
    R.su_evento = su_evento;
    g_regia = 0;
    g_st.valido = 0;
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

static void net_ricevi(void) {
    if (!g_net_ok) return;
    uint8_t b[RT_PACCHETTO + 16];
    for (int k = 0; k < 64; k++) {
        int n = nv_net_recv(b, sizeof b);
        if (n == 0) return;
        if (n < 0) { nv_net_close(); g_net_ok = 0; g_dirty = D_ALL; return; }   // si riapre fra 2 s
        if (n > (int)sizeof b) n = sizeof b;
        const uint32_t ip = (uint32_t)nv_net_from_ip();
        ricorda_porta(ip, nv_net_from_port());
        rete_ricevi(&R, b, n, ip, ora_us());            // l'ora d'arrivo, la piu' vicina possibile: conta per l'orologio
    }
}

// ---- comandi ------------------------------------------------------------------------------------------------------
static void pad_manda(int64_t now, int finale) {
    const int v = g_pad_on ? ((g_pad_x + 128) & 0xFF) | (g_pad_y << 8) : 0;
    if (!finale && v == g_pad_sent) return;
    if (!finale && now - g_pad_t < 40000) return;       // al massimo 25 al secondo mentre il dito si muove
    telecomando(TC_PAD, v, finale ? 3 : 1);
    g_pad_sent = v; g_pad_t = now;
}
static void muta(int t, int64_t now) {
    if (!g_regia || t < 0 || t >= TRACCE_MAX) { telecomando(TC_MUTA, t, 3); return; }
    if (!g_mute_flip) g_mute_base = g_st.muti;
    g_mute_flip ^= (uint16_t)(1u << t);
    g_mute_until = now + 1500000;
    telecomando(TC_MUTA, t, 3);
    g_dirty |= D_MIX;
}
static void scena(int s, int64_t now) {
    telecomando(TC_SCENA, s, 3);
    if (g_regia) { g_scene_want = s; g_scene_until = now + 2500000; }
    g_dirty |= D_SCENE;
}
static void nomina(uint32_t capo, uint32_t uscita, int modo) {
    if (!g_net_ok) return;
    rete_nomina(&R, capo, uscita, (uint8_t)modo);
    nv_toast(NV_TOAST_OK, T(S_SENT));
    g_dirty |= D_BAND;
}

// ---- controlli ---------------------------------------------------------------------------------------------------------
enum { K_PLAY, K_STOP, K_BPM_DN, K_BPM_UP, K_BAND, K_TRACK, K_SCENE, K_PG_PREV, K_PG_NEXT, K_HOLD, K_PAD,
       K_CLOSE, K_CLOCK, K_OUT, K_MODE, K_GRP_DN, K_GRP_UP };
typedef struct { short x, y, w, h; unsigned char kind, idx; } Ctl;
#define MAXC 64
static Ctl g_ctl[MAXC];
static int g_nc;
static void add(int kind, int idx, int x, int y, int w, int h) {
    if (g_nc >= MAXC) return;
    Ctl *c = &g_ctl[g_nc++];
    c->x = (short)x; c->y = (short)y; c->w = (short)w; c->h = (short)h; c->kind = (unsigned char)kind; c->idx = (unsigned char)idx;
}
static void col_rect(int t, int n, int *x, int *w) {   // la colonna della traccia t (di n)
    int cw = (TR_W - 2 * (n - 1)) / n;
    if (cw > 120) cw = 120;
    const int tot = cw * n + 2 * (n - 1);
    *x = TR_X + (TR_W - tot) / 2 + t * (cw + 2);
    *w = cw;
}

// la pagina Band: colonne
#define BAND_LX 24
#define BAND_LW 464
#define BAND_RX 520
#define BAND_RW 488
static int chip_w(const char *s) { int w = text_w(s, F_M) + 40; return w > BAND_RW ? BAND_RW : w < 96 ? 96 : w; }
static const char *nome_nodo(const RtNodo *n) { return n->nome[0] ? n->nome : "?"; }
static int g_clock_y, g_out_y, g_mode_y, g_grp_y;      // dove stanno le sezioni (le disegna draw_band)

static void layout_chips(int kind, int *y, int cap) {
    int x = BAND_RX;
    const char *auto_s = kind == K_CLOCK ? T(S_AUTO) : T(S_NONE);
    int w = chip_w(auto_s);
    add(kind, 0, x, *y, w, 52);
    x += w + 10;
    for (int i = 0; i < RT_NODI; i++) {
        const RtNodo *n = &R.nd[i];
        if (!n->attivo || !(n->capacita & cap)) continue;
        w = chip_w(nome_nodo(n));
        if (x + w > BAND_RX + BAND_RW) { x = BAND_RX; *y += 62; }
        add(kind, i + 1, x, *y, w, 52);
        x += w + 10;
    }
    *y += 62;
}

static void layout(void) {
    g_nc = 0;
    if (g_band) {
        add(K_CLOSE, 0, W - 16 - 160, 8, 160, 52);
        int y = 96;
        g_clock_y = y; y += 30;
        layout_chips(K_CLOCK, &y, RT_CAP_GUIDA);
        g_out_y = y + 4; y += 34;
        layout_chips(K_OUT, &y, RT_CAP_SUONA);
        g_mode_y = y + 4; y += 34;
        add(K_MODE, RT_MODO_TUTTE, BAND_RX, y, BAND_RW, 52); y += 60;
        add(K_MODE, RT_MODO_UNA_USCITA, BAND_RX, y, BAND_RW, 52); y += 64;
        g_grp_y = y + 52 <= H - 44 ? y : -1;           // con tante schede il gruppo (di rado cambiato) lascia il posto
        if (g_grp_y >= 0) {
            add(K_GRP_DN, 0, BAND_RX + BAND_RW - 196, y, 64, 52);
            add(K_GRP_UP, 0, BAND_RX + BAND_RW - 64, y, 64, 52);
        }
        return;
    }
    add(K_BPM_DN, 0, 8, 8, 44, 44);
    add(K_BPM_UP, 0, 192, 8, 44, 44);
    add(K_PLAY, 0, 332, 8, 60, 44);
    add(K_STOP, 0, 396, 8, 60, 44);
    add(K_BAND, 0, 872, 8, 144, 44);
    const int n = tracce_n();
    for (int t = 0; t < n; t++) { int x, w; col_rect(t, n, &x, &w); add(K_TRACK, t, x, TR_Y, w, TR_H); }
    for (int i = 0; i < SC_ROWS; i++) add(K_SCENE, i, SC_X, SC_ROW_Y + i * SC_STEP, SC_W, SC_STEP - 4);
    add(K_PG_PREV, 0, SC_X, SC_NAV_Y, SC_W / 2 - 2, 52);
    add(K_PG_NEXT, 0, SC_X + SC_W / 2 + 2, SC_NAV_Y, SC_W / 2 - 2, 52);
    add(K_HOLD, 0, DEV_X + DEV_W - 124, DEV_Y + 4, 116, 40);
    add(K_PAD, 0, PAD_X, PAD_Y, PAD_W, PAD_H);
}
static int ctl_at(int x, int y) {
    for (int i = 0; i < g_nc; i++) {
        const Ctl *c = &g_ctl[i];
        if (x >= c->x && x < c->x + c->w && y >= c->y && y < c->y + c->h) return i;
    }
    return -1;
}

// ---- disegno delle regioni -------------------------------------------------------------------------------------------
static void focus_ring(void) {
    if (!g_kbd || g_focus < 0 || g_focus >= g_nc) return;
    const Ctl *c = &g_ctl[g_focus];
    frame(c->x - 3, c->y - 3, c->w + 6, c->h + 6, 3, C_OR);
}
// pulsante del trasporto: rialzato, acceso (on) col colore dell'accento
static void bottone(int x, int y, int w, int h, int on, int acceso) {
    panel(x, y, w, h, 4, on ? acceso : C_RAISED);
}
// segmento del campo della posizione: etichetta piccola sopra, numero sotto (come i display del trasporto)
static void segmento(int x, int w, const char *label, const char *val, int vivo) {
    text_box(x + 4, 9, w - 8, 15, label, F_S, C_DIM, 0, 1);
    text_box(x + 4, 27, w - 8, 20, val, F_M, vivo ? C_INK : C_FAINT, 0, 1);
}

static void draw_head(int64_t now) {
    rect(0, 0, W, TB_H + 4, C_BG);
    rect(0, 0, W, TB_H, C_BAR);
    rect(0, TB_H, W, 1, C_LINE);
    const int vivo = regia_viva(now);
    char b[24];
    // tempo: - [campo] +
    bottone(8, 8, 44, 44, 0, 0);
    text_box(8, 8, 44, 44, "–", F_L, vivo ? C_INK : C_FAINT, 0, 1);
    panel(56, 8, 132, 44, 4, C_INSET);
    const int bpm = g_st.valido ? g_st.bpm : (int)(rete_milli_bpm(&R) / 1000);
    fmt_int(b, sizeof b, bpm);
    text_box(62, 8, 72, 44, b, F_L, vivo ? C_OR : C_FAINT, 0, 2);
    text_box(140, 8, 44, 44, "BPM", F_S, C_DIM, 0, 0);
    bottone(192, 8, 44, 44, 0, 0);
    text_box(192, 8, 44, 44, "+", F_L, vivo ? C_INK : C_FAINT, 0, 1);
    // i battiti della battuta (dall'orologio di rete)
    for (int i = 0; i < 4; i++) {
        const int on = g_beat == i;
        panel(248 + i * 20, 23, 14, 14, 3, on ? (g_flash ? C_OR_HI : C_OR) : C_INSET);
    }
    // suona / ferma
    const int suona = g_st.valido && g_st.suona;
    bottone(332, 8, 60, 44, suona, C_RAISED);
    nv_gfx_tri(352, 18, 352, 42, 374, 30, suona ? C_GREEN : (vivo ? C_INK : C_FAINT));
    bottone(396, 8, 60, 44, 0, 0);
    rect(416, 20, 20, 20, suona ? C_INK : C_DIM);
    // dove si trova il brano
    panel(468, 8, 264, 44, 4, C_INSET);
    if (g_st.valido) fmt_int(b, sizeof b, g_st.ord + 1); else s_cpy(b, "-", sizeof b);
    segmento(468, 96, T(S_SCENE), b, vivo);
    if (g_st.valido) fmt_int(b, sizeof b, g_st.riga); else s_cpy(b, "-", sizeof b);
    segmento(564, 88, T(S_ROW), b, vivo);
    if (g_st.valido) fmt_int(b, sizeof b, g_st.pattern); else s_cpy(b, "-", sizeof b);
    segmento(652, 80, T(S_PAT), b, vivo);
    rect(564, 14, 1, 32, C_RAISED);
    rect(652, 14, 1, 32, C_RAISED);
    // CPU della regia
    panel(744, 8, 116, 44, 4, C_INSET);
    text_box(748, 9, 108, 15, "CPU", F_S, C_DIM, 0, 1);
    if (g_st.valido) nv_snprintf(b, sizeof b, "%d%%", g_st.cpu); else s_cpy(b, "-", sizeof b);
    text_box(748, 27, 64, 20, b, F_M, vivo ? C_INK : C_FAINT, 0, 2);
    rect(818, 34, 34, 8, C_RAISED);
    if (g_st.valido && g_st.cpu) {
        const int cw = g_st.cpu >= 100 ? 34 : g_st.cpu * 34 / 100;
        rect(818, 34, cw, 8, g_st.cpu >= 85 ? C_RED : g_st.cpu >= 65 ? C_YEL : C_GREEN);
    }
    // la band: pallino verde se agganciati all'orologio, rosso senza rete; a destra quante schede
    bottone(872, 8, 144, 44, g_band, C_OR);
    const int sincro = g_net_ok && rete_sincronizzato(&R);
    nv_gfx_circle(890, 30, 6, !g_net_ok ? C_RED : sincro ? C_GREEN : C_FAINT);
    text_box(904, 8, 72, 44, "Band", F_M, g_band ? C_OR : C_INK, g_band ? 1 : 0, 0);
    const int k = g_net_ok ? rete_nodi(&R) : 0;
    if (k) {
        fmt_int(b, sizeof b, k);
        panel(980, 18, 26, 24, 12, g_band ? C_DARK : C_INSET);
        text_box(980, 18, 26, 24, b, F_S, g_band ? C_OR : C_INK, 0, 1);
    }
}

// meter a segmenti: verde, giallo in cima, rosso all'ultimo
static void meter(int x, int y, int w, int h, int lv, int muto) {
    panel(x, y, w, h, 3, C_INSET);
    const int seg = 6, n = (h - 4) / seg;
    const int acc = lv * n / 255;
    for (int i = 0; i < n; i++) {
        const int sy = y + h - 2 - (i + 1) * seg + 2;
        int c;
        if (i >= acc) c = C_METER_OFF;
        else if (muto) c = C_FAINT;
        else c = i >= n * 9 / 10 ? C_RED : i >= n * 7 / 10 ? C_YEL : C_GREEN;
        rect(x + 3, sy, w - 6, seg - 2, c);
    }
}

static void draw_mix(int64_t now) {
    rect(0, TB_H + 4, SC_X - 4, DEV_Y - TB_H - 4, C_BG);
    const int vivo = regia_viva(now);
    const int n = tracce_n();
    const uint16_t muti = muti_visti();
    char b[16];
    for (int t = 0; t < n; t++) {
        int x, w;
        col_rect(t, n, &x, &w);
        const int muto = (muti >> t) & 1;
        const int col = vivo ? k_tinta[t] : C_RAISED;
        rect(x, TR_Y, w, TR_H, C_PANEL);
        // intestazione col colore della traccia
        rect(x, TR_Y, w, TR_HEAD, col);
        fmt_int(b, sizeof b, t + 1);
        text_box(x, TR_Y, w, TR_HEAD, b, F_M, vivo ? col : C_DIM, vivo ? 1 : 0, 1);
        if (g_st.valido && (g_st.altrove >> t) & 1) {        // la suona un'altra scheda
            nv_gfx_circle(x + w - 9, TR_Y + 9, 4, C_DARK);
            nv_gfx_circle(x + w - 9, TR_Y + 9, 2, col);
        }
        // livello
        int mw = w - 20; if (mw > 30) mw = 30; if (mw < 12) mw = 12;
        const int lv = vivo && g_st.suona ? g_st.livello[t] : 0;
        meter(x + (w - mw) / 2, TR_Y + TR_HEAD + 10, mw, TR_H - TR_HEAD - 72, lv, muto);
        // attivatore: acceso = la traccia suona, spento = muta
        const int by = TR_Y + TR_H - 52;
        const int acceso = vivo && !muto;
        panel(x + 5, by, w - 10, 44, 4, acceso ? C_AMBER : C_RAISED);
        text_box(x + 5, by, w - 10, 44, b, F_M, acceso ? C_AMBER : C_FAINT, acceso ? 1 : 0, 1);
    }
    if (!vivo) {
        const char *msg = !g_net_ok ? T(S_NONET) : g_st.valido ? T(S_SILENT) : T(S_WAIT);
        int tw = text_w(msg, F_M) + 48;
        if (tw > TR_W - 40) tw = TR_W - 40;
        const int mx = TR_X + (TR_W - tw) / 2, my = TR_Y + TR_H / 2 - 32;
        panel(mx, my, tw, 64, 6, C_BAR);
        frame(mx, my, tw, 64, 1, C_LINE);
        text_box(mx + 16, my, tw - 32, 64, msg, F_M, !g_net_ok ? C_RED : C_INK, 0, 1);
    }
}

static void draw_scenes(int64_t now) {
    rect(SC_X - 4, TB_H + 4, W - SC_X + 4, H - TB_H - 4, C_BG);
    const int vivo = regia_viva(now);
    char b[48];
    rect(SC_X, SC_Y, SC_W, 28, C_BAR);
    nv_snprintf(b, sizeof b, "%s  %d–%d", T(S_SCENES), g_scene_page * SC_ROWS + 1, g_scene_page * SC_ROWS + SC_ROWS);
    text_box(SC_X + 10, SC_Y, SC_W - 20, 28, b, F_S, C_DIM, 0, 0);
    for (int i = 0; i < SC_ROWS; i++) {
        const int s = g_scene_page * SC_ROWS + i, y = SC_ROW_Y + i * SC_STEP, h = SC_STEP - 4;
        const int cur = g_st.valido && g_st.ord == s, want = g_scene_want == s && !cur;
        rect(SC_X, y, SC_W, h, cur ? C_RAISED : C_PANEL);
        if (cur) rect(SC_X, y, 4, h, vivo ? C_OR : C_OR_LO);
        // il triangolo di lancio: verde se la scena suona, arancio se aspetta la battuta
        const int tc = want ? C_OR : cur && g_st.suona && vivo ? C_GREEN : cur ? C_INK : C_FAINT;
        nv_gfx_tri(SC_X + 16, y + h / 2 - 10, SC_X + 16, y + h / 2 + 10, SC_X + 33, y + h / 2, tc);
        nv_snprintf(b, sizeof b, T(S_SCENE_N), s + 1);
        text_box(SC_X + 46, y, SC_W - 56, h, b, F_M, cur ? C_INK : (vivo ? C_DIM : C_FAINT), 0, 0);
    }
    const int prev = g_scene_page > 0, next = g_scene_page < SC_PAGES - 1;
    bottone(SC_X, SC_NAV_Y, SC_W / 2 - 2, 52, 0, 0);
    text_box(SC_X, SC_NAV_Y, SC_W / 2 - 2, 52, "↑", F_L, prev ? C_INK : C_FAINT, 0, 1);
    bottone(SC_X + SC_W / 2 + 2, SC_NAV_Y, SC_W / 2 - 2, 52, 0, 0);
    text_box(SC_X + SC_W / 2 + 2, SC_NAV_Y, SC_W / 2 - 2, 52, "↓", F_L, next ? C_INK : C_FAINT, 0, 1);
}

static void pad_xy(int *px, int *py) {          // il punto del pad sullo schermo
    *px = PAD_X + (g_pad_x + 127) * (PAD_W - 1) / 254;
    *py = PAD_Y + (255 - g_pad_y) * (PAD_H - 1) / 255;
}
static void draw_pad(int64_t now) {
    (void)now;
    rect(0, DEV_Y - 4, SC_X - 4, H - DEV_Y + 4, C_BG);
    char b[64];
    panel(DEV_X, DEV_Y, DEV_W, DEV_H, 4, C_PANEL);
    rect(DEV_X, DEV_Y, DEV_W, DEV_TITLE, C_BAR);
    // titolo del device: l'attivatore (acceso quando il pad lavora) e il nome
    nv_gfx_circle(DEV_X + 22, DEV_Y + DEV_TITLE / 2, 8, g_pad_on ? C_OR : C_RAISED);
    text_box(DEV_X + 40, DEV_Y, 160, DEV_TITLE, T(S_MAGIC), F_M, C_INK, 0, 0);
    if (g_pad_on) nv_snprintf(b, sizeof b, "%s %d  ·  %s %d%%", T(S_FILTER), g_pad_x, T(S_ECHO), g_pad_y * 100 / 255);
    else nv_snprintf(b, sizeof b, "%s ↔   %s ↕", T(S_FILTER), T(S_ECHO));
    text_box(DEV_X + 200, DEV_Y, DEV_W - 200 - 136, DEV_TITLE, b, F_S, g_pad_on ? C_OR_HI : C_DIM, 0, 1);
    bottone(DEV_X + DEV_W - 124, DEV_Y + 4, 116, 40, g_pad_hold, C_OR);
    text_box(DEV_X + DEV_W - 124, DEV_Y + 4, 116, 40, T(S_HOLD), F_S, g_pad_hold ? C_OR : C_INK, g_pad_hold ? 1 : 0, 1);
    // il campo XY
    panel(PAD_X, PAD_Y, PAD_W, PAD_H, 4, C_INSET);
    for (int i = 1; i < 8; i++) rect(PAD_X + i * PAD_W / 8, PAD_Y + 6, 1, PAD_H - 12, i == 4 ? C_RAISED : C_GRID);
    for (int i = 1; i < 4; i++) rect(PAD_X + 6, PAD_Y + i * PAD_H / 4, PAD_W - 12, 1, C_GRID);
    nv_snprintf(b, sizeof b, "← %s →", T(S_FILTER));
    text_box(PAD_X, PAD_Y + PAD_H - 30, PAD_W, 26, b, F_S, C_FAINT, 0, 1);
    nv_snprintf(b, sizeof b, "%s ↑", T(S_ECHO));
    text_box(PAD_X + 12, PAD_Y + 6, 160, 26, b, F_S, C_FAINT, 0, 0);
    if (g_pad_on) {
        int px, py;
        pad_xy(&px, &py);
        rect(px, PAD_Y + 3, 1, PAD_H - 6, C_OR_LO);
        rect(PAD_X + 3, py, PAD_W - 6, 1, C_OR_LO);
        nv_gfx_circle(px, py, 22, C_OR);
        nv_gfx_circle(px, py, 18, C_INSET);
        nv_gfx_circle(px, py, 9, C_OR_HI);
    }
}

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
static void node_row(int y, const char *nome, const char *sotto, int capo, int uscita, int sincro, int io) {
    rect(BAND_LX, y, BAND_LW, 58, io ? C_RAISED : C_PANEL);
    if (io) rect(BAND_LX, y, 4, 58, C_OR);
    nv_gfx_circle(BAND_LX + 22, y + 29, 7, sincro ? C_GREEN : C_FAINT);
    if (!sincro) nv_gfx_circle(BAND_LX + 22, y + 29, 4, io ? C_RAISED : C_PANEL);
    // a destra le etichette (orologio, uscita), il nome prende quello che resta
    int xr = BAND_LX + BAND_LW - 12;
    const char *tag[2] = { capo ? T(S_T_CLOCK) : 0, uscita ? T(S_T_OUT) : 0 };
    for (int i = 1; i >= 0; i--) if (tag[i]) {
        const int tw = text_w(tag[i], F_S) + 20;
        xr -= tw;
        panel(xr, y + 15, tw, 28, 4, C_OR);
        text_box(xr, y + 15, tw, 28, tag[i], F_S, C_OR, 1, 1);
        xr -= 8;
    }
    text_box(BAND_LX + 40, y + 4, xr - BAND_LX - 48, 28, nome, F_M, C_INK, 0, 0);
    text_box(BAND_LX + 40, y + 32, xr - BAND_LX - 48, 22, sotto, F_S, C_DIM, 0, 0);
}
static void draw_band(int64_t now) {
    (void)now;
    rect(0, 0, W, H, C_BG);
    rect(0, 0, W, TB_H + 8, C_BAR);
    rect(0, TB_H + 8, W, 1, C_LINE);
    text_box(24, 8, 140, 52, "Band", F_L, C_INK, 0, 0);
    char b[96];
    // stato dell'orologio
    if (!g_net_ok) s_cpy(b, T(S_NONET), sizeof b);
    else if (rete_sincronizzato(&R)) nv_snprintf(b, sizeof b, T(S_LOCKED), (int)((R.giro_min + 500) / 1000));
    else s_cpy(b, T(S_UNLOCKED), sizeof b);
    text_box(160, 8, W - 16 - 160 - 16 - 160, 52, b, F_S, g_net_ok ? C_DIM : C_RED, 0, 0);
    bottone(W - 16 - 160, 8, 160, 52, 0, 0);
    text_box(W - 16 - 160, 8, 160, 52, T(S_CLOSE), F_M, C_INK, 0, 1);
    // sinistra: chi c'e'
    text_box(BAND_LX, 96, BAND_LW, 26, T(S_INSESSION), F_S, C_DIM, 0, 0);
    int y = 126;
    char cap[96], sotto[128];
    caps_text(cap, sizeof cap, R.cap);
    nv_snprintf(sotto, sizeof sotto, "%s · %s", T(S_THIS), cap);
    node_row(y, NOME_NODO, sotto, R.id_capo == R.id, R.nom.uscita == R.id, g_net_ok && rete_sincronizzato(&R), 1);
    y += 62;
    for (int i = 0; i < RT_NODI && y + 58 <= H - 44; i++) {
        const RtNodo *n = &R.nd[i];
        if (!n->attivo) continue;
        caps_text(cap, sizeof cap, n->capacita);
        node_row(y, nome_nodo(n), cap, R.id_capo == n->id, R.nom.uscita == n->id, n->sincro || R.id_capo == n->id, 0);
        y += 62;
    }
    // destra: la nomina
    text_box(BAND_RX, g_clock_y, BAND_RW, 26, T(S_CLOCK), F_S, C_DIM, 0, 0);
    text_box(BAND_RX, g_out_y, BAND_RW, 26, T(S_OUTPUT), F_S, C_DIM, 0, 0);
    text_box(BAND_RX, g_mode_y, BAND_RW, 26, T(S_MODE), F_S, C_DIM, 0, 0);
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
        text_box(c->x + 14, c->y, c->w - 28, c->h, lab, F_M, sel ? C_OR : C_INK, sel ? 1 : 0, c->kind == K_MODE ? 0 : 1);
    }
    // contatori, per capire al volo se i pacchetti passano (anche dal ponte)
    nv_snprintf(b, sizeof b, "rx %u · tx %u · EV_STATO %u · TC %u", R.ricevuti, R.inviati, g_stati_ricevuti, g_telecomandi);
    text_box(BAND_RX, H - 36, BAND_RW, 26, b, F_S, C_FAINT, 0, 2);
    // gruppo: sessioni separate nella stessa rete
    if (g_grp_y < 0) return;
    text_box(BAND_RX, g_grp_y, BAND_RW - 204, 52, T(S_GROUP), F_M, C_INK, 0, 0);
    bottone(BAND_RX + BAND_RW - 196, g_grp_y, 64, 52, 0, 0);
    text_box(BAND_RX + BAND_RW - 196, g_grp_y, 64, 52, "–", F_L, C_INK, 0, 1);
    fmt_int(b, sizeof b, g_gruppo);
    panel(BAND_RX + BAND_RW - 128, g_grp_y, 60, 52, 4, C_INSET);
    text_box(BAND_RX + BAND_RW - 128, g_grp_y, 60, 52, b, F_L, C_OR, 0, 1);
    bottone(BAND_RX + BAND_RW - 64, g_grp_y, 64, 52, 0, 0);
    text_box(BAND_RX + BAND_RW - 64, g_grp_y, 64, 52, "+", F_L, C_INK, 0, 1);
}

static void draw(int64_t now) {
    layout();
    if (g_band) {
        if (g_dirty & D_BAND) draw_band(now);
    } else {
        if (g_dirty & D_HEAD) draw_head(now);
        if (g_dirty & D_MIX) draw_mix(now);
        if (g_dirty & D_SCENE) draw_scenes(now);
        if (g_dirty & D_PAD) draw_pad(now);
    }
    focus_ring();
    g_dirty = 0;
}

// ---- azioni ---------------------------------------------------------------------------------------------------------------
static void apri_band(int on) {
    g_band = on;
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
    g_dirty = D_ALL;
}
static void pad_metti(int x, int y) {          // dal punto dello schermo ai valori del pad
    if (x < PAD_X) x = PAD_X;
    if (x > PAD_X + PAD_W - 1) x = PAD_X + PAD_W - 1;
    if (y < PAD_Y) y = PAD_Y;
    if (y > PAD_Y + PAD_H - 1) y = PAD_Y + PAD_H - 1;
    g_pad_x = (x - PAD_X) * 254 / (PAD_W - 1) - 127;
    g_pad_y = (PAD_Y + PAD_H - 1 - y) * 255 / (PAD_H - 1);
    g_dirty |= D_PAD;
}
static void pad_spegni(int64_t now) {
    if (!g_pad_on) return;
    g_pad_on = 0;
    pad_manda(now, 1);
    g_dirty |= D_PAD;
}

// esegue il controllo i (tocco o tastiera)
static void attiva(int i, int64_t now) {
    if (i < 0 || i >= g_nc) return;
    const Ctl *c = &g_ctl[i];
    switch (c->kind) {
    case K_PLAY:                                        // suona/ferma e' un interruttore: play solo da fermi, stop solo
    case K_STOP: {                                      // mentre suona (senza stato della regia: si manda comunque)
        const int suona = g_st.valido && g_st.suona;
        if (!g_st.valido || suona == (c->kind == K_STOP)) telecomando(TC_SUONA_FERMA, 0, 3);
        break;
    }
    case K_BPM_DN: telecomando(TC_BPM_MENO, 0, 3); break;
    case K_BPM_UP: telecomando(TC_BPM_PIU, 0, 3); break;
    case K_BAND: apri_band(1); break;
    case K_TRACK: muta(c->idx, now); break;
    case K_SCENE: scena(g_scene_page * SC_ROWS + c->idx, now); break;
    case K_PG_PREV: if (g_scene_page > 0) { g_scene_page--; g_dirty |= D_SCENE; } break;
    case K_PG_NEXT: if (g_scene_page < SC_PAGES - 1) { g_scene_page++; g_dirty |= D_SCENE; } break;
    case K_HOLD:
        g_pad_hold = !g_pad_hold;
        if (!g_pad_hold) pad_spegni(now);
        g_dirty |= D_PAD;
        break;
    case K_PAD:                                         // da tastiera: Invio accende al centro o spegne
        if (g_pad_on) pad_spegni(now);
        else { g_pad_on = 1; g_pad_x = 0; g_pad_y = 128; pad_manda(now, 1); g_dirty |= D_PAD; }
        break;
    case K_CLOSE: apri_band(0); break;
    case K_CLOCK: nomina(c->idx ? R.nd[c->idx - 1].id : 0, R.nom.uscita, R.nom.modo); break;
    case K_OUT: nomina(R.nom.capo, c->idx ? R.nd[c->idx - 1].id : 0, R.nom.modo); break;
    case K_MODE:
        if (c->idx == RT_MODO_UNA_USCITA && !R.nom.uscita) { nv_toast(NV_TOAST_WARN, T(S_NEED_OUT)); break; }
        nomina(R.nom.capo, R.nom.uscita, c->idx);
        break;
    case K_GRP_DN: gruppo(-1); break;
    case K_GRP_UP: gruppo(1); break;
    }
}

// ---- tocco ----------------------------------------------------------------------------------------------------------------
static int g_prev, g_down_ctl = -1, g_pad_drag;
static int64_t g_rep_t;
static int subito(int kind) {                   // questi agiscono appena il dito tocca (suonare non aspetta)
    return kind == K_PLAY || kind == K_STOP || kind == K_BPM_DN || kind == K_BPM_UP || kind == K_TRACK || kind == K_SCENE ||
           kind == K_PG_PREV || kind == K_PG_NEXT;
}
static void tocco(int64_t now) {
    int x, y;
    const int down = nv_touch(&x, &y);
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
            } else if (subito(c->kind)) {
                attiva(g_down_ctl, now);
                g_rep_t = now + 450000;
            }
        }
    } else if (down && g_prev) {                        // il dito si muove o resta
        if (g_pad_drag) { pad_metti(x, y); pad_manda(now, 0); }
        else if (g_down_ctl >= 0 && g_down_ctl < g_nc && now >= g_rep_t) {
            const int k = g_ctl[g_down_ctl].kind;
            if ((k == K_BPM_DN || k == K_BPM_UP) && ctl_at(x, y) == g_down_ctl) { attiva(g_down_ctl, now); g_rep_t = now + 250000; }
        }
    } else if (!down && g_prev) {                       // il dito se ne va
        if (g_pad_drag) {
            g_pad_drag = 0;
            if (g_pad_hold) pad_manda(now, 1);          // resta acceso: l'ultimo valore, in piu' copie
            else pad_spegni(now);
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
    // sul pad acceso le frecce muovono il punto (Tab porta fuori)
    if (g_focus >= 0 && g_focus < g_nc && g_ctl[g_focus].kind == K_PAD && g_pad_on && u >= 0x4F && u <= 0x52) {
        if (u == 0x4F) g_pad_x += 16;
        if (u == 0x50) g_pad_x -= 16;
        if (u == 0x52) g_pad_y += 16;
        if (u == 0x51) g_pad_y -= 16;
        g_pad_x = g_pad_x < -127 ? -127 : g_pad_x > 127 ? 127 : g_pad_x;
        g_pad_y = g_pad_y < 0 ? 0 : g_pad_y > 255 ? 255 : g_pad_y;
        pad_manda(now, 1);
        g_dirty |= D_PAD;
        return;
    }
    switch (u) {
    case 0x29:                                          // Esc: indietro
        g_esc_t = now;
        if (g_band) apri_band(0); else g_quit = 1;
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
        else if (!g_band) telecomando(TC_SUONA_FERMA, 0, 3);
        break;
    case 0x2E: case 0x57: if (!g_band) telecomando(TC_BPM_PIU, 0, 3); break;    // + (anche = e tastierino)
    case 0x2D: case 0x56: if (!g_band) telecomando(TC_BPM_MENO, 0, 3); break;   // -
    case 0x05: apri_band(!g_band); break;              // B: la pagina Band
    case 0x4B: if (!g_band && g_scene_page > 0) { g_scene_page--; g_dirty |= D_SCENE; } break;    // PgSu
    case 0x4E: if (!g_band && g_scene_page < SC_PAGES - 1) { g_scene_page++; g_dirty |= D_SCENE; } break;   // PgGiu
    default:
        if (!g_band && u >= 0x1E && u <= 0x27) muta(u == 0x27 ? 9 : u - 0x1E, now);   // 1..9, 0: muto delle tracce 1..10
        break;
    }
}

static uint8_t g_kb[8], g_kprev[8];
static int g_nprev, g_rep_key;
static int64_t g_rep_key_t;
static void tastiera(int64_t now) {
    const int nk = nv_kbd_state(g_kb, sizeof g_kb);
    if (nk < 0) return;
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
static int g_vivo_prima = -1, g_sincro_prima = -1, g_nodi_prima = -1;
static int64_t g_band_t, g_log_t;
// una riga ogni 2 s nel registro dell'OS (e delle prove sul PC): cosa vede l'app
static void log_stato(int64_t now) {
    char m[200];
    const int64_t rete_ms = rete_ora(&R, now) / 1000;
    nv_snprintf(m, sizeof m, "stato: regia %x vivo %d suona %d scena %d riga %d bpm %d muti %x | orologio %d capo %x giro %d us salti %d | rete %d ms",
                g_regia, regia_viva(now), g_st.suona, g_st.ord, g_st.riga, g_st.bpm, g_st.muti,
                g_net_ok && rete_sincronizzato(&R), R.id_capo, (int)R.giro_min, (int)R.salti, (int)rete_ms);
    nv_log(NV_LOG_INFO, m);
}
static void band_passo(int64_t now) {
    if (now >= g_log_t) { g_log_t = now + 2000000; log_stato(now); }
    if (g_mute_flip && now >= g_mute_until) { g_mute_flip = 0; g_dirty |= D_MIX; }
    if (g_scene_want >= 0 && now >= g_scene_until) { g_scene_want = -1; g_dirty |= D_SCENE; }
    const int vivo = regia_viva(now);
    if (vivo != g_vivo_prima) { g_vivo_prima = vivo; g_dirty = D_ALL; }
    const int sincro = g_net_ok && rete_sincronizzato(&R);
    const int nodi = g_net_ok ? rete_nodi(&R) : -1;
    if (sincro != g_sincro_prima && g_sincro_prima >= 0) log_stato(now);   // agganciato o perso: subito nel registro
    if (sincro != g_sincro_prima || nodi != g_nodi_prima) { g_sincro_prima = sincro; g_nodi_prima = nodi; g_dirty |= D_HEAD | D_BAND; }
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
    if (beat != g_beat || flash != g_flash) { g_beat = beat; g_flash = flash; g_dirty |= D_HEAD; }
    if (g_band && now >= g_band_t) { g_band_t = now + 500000; g_dirty |= D_BAND; }
    if (g_pad_on && g_pad_drag) pad_manda(now, 0);       // l'ultimo spostamento, se era stato trattenuto
}

#ifdef NV_SIM
// solo per le prove sul PC (test/host.c): il centro di un controllo per nome, cosi' il copione non dipende dalle
// coordinate. "play" "bpm-" "bpm+" "band" "chiudi" "tieni" "pad" "traccia:N" "scena:N" (da 1) "orologio:NOME|auto"
// "uscita:NOME|nessuna" "modo:0|1"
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
        case K_BAND: s_cpy(nome, "band", sizeof nome); break;
        case K_CLOSE: s_cpy(nome, "chiudi", sizeof nome); break;
        case K_HOLD: s_cpy(nome, "tieni", sizeof nome); break;
        case K_PAD: s_cpy(nome, "pad", sizeof nome); break;
        case K_TRACK: nv_snprintf(nome, sizeof nome, "traccia:%d", c->idx + 1); break;
        case K_SCENE: nv_snprintf(nome, sizeof nome, "scena:%d", g_scene_page * SC_ROWS + c->idx + 1); break;
        case K_CLOCK: nv_snprintf(nome, sizeof nome, "orologio:%s", nodo ? nodo : "auto"); break;
        case K_OUT: nv_snprintf(nome, sizeof nome, "uscita:%s", nodo ? nodo : "nessuna"); break;
        case K_MODE: nv_snprintf(nome, sizeof nome, "modo:%d", c->idx); break;
        default: nome[0] = 0; break;
        }
        if (s_eq(nome, chi)) { *x = c->x + c->w / 2; *y = c->y + c->h / 2; return 1; }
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
    g_lang = s_eq(lang, "it") ? 1 : s_eq(lang, "es") ? 2 : s_eq(lang, "fr") ? 3 : s_eq(lang, "de") ? 4 : 0;
    g_ms_last = (uint32_t)nv_millis();
    g_ms_base = g_ms_last;
    // un id fisso per questo P4 (sceglie il capo e scarta i propri pacchetti): a caso la prima volta, poi salvato
    if (nv_load("id", &g_id, sizeof g_id) != (int)sizeof g_id || !g_id) {
        g_id = (uint32_t)nv_rand() ^ ((uint32_t)nv_millis() * 2654435761u);
        if (!g_id) g_id = 0x50345034u;
        nv_save("id", &g_id, sizeof g_id);
    }
    if (nv_load("gruppo", &g_gruppo, sizeof g_gruppo) != (int)sizeof g_gruppo || g_gruppo < 0 || g_gruppo > 255) g_gruppo = 0;
    nv_gfx_persist(1);
    rete_avvia(&R, g_id, NOME_NODO, RT_CAP_COMANDA | RT_CAP_SCHERMO, (uint8_t)g_gruppo, net_invia, 0, ora_us());
    int64_t prossimo_input = 0, ultimo_present = 0, prossimo_disegno = 0;
    for (;;) {
        const int64_t now = ora_us();
        net_apri(now);
        net_ricevi();
        if (g_net_ok) rete_passo(&R, now);
        net_ricevi();
        if (now >= prossimo_input) {
            prossimo_input = now + 8000;
            if (nv_gfx_back() && now - g_esc_t > 400000) {
                if (g_band) apri_band(0); else break;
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
            if (!nv_gfx_present()) break;
            ultimo_present = prossimo_disegno = ora_us();
            prossimo_disegno += 16000;
        } else if (!attesa && now - ultimo_present > 100000) {
            if (!nv_gfx_present()) break;               // niente da disegnare: tiene vivo il ciclo dell'OS
            ultimo_present = ora_us();
        } else {
            nv_sleep_ms(1);
        }
    }
    if (g_pad_on) { g_pad_on = 0; pad_manda(ora_us(), 1); }
    if (g_net_ok) { rete_lascia(&R); nv_net_close(); }
}
