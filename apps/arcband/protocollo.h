// protocollo.h - generato da art/gen_protocollo.py da protocollo.json (ARCADIA 32): non modificare a mano.
#pragma once
#define PROTOCOLLO_VERSIONE 1
// eventi_rete
enum {
    EV_NOTA_ON = 1,
    EV_NOTA_OFF = 2,
    EV_CLIP = 3,
    EV_SCENA = 4,
    EV_PARAM = 5,
    EV_TESTO = 6,
    EV_BRANO = 7,
    EV_UTENTE = 64,
};
// eventi_band
enum {
    EV_PARTENZA = 65,
    EV_COMANDO = 66,
    EV_CELLE = 67,
    EV_PARTI = 68,
    EV_IMPRONTA = 69,
    EV_RICHIESTA = 70,
    EV_CARICO = 71,
    EV_TELECOMANDO = 72,
    EV_STATO = 73,
    EV_TASTO = 74,
    EV_MIXER = 75,
    EV_VOLUMI = 76,
    EV_GENERA = 77,
    EV_CATALOGO = 78,
    EV_REGOLA = 79,
    EV_ANCORA = 80,
    EV_RISORSE = 81,
    EV_QUADRO = 82,
    EV_CLIC = 83,
    EV_LATENZA = 84,
};
// telecomandi
enum {
    TC_SUONA_FERMA = 1,
    TC_BPM_PIU = 2,
    TC_BPM_MENO = 3,
    TC_TRACCE = 4,
    TC_MUTA = 5,
    TC_SCENA = 6,
    TC_PAD = 7,
    TC_CLIP = 8,
    TC_VOLUME = 9,
};
// comandi_remoti
enum {
    CM_MANOPOLA = 0,
    CM_INTERRUTTORE = 1,
    CM_SCELTA = 2,
    CM_PULSANTE = 3,
};
// risorse
enum {
    RS_MOTORE = 0,
    RS_KIT = 1,
    RS_EFFETTO = 2,
};
// qualita_uscita
enum {
    QU_NESSUNA = 0,
    QU_ALTOPARLANTE = 1,
    QU_JACK_8BIT = 2,
    QU_JACK_16BIT = 3,
};
_Static_assert(RT_M_ANNUNCIO == 1, "rete.h: M_ANNUNCIO");
_Static_assert(RT_M_DOMANDA == 2, "rete.h: M_DOMANDA");
_Static_assert(RT_M_RISPOSTA == 3, "rete.h: M_RISPOSTA");
_Static_assert(RT_M_LINEA == 4, "rete.h: M_LINEA");
_Static_assert(RT_M_TRASPORTO == 5, "rete.h: M_TRASPORTO");
_Static_assert(RT_M_EVENTO == 6, "rete.h: M_EVENTO");
_Static_assert(RT_M_ADDIO == 7, "rete.h: M_ADDIO");
_Static_assert(RT_M_PEZZO == 8, "rete.h: M_PEZZO");
_Static_assert(RT_M_CONFERMA == 9, "rete.h: M_CONFERMA");
_Static_assert(RT_M_NOMINA == 10, "rete.h: M_NOMINA");
_Static_assert(RT_CAP_SUONA == 1, "rete.h: CAP_SUONA");
_Static_assert(RT_CAP_COMANDA == 2, "rete.h: CAP_COMANDA");
_Static_assert(RT_CAP_SCHERMO == 4, "rete.h: CAP_SCHERMO");
_Static_assert(RT_CAP_GUIDA == 8, "rete.h: CAP_GUIDA");
_Static_assert(RT_CAP_CALCOLA == 16, "rete.h: CAP_CALCOLA");
_Static_assert(RT_CAP_PSRAM == 32, "rete.h: CAP_PSRAM");
_Static_assert(RT_CAP_PONTE == 64, "rete.h: CAP_PONTE");
_Static_assert(RT_PORTA == 8770 && RT_PACCHETTO == 128 && RT_DATI_EVENTO == 32, "rete.h: porta e misure");
