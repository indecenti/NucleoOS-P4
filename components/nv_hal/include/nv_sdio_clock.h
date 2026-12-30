// nv_sdio_clock — clock of the SDIO bus between the P4 and the ESP32-C6 (Wi-Fi + Bluetooth).
//
// esp_hosted runs the bus at CONFIG_ESP_HOSTED_SDIO_CLOCK_FREQ_KHZ (40 MHz). On some boards that is
// past what the traces hold: reads fail their CRC (0x109), then a register read times out (0x107) and
// esp_hosted restarts the P4 ("Host is resetting itself") — seen as a random crash, only with Wi-Fi on
// (issue #6). Here such a board steps down to 20 MHz, then 10 MHz, by itself, and keeps that clock;
// a board whose bus never fails runs exactly as before (nothing is configured, nothing restarts).
//
//   1. A restart started by esp_hosted's own SDIO tasks ("sdio_read"/"sdio_write") is a bus failure:
//      a shutdown handler leaves the next lower clock in RTC memory, which survives the restart.
//   2. A constructor that runs before esp_hosted's (priority constructors run first on RISC-V) hands
//      that clock to esp_hosted_sdio_set_config(); nv_sdio_clock_boot() then saves it in NVS.
//   3. After a power cut the RTC memory is gone: nv_sdio_clock_boot() finds the clock in NVS and
//      restarts once, early, to apply it (never while a fresh image is on probation).
//   4. The microSD card shares the controller: a failure that comes while the card is failing too leaves the
//      clock alone, once per power-on, and the card is mounted at 20 MHz instead (nv_sdio_policy.h).
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Right after nv_config_init(). may_restart: false while a fresh image is on probation (its state
// must not see an extra restart); the saved clock is then applied from the next boot on.
void nv_sdio_clock_boot(bool may_restart);

uint32_t nv_sdio_clock_khz(void);       // clock of this boot
uint32_t nv_sdio_clock_default(void);   // the build's clock (40000)
uint32_t nv_sdio_clock_saved(void);     // clock saved for the next boots (0 = the build's)
uint32_t nv_sdio_clock_falls(void);     // bus failures since the last power-on

bool nv_sdio_clock_card_blamed(void);   // point 4 happened since the last power-on

// Choose the clock from the next boot on: the build's clock (also clears the saved one), 20000 or
// 10000 kHz. False for any other value.
bool nv_sdio_clock_set(uint32_t khz);

#ifdef __cplusplus
}
#endif
