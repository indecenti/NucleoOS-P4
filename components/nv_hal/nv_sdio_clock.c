// nv_sdio_clock — see nv_sdio_clock.h.
#include "nv_sdio_clock.h"

#include "nv_config.h"
#include "nv_log.h"
#include "nv_sd.h"
#include "nv_sdio_policy.h"

#include "esp_attr.h"
#include "esp_system.h"
#include "esp_hosted_transport_config.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include <string.h>

static const char *TAG = "sdio";

#define KEY_KHZ     "sdio_khz"
#define DEFAULT_KHZ ((uint32_t)CONFIG_ESP_HOSTED_SDIO_CLOCK_FREQ_KHZ)
#define REC_MAGIC   0x5D10C10Cu

// Survives esp_restart(), not a power cut. magic + check: a cold RTC memory holds garbage.
typedef struct {
    uint32_t magic;
    uint32_t khz;
    uint32_t check;   // ~khz
    uint32_t falls;   // bus failures since the power-on
} rec_t;

static RTC_NOINIT_ATTR rec_t s_rec;
// The card was blamed for a bus failure since the power-on (nv_sdio_policy.h). Its own record: s_rec exists
// only on a board whose clock was lowered.
#define BLAME_MAGIC 0xCA2DB1A3u
static RTC_NOINIT_ATTR uint32_t s_blame, s_blame_check;
static uint32_t s_boot_khz;   // clock handed to esp_hosted this boot; 0 = its default

// Only clocks below the build's: a lower clock is the one thing this module ever asks for.
static bool khz_ok(uint32_t khz) { return (khz == 20000 || khz == 10000) && khz < DEFAULT_KHZ; }

static bool rec_ok(void) {
    return s_rec.magic == REC_MAGIC && s_rec.check == ~s_rec.khz && khz_ok(s_rec.khz);
}

static void rec_set(uint32_t khz, uint32_t falls) {
    s_rec.khz = khz;
    s_rec.check = ~khz;
    s_rec.falls = falls;
    s_rec.magic = REC_MAGIC;
}

// Before esp_hosted's own constructor (port_esp_hosted_host_init.c, no priority), which starts the
// bus: on RISC-V ESP-IDF runs every priority constructor first (startup.c, do_global_ctors). With no
// lower clock asked for it does nothing at all, and esp_hosted configures itself as it always did.
static void __attribute__((constructor(200))) sdio_clock_early(void) {
    if (!rec_ok()) return;
    struct esp_hosted_sdio_config cfg = INIT_DEFAULT_HOST_SDIO_CONFIG();
    cfg.clock_freq_khz = s_rec.khz;
    if (esp_hosted_sdio_set_config(&cfg) == ESP_TRANSPORT_OK) s_boot_khz = s_rec.khz;
}

// esp_restart() runs this on the task that asked for the restart. esp_hosted restarts the host from
// its SDIO tasks only when the bus failed (sdio_drv.c: "Host is resetting itself", "SDIO slave
// unresponsive", "Unrecoverable host sdio state"); every other restart comes from another task.
static void on_shutdown(void) {
    const char *t = pcTaskGetName(NULL);
    if (!t || (strcmp(t, "sdio_read") != 0 && strcmp(t, "sdio_write") != 0)) return;
    const nv_sdio_next_t n = nv_sdio_after_failure(nv_sdio_clock_khz(), nv_sd_trouble_age_ms(), nv_sdio_clock_card_blamed());
    if (n.blame_card) { s_blame = BLAME_MAGIC; s_blame_check = ~BLAME_MAGIC; return; }   // same clock again
    const uint32_t falls = (rec_ok() ? s_rec.falls : 0) + 1;
    rec_set(n.khz, falls);
}

void nv_sdio_clock_boot(bool may_restart) {
    if (esp_register_shutdown_handler(on_shutdown) != ESP_OK)
        NV_LOGE(TAG, "no shutdown handler slot: a bus failure will not lower the clock");
    if (nv_sdio_clock_card_blamed())
        NV_LOGW(TAG, "the bus to the C6 failed while the microSD card was failing too: same clock, card at 20 MHz");
    const uint32_t saved = nv_sdio_clock_saved();
    if (rec_ok()) {
        if (!s_boot_khz) {   // esp_hosted was up before the constructor ran: never seen, but no loop
            NV_LOGE(TAG, "could not apply %lu kHz: esp_hosted already configured", (unsigned long)s_rec.khz);
            return;
        }
        NV_LOGW(TAG, "bus to the C6 at %lu kHz instead of %lu (%lu bus failure(s) since power-on)",
                (unsigned long)s_boot_khz, (unsigned long)DEFAULT_KHZ, (unsigned long)s_rec.falls);
        if (saved != s_boot_khz) nv_config_set_int(KEY_KHZ, (int)s_boot_khz);
        return;
    }
    if (!saved) return;   // every board whose bus never failed
    if (!may_restart) {
        NV_LOGW(TAG, "saved clock %lu kHz applies from the next boot (image on probation)", (unsigned long)saved);
        return;
    }
    NV_LOGW(TAG, "this board needs the bus at %lu kHz: restarting once to apply it", (unsigned long)saved);
    rec_set(saved, 0);
    esp_restart();
}

uint32_t nv_sdio_clock_khz(void) { return s_boot_khz ? s_boot_khz : DEFAULT_KHZ; }
uint32_t nv_sdio_clock_default(void) { return DEFAULT_KHZ; }
uint32_t nv_sdio_clock_falls(void) { return rec_ok() ? s_rec.falls : 0; }

bool nv_sdio_clock_card_blamed(void) { return s_blame == BLAME_MAGIC && s_blame_check == ~BLAME_MAGIC; }

uint32_t nv_sdio_clock_saved(void) {
    const int v = nv_config_get_int(KEY_KHZ, 0);
    return v > 0 && khz_ok((uint32_t)v) ? (uint32_t)v : 0;
}

bool nv_sdio_clock_set(uint32_t khz) {
    if (khz == DEFAULT_KHZ) {
        nv_config_set_int(KEY_KHZ, 0);
        s_rec.magic = 0;
        return true;
    }
    if (!khz_ok(khz)) return false;
    nv_config_set_int(KEY_KHZ, (int)khz);
    rec_set(khz, rec_ok() ? s_rec.falls : 0);
    return true;
}
