// sat.h - client della Satellite API di Bitfocus Companion, scritto dalla sola documentazione pubblica
// (https://companion.free/for-developers/Satellite-API, letta il 30/12/2026, API fino alla 1.18). Vedi PROTOCOLLO.md.
//
// Modulo puro: niente rete, niente disegno, niente allocazioni. Chi lo usa gli passa i pezzi che arrivano
// (sat_ricevi) e il tempo (sat_tempo), e lui scrive le righe in uscita con sat_invia. Tutto cio' che arriva e'
// considerato ostile: ogni lunghezza, indice e numero ha un limite qui sotto.
#pragma once
#include <stdint.h>

#define SAT_RIGA_MAX   (100 * 1024)   // una riga piu' lunga si butta fino al prossimo a capo
#define SAT_TASTI_MAX  50             // 10 x 5, la griglia piu' grande offerta
#define SAT_ATTESA_POOL (1792 * 1024)       // immagini ricevute e non ancora decodificate, diviso fra i tasti
#define SAT_ATTESA_MAX (64 * 1024)
#define SAT_TESTO      96

enum { SAT_FERMO, SAT_ASPETTA_BEGIN, SAT_ASPETTA_CAPS, SAT_AGGIUNGE, SAT_VIVO, SAT_IN_ATTESA_OK, SAT_ROTTO };
enum { SAT_E_NO, SAT_E_CIFRATO, SAT_E_BLOCCATO, SAT_E_VECCHIO, SAT_E_RIFIUTO, SAT_E_MUTO, SAT_E_NON_COMPANION, SAT_E_INVIO };
enum { SAT_IMG_NO, SAT_IMG_RGB, SAT_IMG_PNG };

typedef struct {
    uint8_t  visto;                   // almeno un KEY-STATE
    uint8_t  premuto;                 // lo dice Companion
    uint8_t  rotta;                   // l'ultima immagine non si e' potuta usare: si mostra il testo
    uint8_t  ha_colore;
    uint8_t  corpo;                   // FONT_SIZE, 0 = automatico
    uint8_t  attesa;                  // SAT_IMG_*: immagine da decodificare
    int      attesa_n;
    uint32_t colore, colore_testo;    // 0xRRGGBB
    char     testo[SAT_TESTO];        // UTF-8, '\n' per andare a capo
} SatTasto;

typedef struct {
    // da riempire prima di sat_apri
    char id[24];
    int  colonne, righe, px;          // px = lato dell'immagine voluta, 0 = niente immagini
    int  px_rgb;                      // lato massimo se Companion manda solo RGB grezzo
    // stato, in sola lettura
    int  fase, errore;
    char messaggio[96];               // il motivo scritto da Companion (ripulito)
    char versione[24];
    int  api;                         // maggiore * 1000 + minore
    int  png, cambia_pagina;
    int  px_chiesti;
    int  bloccato, cifre;             // LOCKED-STATE
    int  luce;                        // -1 = mai detto
    int  pagina;                      // da LOCATION, 0 = ignota
    int  ritardo;                     // ms fra PING e PONG, -1 = ignoto
    uint32_t righe_viste, scartate;
    uint64_t sporchi;                 // tasti cambiati, li azzera chi disegna
    int  azzera;                      // KEYS-CLEAR: via anche le immagini gia' pronte, lo azzera chi disegna
    int  cambiato;                    // cambiato qualcosa fuori dai tasti
    SatTasto t[SAT_TASTI_MAX];
} Sat;

extern Sat S;

int  sat_invia(const char *riga, int n);         // la fornisce chi usa il modulo; 0 = non inviata

void sat_apri(int ora);                          // il canale e' aperto
void sat_chiudi(void);                           // il canale non c'e' piu'
void sat_ricevi(const char *p, int n, int ora);  // un messaggio WebSocket (o un pezzo di flusso)
void sat_tempo(int ora);                         // PING, scadenze
int  sat_premi(int tasto, int giu);              // 1 = inviato
int  sat_cambia_pagina(int avanti);
int  sat_cifra(int c);
void sat_saluta(void);                           // QUIT
int  sat_n(void);
char *sat_attesa(int tasto);                     // il testo base64 da decodificare (si puo' scrivere sopra)
int  sat_attesa_max(void);
