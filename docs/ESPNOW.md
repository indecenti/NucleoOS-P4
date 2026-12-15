# ESP-NOW sulla P4 attraverso il C6: progetto

Stato: **studio e progetto, nulla scritto sul C6.** 15 dicembre 2026. Ogni scrittura sul C6 o sulla P4 richiede un ok
esplicito dell'utente, passo per passo (sezione 9).

Obiettivo: ESP-NOW come **servizio di sistema di NucleoOS** (`nv_espnow`), usabile da qualunque app con un permesso,
e non come trucco dentro ARCADIA Band. Prima applicazione: la P4 entra nella band di ARCADIA come le altre schede
(orologio diretto, 'AU' in unicast al master), senza passare dal ponte StickS3.

---

## 0. In breve

- Il C6 della P4 ha **esp-hosted 2.3.2** (l'host e' 2.12.9): troppo vecchio per ESP-NOW (serve almeno 2.8.1 per il
  canale dei dati utente) e gia' oggi incompleto (le RPC del controller BLE falliscono).
- **Il primo passo utile non e' ESP-NOW ma il C6 aggiornato alla stessa versione dell'host**: e' il sospettato
  principale del Wi-Fi lento della P4 (sezione 2). ESP-NOW passa dallo stesso bus SDIO e dalla stessa radio: se il
  collegamento P4-C6 e' lento, ESP-NOW lo sara' altrettanto.
- Il C6 si aggiorna dalla P4 via SDIO (OTA di esp-hosted), **ma oggi non ha ritorno indietro automatico**: un firmware
  che parte ma non parla SDIO lascia la P4 senza Wi-Fi fino a un flash seriale del C6. Quindi: prima si verificano i pad
  seriali del C6 sulla scheda e si costruisce un ritorno indietro nostro dentro il firmware del C6 (sezione 4.3).
- Il protocollo ESP-NOW "hosted" c'e' gia' ed e' Apache-2.0 (overlay di ESPHome). Lo riusiamo per il C6, con alcune
  correzioni; il lato P4 lo scriviamo noi (lo shim di ESPHome e' GPLv3, incompatibile con la licenza di NucleoOS).

---

## 1. Stato del C6 oggi (letto dalla P4, sola lettura)

| Cosa | Valore | Fonte |
|---|---|---|
| Scheda | Guition JC1060P470C, ESP32-P4 rev 1.3 + modulo ESP32-C6, SDIO 4 bit a 40 MHz (CLK 18, CMD 19, D0-D3 14-17) | `sdkconfig` |
| Reset del C6 | GPIO 54 della P4 (attivo alto), reset a ogni avvio della P4 | `CONFIG_ESP_HOSTED_SDIO_GPIO_RESET_SLAVE=54` |
| Firmware del C6 | **esp-hosted 2.3.2** | registro: `bt: starting BLE host (C6 firmware 2.3.2)` |
| Host (P4) | esp-hosted 2.12.9, esp_wifi_remote 1.2.3 | `main/idf_component.yml` |
| BLE | il C6 2.3.2 non ha le RPC `bt_controller_init/enable` ("old firmware?") ma la BLE va lo stesso | registro |
| Canale dati utente (CustomRpc) | lato host gia' attivo: `ENABLE_PEER_DATA_TRANSFER=y`, `MAX_CUSTOM_MSG_HANDLERS=3` | `sdkconfig` |
| Partizioni del C6 | **non leggibili dalla P4.** Lo slave 2.3.2 di serie ha `ota_0`/`ota_1` da 1536 KB (ota_1 a 0x190000), senza `factory` | sorgente esp-hosted 2.3.2 |
| Ritorno indietro (rollback) | **assente**: `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` non e' attivo negli slave 2.3.2 e 2.12.9, nessuno chiama `esp_ota_mark_app_valid_cancel_rollback`; l'OTA via host cambia solo l'app, non il bootloader | sorgenti esp-hosted |
| Porta seriale del C6 | **da verificare a vista sulla scheda.** La P4 controlla solo il reset del C6 (GPIO 54), non il suo pin di boot (IO9): la P4 **non** puo' mettere il C6 in modalita' download | `sdkconfig`, schema da trovare |

**Copia di sicurezza del C6.** Con il firmware 2.3.2 la P4 non puo' leggere la flash del C6 (nessuna RPC di lettura).
Pero' l'OTA scrive sempre l'altra partizione app: **dopo il primo aggiornamento il 2.3.2 resta intatto nell'altra
partizione** ed e' gia' una copia completa dell'app (il bootloader, la tabella e l'NVS non vengono toccati). Regole che
ne derivano:

