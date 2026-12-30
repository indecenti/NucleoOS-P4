// nv_sdio_policy — what a failure of the bus to the C6 leads to (pure; tests/host/unit/test_sdbus.cpp).
//
// The clock steps down 40 -> 20 -> 10 MHz (issue #6), except once per power-on when the microSD card was
// failing at the same moment: the two share the SDMMC controller, so the card may have stalled the C6's bus
// and a slower clock would cost Wi-Fi speed for good without curing anything. That time the clock stays and
// the card is mounted at 20 MHz after the restart. Only once: if it happens again the clock steps down as
// always, so a wrong guess costs one restart and a board that needs the lower clock still gets it.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define NV_SDIO_CARD_RECENT_MS 10000u   // the card failed this recently = "at the same moment"

typedef struct {
    uint32_t khz;       // clock for the next boot
    bool     blame_card;
} nv_sdio_next_t;

static inline nv_sdio_next_t nv_sdio_after_failure(uint32_t khz_now, uint32_t card_trouble_age_ms, bool blamed_before) {
    nv_sdio_next_t n;
    n.blame_card = !blamed_before && card_trouble_age_ms <= NV_SDIO_CARD_RECENT_MS;
    n.khz = n.blame_card ? khz_now : khz_now > 20000 ? 20000 : 10000;
    return n;
}