1. mai due aggiornamenti di fila senza aver confermato che il nuovo firmware funziona (il secondo sovrascriverebbe il
   2.3.2);
2. il nostro firmware del C6 avra' una RPC di **lettura della flash** (sezione 4.2): dal primo aggiornamento in poi la
   P4 potra' copiare tutta la flash del C6 sulla SD, come facciamo con la P4;
3. come riserva si tiene il 2.3.2 di serie ricostruito dal tag ufficiale (equivalente, non identico byte per byte).

**Condizione per scrivere sul C6**, da far verificare all'utente: foto del lato della scheda col modulo C6, per trovare
i pad TX/RX/IO9/EN del C6 (o un connettore "PROG_C6" come sulla scheda Espressif), e un adattatore USB-seriale a 3,3 V.
Senza, un C6 rotto si recupera solo saldando dei fili: l'utente deve accettarlo esplicitamente.

---

## 2. Il Wi-Fi lento della P4: misure col firmware 3

Firmware 3 = controllo del risparmio energetico del Wi-Fi (`wifi status` mostra `ps=`, `wifi ps none|min|max`, il
supervisore lo rilegge ogni 10 s). P4 a -69 dBm, app chiuse, 30 ping a giro dal PC (il PC fa 1-6 ms al router):

| Prova | Ping P4 min/medio/max | Persi |
|---|---|---|
| risparmio spento (`none`) | 15 / **462** / 3087 ms | 0% |
| risparmio `min` | 43 / 237 / 793 ms | 6% |
| di nuovo `none` | 13 / 320 / 1599 ms | 10% |
| P4 -> router (dalla console della P4) | 5 / 188 / 719 ms | 5% |
| Bluetooth acceso (2 dispositivi abbinati spenti, cercati in sottofondo) | 12 / 506 / 2919 ms | 0% |
| Bluetooth spento | 7 / 246 / 1340 ms | 0% |
| Bluetooth riacceso | 36 / 360 / 1461 ms | 0% |

- **Il risparmio energetico non e' la causa**: NucleoOS lo tiene gia' spento e il C6 non lo cambia da se' (`fixed 0`).
- **Il Bluetooth pesa** (la ricerca in sottofondo di tastiera e mouse abbinati ma spenti divide la radio del C6), ma
  anche spento il ping resta 7-1340 ms. Non e' la causa principale.
- Restano: il **C6 2.3.2** contro l'host 2.12.9 (tre anni di correzioni di mezzo), e un difetto noto dell'host
  2.12.9-2.13.1 ([esp-hosted-mcu #271](https://github.com/espressif/esp-hosted-mcu/issues/271): l'invio SDIO attende
  fino a ~0,5 s tenendo il bus e poi scarta pacchetti). Si distinguono aggiornando il C6 (passo C1).
- **Crash del firmware 2 in `sdio_write`, decodificato** (core dump in `backup-flash-p4\crash_sdio_write_firmware2.bin`;
  il codice in RAM interna del firmware 2 e del 4 e' identico salvo gli indirizzi dei dati, quindi i simboli del 4
  valgono): `assert failed: xQueueGenericSend queue.c:936 (pxQueue)` nel compito `sdio_write`, cioe' un invio a una
  coda NULL durante un `abort`. Nel compito `sdio_write` esp-hosted chiama `hosted_restart_host()` = `esp_restart()`
  quando il C6 non risponde piu' sull'SDIO ("SDIO slave unresponsive" o "Unrecoverable host sdio state",
  `CONFIG_ESP_HOSTED_TRANSPORT_RESTART_ON_FAILURE=y`); durante lo spegnimento qualcosa invia a una coda gia' distrutta e
  il riavvio pulito diventa un crash. Causa prima: **il C6 ha smesso di rispondere** (durante la prova della trap, con
  irqwatch che vedeva il core 0 fermo con l'interrupt SDIO in attesa), non l'attesa del #271. I frame oltre `__assert_func`
  sono in flash e servono l'ELF del firmware 2 per leggerli.
- **Firmware 4** (patch del #271 + Bluetooth "net_realtime"): col traffico dei ping l'invio SDIO **non ha mai aspettato**
  i buffer del C6 (`wifi status`: "waited 0 times, dropped 0"): il #271 non spiega il ping lento. Restano la radio del
  C6 e il firmware 2.3.2.

**Conseguenza per ESP-NOW**: ESP-NOW passa dallo stesso SDIO e dalla stessa radio. Prima si sistema il collegamento
P4-C6, poi si misura ESP-NOW; altrimenti si misura il difetto sbagliato.

---

## 3. Le fonti e cosa prendiamo

| Fonte | Licenza | Cosa fa | Cosa prendiamo |
|---|---|---|---|
| [esphome/esp-hosted-firmware](https://github.com/esphome/esp-hosted-firmware), `slave-overlay/` | Apache-2.0 | overlay del firmware del C6: le `esp_now_*` del C6 servite dal canale CustomRpc (ID 0x6E6F7701-04), operazioni INIT, DEINIT, ADD/DEL/MOD_PEER, IS_PEER_EXIST, SEND, GET_VERSION, SET_PMK; eventi RECV e SEND | il **contratto** (`esp_now_hosted_rpc.h`) e l'overlay del C6, con le correzioni della 4.2. Release con ESP-NOW: **v2.12.13** (25/9/2026) e 3.x; la v2.12.9 non ce l'ha |
| PR [esphome#17712](https://github.com/esphome/esphome/pull/17712) (unita il 6/9/2026) | **GPLv3** | lo shim lato P4: una richiesta alla volta, send/add/del senza attesa, peer copiati sull'host (max 20), callback sul thread RX di esp-hosted | **niente codice** (licenza). Solo le lezioni: niente gestione del riavvio del C6, niente rate, nessuna misura |
| [tymorton/esp32-p4-c6-espnow-enabler](https://github.com/tymorton/esp32-p4-c6-espnow-enabler) | Apache-2.0 | shim P4 indipendente con lo stesso contratto: coda di 16 eventi e task di smistamento, `reinit()` dopo un riavvio del C6, sonda con GET_VERSION, OTA del C6 | idee e, se utile, codice (con crediti). Attenzione: chiama `ota_activate` anche su C6 vecchi (sul 2.3.2 fallisce) e dichiara di non essere stato provato su hardware |
| [esp-hosted-mcu #19](https://github.com/espressif/esp-hosted-mcu/issues/19) | - | richiesta ufficiale di ESP-NOW, aperta dal 2024; Espressif: "nella roadmap", senza data; su `main` `esp_now.h` risulta "unsupported" | niente da attendere |
| esp-hosted 2.12.9, `examples/host_performs_slave_ota` e `host_peer_data_transfer` | Apache-2.0 | OTA del C6 dalla P4 (`esp_hosted_slave_ota_begin/write/end`, `activate` solo se il C6 e' >= 2.6.0); messaggi utente fino a 8166 B | l'aggiornamento del C6. **Il C6 2.3.2 accetta l'OTA dall'host 2.12.9** (stessi ID RPC 272-274); su 2.3.2 `OTA_END` imposta la partizione e riavvia il C6 da solo dopo 5 s; `activate` non esiste e non va chiamato |

Licenze: NucleoOS e' PolyForm Noncommercial; i pezzi Apache-2.0 si possono includere con le note di copyright e i
crediti (come gia' per esp-hosted in `nv_bt.c`); il codice GPLv3 no.

---

## 4. Il firmware del C6 "NucleoOS-C6"

### 4.1 Base

- esp-hosted **2.12.9 ufficiale**, la stessa versione dell'host (niente salti di versione tra i due lati), target
  esp32c6, SDIO, con la tabella delle partizioni **del 2.3.2** (l'OTA non la cambia: l'app deve stare in 1536 KB; la
  release ESPHome 2.12.13 e' 1,24 MB, ci sta).
- Stessa modalita' flash del bootloader che c'e' (QIO nel 2.3.2): da verificare leggendo l'intestazione del 2.3.2
  ricostruito.
- Overlay ESP-NOW di ESPHome (Apache-2.0, crediti in `CREDITS`), copiato in `c6/overlay/` nel repository di NucleoOS
  con la versione esatta da cui viene.
- Compilazione riproducibile: `c6/build.ps1` (stesso ESP-IDF 5.5.2 della P4), uscita `nucleo-c6-<versione>.bin` +
  SHA-256 + firma con la chiave delle release di NucleoOS (non quella di prova).

### 4.2 Aggiunte e correzioni nostre (stesso canale CustomRpc, ID nuovi `0x4E430001...` "NC")

| Messaggio | Perche' |
|---|---|
| `NC_INFO` -> versione NucleoOS-C6, versione esp-hosted, capacita' (bit: ESPNOW, RATE, TIMESTAMP, FLASH_READ, ROLLBACK), contatore degli avvii, partizione attiva, heap libero, errori | **stretta di mano**: l'host sa cosa sa fare il C6 senza aspettare un timeout. Il contatore degli avvii dice all'host che il C6 si e' riavviato (peer da rimettere) |
| `NC_CONFERMA` | l'host conferma che il nuovo firmware funziona (vedi 4.3) |
| `NC_TORNA` | l'host chiede di tornare all'altra partizione (ritorno indietro a comando) |
| `NC_LEGGI_FLASH(off, n)` | copia di sicurezza di tutta la flash del C6 sulla SD della P4 |
| `NC_RATE(rate)` | `esp_wifi_config_espnow_rate`: la band manda a 1 o 6 Mbit/s; l'overlay non lo inoltra |
| `NC_FILTRO(prefissi)` | il C6 inoltra solo i pacchetti ESP-NOW che iniziano con prefissi registrati (es. "AR", "AU"): meno traffico SDIO se nei dintorni ci sono altri dispositivi ESP-NOW |
| `NC_STAT` | contatori: ricevuti, inoltrati, scartati per coda piena, invii riusciti/falliti, tempo in coda |
| RECV raggruppati | piu' pacchetti ricevuti in un solo messaggio SDIO (fino a ~2 ms o 1400 B), ciascuno col suo **tempo d'arrivo sul C6 in µs**; l'host lo converte nel proprio orologio (sezione 5.4) |

Correzioni all'overlay:
- la ricezione **non** manda dal task Wi-Fi del C6 con un buffer da 1,5 KB sullo stack (rischio di stack overflow
  segnalato): copia in una coda e la manda un task dedicato;
- l'esito di ogni SEND arriva sempre, anche "perso" (se `esp_now_send` fallisce subito, l'evento parte lo stesso).

### 4.3 Ritorno indietro senza il bootloader

Il bootloader del C6 non si puo' cambiare via OTA, quindi il ritorno indietro lo fa l'app:

1. all'avvio, **prima** di inizializzare esp-hosted, l'app legge in NVS `tentativi` per la propria immagine (chiave = SHA
   dell'immagine). Se l'immagine e' nuova e non confermata, incrementa `tentativi`;
2. se `tentativi` >= 3, imposta come partizione d'avvio **l'altra** (`esp_ota_set_boot_partition`) e si riavvia: copre
   anche i crash in loop, purche' il codice d'avvio arrivi a girare;
3. se entro 60 s dall'avvio l'host non manda `NC_CONFERMA` (che manda solo dopo aver visto Wi-Fi e la stretta di mano
   funzionare), l'app si riavvia: dopo 3 avvii cosi' torna all'altra partizione;
4. con la conferma, `tentativi` = 0 e l'immagine e' buona.

Se l'immagine nuova non si carica del tutto (immagine rovinata), il bootloader di ESP-IDF prova da solo l'altra
partizione app. Il caso non coperto e' un'immagine che si carica ma si blocca prima del punto 1: lo si evita provando
ogni immagine su un C6 di prova col cavo, o con la scheda e i pad seriali sotto mano.

### 4.4 Aggiornamento dalla P4

- L'immagine viaggia con gli aggiornamenti di NucleoOS (file in `/sdcard/system/c6/` con SHA-256 e firma).
- Comandi di console: `c6 info` (versioni, capacita', partizione attiva, avvii), `c6 backup` (copia della flash, solo
  con NucleoOS-C6), `c6 update FILE`, `c6 rollback`.
- Sequenza: controllo della firma -> `ota_begin/write/end` a blocchi di 1500 B -> `activate` solo se il C6 e' >= 2.6.0
  (sul 2.3.2 riavvia da solo) -> l'host ripristina il collegamento (reset sul GPIO 54) -> stretta di mano `NC_INFO` ->
  Wi-Fi associato -> `NC_CONFERMA`. Se qualcosa manca entro 90 s, nessun nuovo tentativo automatico: si registra
  l'errore e il C6 torna indietro da solo (4.3).
- Mai aggiornamenti automatici del C6 al primo giro: il primo lo lancia l'utente.

### 4.5 Salute

Il servizio sulla P4 chiede `NC_INFO` ogni 5 s mentre ESP-NOW e' attivo (ogni 60 s altrimenti): se il contatore degli
avvii cambia, il C6 si e' riavviato -> si rifanno INIT, PMK, peer, rate e filtro. Se non risponde per 3 volte -> stato
"C6 non risponde" nella pagina di sistema, e le app ricevono `NV_ESPNOW_GIU`.

---

## 5. Il servizio `nv_espnow` sulla P4

### 5.1 Forma

- Componente `components/nv_espnow/` (nuovo), un solo proprietario della radio ESP-NOW del C6: il task `nv_espnow`
  (core 0, priorita' 19, sopra lwIP e sotto i task SDIO), che parla col C6 e smista.
- Stati: `ASSENTE` (C6 senza capacita' ESP-NOW) -> `SPENTO` -> `PRONTO` -> `GIU` (C6 muto o riavviato, in ripristino).
- Il servizio si accende alla prima app che lo apre e si spegne (DEINIT) quando l'ultima lo chiude.
- Mentre e' acceso:
  - **risparmio energetico del Wi-Fi spento** (conteggio dei clienti su `nv_wifi_set_ps_mode`): con la radio che
    sonnecchia si perdono i broadcast ESP-NOW;
  - la **ricerca in sottofondo del Bluetooth** (dispositivi abbinati ma spenti) va a turni come quando il Wi-Fi non e'
    collegato (5 s ogni 20), se un cliente ha chiesto la priorita' "tempo reale". Misurato: con la ricerca attiva il
    ping raddoppia.
- Canale: con la STA collegata ESP-NOW usa il canale del router (non si sceglie); senza STA, quello chiesto dall'app
  (`esp_wifi_set_channel` attraverso il C6). Un cambio di canale (roaming, riconnessione) arriva alle app come evento.

### 5.2 Smistamento

- Ogni app registra uno o piu' **prefissi** (1-4 byte, es. "AR", "AU"). Un pacchetto va a tutte le app il cui prefisso
  combacia (due app possono ascoltare lo stesso prefisso; il prefisso piu' lungo non nasconde gli altri).
- Coda di ricezione **per app**: 64 pacchetti da max 250 B (ESP-NOW v1, compatibile con tutte le schede ESP32), in RAM
  interna; se piena si scarta il piu' vecchio e si conta.
- Il sistema unisce i prefissi di tutte le app in `NC_FILTRO` per il C6.

### 5.3 Invio

- `invia(mac | broadcast, dati, n)` torna subito con un **biglietto**; l'esito (`OK`, `FALLITO`, `SCADUTO`) arriva in
  coda come evento con lo stesso biglietto.
- Finestra di massimo 8 invii in volo per app: oltre, `invia` torna `NV_ESPNOW_PIENO` (l'app decide se aspettare o
  scartare; per l'audio si scarta).
- **Scadenza**: un esito che non arriva entro 100 ms viene dato `SCADUTO` e libera il posto (corregge il blocco noto
  dello shim di ESPHome: un evento SEND perso fermava gli invii fino al riavvio).
- Peer: il sistema tiene la tabella completa (max 20, limite del C6) e la rimette dopo un riavvio del C6. Per l'unicast
  senza peer registrato il sistema aggiunge il peer da solo (come fa `rete_espnow.h` di ARCADIA).

### 5.4 Tempo d'arrivo

- Ogni pacchetto ricevuto ha `t_us` = ora d'arrivo **sulla P4** (`esp_timer`), presa nel callback SDIO, e se il C6 la
  manda (`TIMESTAMP`) l'ora d'arrivo **sul C6** convertita: l'offset C6->P4 si stima dalle strette di mano `NC_INFO`
  (minimo dei giri). Toglie il tremolio del bus SDIO dall'orologio di ARCADIA: e' cio' che rende possibile
  l'"orologio diretto" della band.

### 5.5 Permesso e manifesto

- Nuovo permesso **`espnow`** nel manifesto (installazione: "Comunicare direttamente con dispositivi vicini, senza
  router"). Nessuna app lo ottiene da se'.
- Una app senza il permesso non vede neppure lo stato del servizio.

### 5.6 API per le app WASM (ABI 22)

```c
// Permesso "espnow". Tutte non bloccanti; le chiamate dai thread dell'app sono ammesse come nv_net_send.
typedef struct { uint8_t mac[6]; int8_t rssi; uint8_t canale; int64_t t_us; uint32_t biglietto; uint8_t tipo; } nv_espnow_info_t;
enum { NV_ESPNOW_DATI = 0, NV_ESPNOW_ESITO = 1, NV_ESPNOW_STATO = 2 };            // tipo dell'elemento in coda
enum { NV_ESPNOW_OK = 0, NV_ESPNOW_ASSENTE = -1, NV_ESPNOW_GIU = -2, NV_ESPNOW_PIENO = -3, NV_ESPNOW_TROPPO = -4 };

int32_t nv_espnow_apri(int32_t opzioni);                                   // 1 = priorita' tempo reale; < 0 = errore
int32_t nv_espnow_ascolta(const void *prefisso, int32_t n);                 // 1..4 byte; piu' prefissi per app
int32_t nv_espnow_invia(const uint8_t *mac /* NULL = broadcast */, const void *dati, int32_t n);  // >0 biglietto
int32_t nv_espnow_ricevi(void *buf, int32_t max, nv_espnow_info_t *info);   // byte, 0 = niente; esiti e stati: n = 0
int32_t nv_espnow_peer(const uint8_t *mac, int32_t aggiungi);
int32_t nv_espnow_canale(int32_t canale);                                  // 0 = leggi; solo senza STA collegata
int32_t nv_espnow_rate(int32_t mbit);                                      // 1, 2, 6, 12, 24...: richiede RATE
int32_t nv_espnow_stato(void *buf, int32_t n);                             // struttura con stato, canale, versioni, contatori
void    nv_espnow_chiudi(void);
```

Le app native (C++ di sistema) usano la stessa API senza il passaggio WASM.

### 5.7 Prestazioni attese (da misurare al banco, passo C2)

| Voce | Stima | Base |
|---|---|---|
| Pacchetti al secondo (P4 -> aria) | >= 500/s da 128 B | un giro RPC sul bus SDIO ~1,2-1,3 ms ([#278](https://github.com/espressif/esp-hosted-mcu/issues/278), P4+C5 a 40 MHz); gli invii non aspettano la risposta |
| Latenza P4 -> aria | 1,5-3 ms + tempo in aria (128 B: ~1,6 ms a 1 Mbit/s, ~0,25 ms a 6 Mbit/s) | idem |
| Costo SDIO | < 5% del bus a 300 pacchetti/s (40 KB/s su ~10 MB/s utili) | dimensioni |
| Costo CPU sulla P4 | < 2% a 300 pacchetti/s (task SDIO + `nv_espnow`) | da misurare: oggi i task SDIO sulla P4 ferma stanno sotto l'1% |
| Necessita' di ARCADIA | P4 manda ~80 'AU' + ~20 'AR' al secondo; riceve ~100-200 'AR' dalla band | AUDIO.md |

---

## 6. ARCADIA Band

- Seconda `rete::Porta` su `nv_espnow`, accanto a quella UDP (il ponte). Stessa `Sessione`, cambia solo la porta.
- Indirizzi: come `rete_espnow.h`, una tabella MAC -> indirizzo; il broadcast va a tutti; l'id del nodo della P4 viene dal
  MAC del C6 (e' quello che le altre schede vedono come mittente).
- Scelta nella pagina RETE, salvata in `/apps/arcband/porta`: **Automatico** (predefinito), **Solo ESP-NOW**, **Solo
  ponte**.
  - Automatico: ESP-NOW se il servizio e' `PRONTO` e dalla band arrivano pacchetti entro 2 s; altrimenti il ponte.
    Durante il brano, se in 1 s gli esiti `FALLITO`/`SCADUTO` superano il 20% o la band tace per 1,5 s mentre il ponte
    la sente, si torna al ponte (la `Sessione` non si ferma; l'orologio passa a `chiediOraA(ponte)`). Il ritorno a
    ESP-NOW solo a brano fermo.
  - Con ESP-NOW la P4 e' un nodo come gli altri: **orologio diretto** dal capo (non piu' dal ponte), 'AU' in **unicast
    al master**, 'AR' broadcast; niente 'AR' verso il ponte via UDP (si eviterebbero doppioni, che la `Sessione` conta
    ma che sporcano l'orologio).
- Rate: lo stesso della band (`velocitaMbit` di `rete_espnow.h`, 1 o 6 Mbit/s) con `nv_espnow_rate`.
- Canale: la band segue gia' il canale del router annunciato dal ponte (4 bit alti del byte dei flag): nulla da
  cambiare.
- App 1.7, manifesto con `"espnow"` tra i permessi e `abi` 22; senza il servizio l'app resta quella di oggi (solo ponte).

---

## 7. Passi, prove e ritorno indietro

Ogni passo che scrive qualcosa ha bisogno dell'ok dell'utente, chiesto dalla sessione principale.

| Passo | Cosa si scrive e dove | Prova | Ritorno indietro |
|---|---|---|---|
| **F3** (fatto) | firmware 3 sulla P4 (risparmio Wi-Fi leggibile) | ping A/B: il risparmio non e' la causa | copia intera della flash del firmware 2 |
| **C0** | niente: foto della scheda per i pad del C6; adattatore USB-seriale | - | - |
| **C0b** | niente: compilazione del 2.12.9 di serie, di NucleoOS-C6 e di un'immagine "ripristino" (2.3.2 ricostruito) + prove sul PC del protocollo (C6 finto, codifica e decodifica, ritorno indietro simulato) | test sul PC | - |
| **C1** | P4: firmware con `c6 info/update/rollback/backup`. C6: **NucleoOS-C6 senza ESP-NOW attivo** (solo 2.12.9 + `NC_*`) | Wi-Fi: ping, banda TCP, ricerca BLE; `c6 backup` della flash del C6 | C6: ritorno automatico (4.3) o `c6 rollback` al 2.3.2; P4: copia della flash |
| **C2** | P4: firmware con `nv_espnow` e comando di banco `espnow banco`. Banco con lo StickS3 come eco | pacchetti/s, latenza (eco andata-ritorno), perdite, CPU e SDIO; con e senza traffico Wi-Fi e BLE | C6 come C1; P4: copia della flash |
| **C3** | P4: ABI 22, permesso `espnow`; app ARCADIA Band 1.7 | gruppo 9: P4 + StickS3 + 1 scheda; poi 4 schede; Automatico/ESP-NOW/ponte e guasto forzato a meta' brano | app 1.6; firmware precedente |
| **C4** | niente sul dispositivo: aggiornamento del C6 dentro le release di NucleoOS (firmato), spento il cambio `store_unsigned` | aggiornamento da 2.3.2 e da NucleoOS-C6 precedente su una scheda pulita | come C1 |

Soglie per andare avanti: C1 se il ping medio della P4 scende sotto 20 ms (oggi 200-500); C2 se ESP-NOW tiene >= 300
pacchetti/s con perdite < 1% e latenza P4->aria < 5 ms al 95%; C3 se la band suona 10 minuti senza perdere la P4 e con
'AU' in ritardo < 2% a regime.

---

## 8. Rischi

| Rischio | Peso | Contromisura |
|---|---|---|
| C6 rotto dall'aggiornamento (nessun rollback di serie) | **alto** | pad seriali verificati prima (C0); ritorno indietro nostro (4.3); il 2.3.2 resta nell'altra partizione; mai due aggiornamenti senza conferma |
| Bootloader del 2.3.2 (QIO, IDF piu' vecchio) e app 2.12.9 (IDF 5.5.2) | medio | stessa modalita' flash; prima prova su C6 con i pad sotto mano |
| Il Wi-Fi resta lento anche col C6 aggiornato (difetto dell'host #271) | medio | C1 lo dice; allora si aggiorna anche l'host (2.12.x successivo o 2.13 con la correzione) prima di ESP-NOW |
| Canale CustomRpc: 3 gestori sull'host (gia' tutti usati?) | basso | `MAX_CUSTOM_MSG_HANDLERS=8` sull'host e sul C6 |
| ESP-NOW e BLE e STA sulla stessa radio | medio | priorita' tempo reale (5.1), misura in C2 con BLE acceso |
| Riavvio del C6 a meta' brano | medio | contatore avvii in `NC_INFO`, ripristino dei peer, ritorno al ponte in ARCADIA (6) |
| Licenze | basso | niente GPL; crediti Apache-2.0 |
| Manutenzione: nuove versioni di esp-hosted | medio | il C6 segue sempre la versione dell'host; il controllo major.minor host/C6 di esp-hosted resta acceso |

---

## 9. A monte

- **esphome/esp-hosted-firmware** (Apache-2.0): proporre come PR separate e piccole: (1) ricezione tramite coda invece
  che dal task Wi-Fi; (2) esito SEND garantito; (3) operazione `GET_CAPS` con versione dell'overlay e bit di capacita'
  (oggi si riconosce solo per timeout); (4) rate; (5) tempo d'arrivo sul C6. Ognuna con un test e le misure di C2.
- **espressif/esp-hosted-mcu #19**: un commento con il contratto, le misure di C2 e il link alle PR: e' quello che
  chiedono per metterlo nella roadmap. Se interessa, il modulo ESP-NOW come componente "coprocessor extension"
  ufficiale.
- **tymorton/esp32-p4-c6-espnow-enabler**: segnalare l'`activate` sui C6 < 2.6.0.
- Lo shim lato P4 di NucleoOS resta nostro (PolyForm); il contratto e l'overlay restano Apache-2.0 e compatibili con
  ESPHome: un C6 aggiornato da noi funziona anche con ESPHome e viceversa.

---

## 10. Domande aperte

1. Dove sono i pad seriali del C6 sulla Guition JC1060P470C? (foto)
2. Il C6 di serie ha davvero la tabella `ota_0/ota_1` del 2.3.2? Lo dice solo il primo `c6 backup` (dopo C1); prima,
   `ota_begin` fallisce senza danni se manca una partizione OTA.
3. Il crash del firmware 2: decodificato (sezione 2). Resta da vedere quale gestore dello spegnimento invia alla coda
   NULL (serve l'ELF del firmware 2 per i frame in flash).
4. Il ping lento: C6 vecchio o host 2.12.9 (#271)? Lo dice C1.
