// Unit tests for the microSD / ESP32-C6 shared bus decisions: nv_sd_judge.h (when a card counts as
// unreliable, how the monitor treats it) and nv_sdio_policy.h (what a failure of the bus to the C6 does).
#include "check.h"
#include "nv_sd_judge.h"
#include "nv_sdio_policy.h"

// A card that falls out and is back `gap` seconds later. Returns the verdict of the remount.
static bool fall(NvSdJudge &j, uint32_t t, uint32_t gap, uint32_t serial = 7) {
    j.lost(t);
    return j.mounted(serial, t + gap);
}

static void test_healthy() {
    NvSdJudge j;
    CHECK(!j.mounted(7, 1) && !j.h.unreliable && !j.gentle() && j.retry_ms() == NvSdJudge::kPollMs);
    CHECK(j.h.mounts == 1 && j.h.serial == 7 && j.h.returns == 0);
    // ejected and put back (no loss reported): not a return
    for (int i = 0; i < 10; i++) CHECK(!j.mounted(7, 10 + i));
    CHECK(j.h.returns == 0 && j.h.mounts == 11 && !j.gentle());
}

static void test_flaky_contact() {
    NvSdJudge j;
    j.mounted(7, 1);
    CHECK(!fall(j, 100, 2) && j.gentle() && !j.h.unreliable);   // first time: only slower from now on
    CHECK(!fall(j, 200, 2));
    CHECK(fall(j, 300, 2));                                     // third within ten minutes: said now...
    CHECK(j.h.unreliable && j.retry_ms() == NvSdJudge::kPollBadMs);
    CHECK(!fall(j, 310, 2) && !fall(j, 320, 2));                // ...and once
    CHECK(j.h.drops == 5 && j.h.returns == 5 && j.h.last_drop_s == 320);
}

static void test_person_swapping() {
    NvSdJudge j;   // someone copying files: out for ten seconds or more, many times
    j.mounted(7, 1);
    for (uint32_t t = 20; t < 600; t += 40) CHECK(!fall(j, t, 10));
    CHECK(j.h.returns == 15 && !j.h.unreliable && !j.gentle());
}

static void test_window() {
    NvSdJudge j;
    j.mounted(7, 1);
    // one fall every six minutes never has three in ten
    for (uint32_t t = 100; t < 100 + 20 * 360; t += 360) CHECK(!fall(j, t, 1));
    CHECK(!j.h.unreliable);
    NvSdJudge b;
    b.mounted(7, 0);
    for (uint32_t t = 0; t < 4; t++) CHECK(!b.blip(t));   // from uptime 0: an empty slot is not an event at 0
    CHECK(b.blip(4) && !b.blip(5) && b.h.blips == 6);
    NvSdJudge c;
    c.mounted(7, 0);
    for (uint32_t t = 0; t < 40; t++) CHECK(!c.blip(t * 151));   // five in 604 s: just outside
}

static void test_other_card() {
    NvSdJudge j;
    j.mounted(7, 1);
    fall(j, 10, 1); fall(j, 20, 1); fall(j, 30, 1);
    CHECK(j.h.unreliable);
    j.lost(40);
    CHECK(!j.mounted(8, 41));   // a new card: clean slate, full speed, only the mount count goes on
    CHECK(!j.h.unreliable && !j.gentle() && j.h.drops == 0 && j.h.returns == 0 && j.h.mounts == 5);
    CHECK(j.retry_ms() == NvSdJudge::kPollMs);
    CHECK(!fall(j, 50, 1, 8) && !fall(j, 60, 1, 8) && fall(j, 70, 1, 8));   // judged on its own events
    NvSdJudge z;   // cheap cards report serial 0: the first one is still a new card
    CHECK(!z.mounted(0, 1) && !fall(z, 5, 1, 0) && z.h.returns == 1);
}

static void test_clock() {
    const uint32_t never = 0xFFFFFFFFu;
    // no trouble with the card: 40 -> 20 -> 10 -> 10, as before this policy
    nv_sdio_next_t n = nv_sdio_after_failure(40000, never, false);
    CHECK(n.khz == 20000 && !n.blame_card);
    CHECK(nv_sdio_after_failure(20000, never, false).khz == 10000);
    CHECK(nv_sdio_after_failure(10000, never, false).khz == 10000);
    // the card failing at the same moment: same clock, once
    n = nv_sdio_after_failure(40000, 0, false);
    CHECK(n.khz == 40000 && n.blame_card);
    n = nv_sdio_after_failure(40000, 0, true);
    CHECK(n.khz == 20000 && !n.blame_card);
    CHECK(nv_sdio_after_failure(20000, 500, false).khz == 20000);
    // trouble long ago is not the cause
    CHECK(nv_sdio_after_failure(40000, NV_SDIO_CARD_RECENT_MS, false).blame_card);
    CHECK(!nv_sdio_after_failure(40000, NV_SDIO_CARD_RECENT_MS + 1, false).blame_card);
    // however the card behaves, a bus that keeps failing is at 10 MHz after at most three restarts
    for (int mask = 0; mask < 8; mask++) {
        uint32_t khz = 40000; bool blamed = false;
        for (int k = 0; k < 3; k++) {
            const nv_sdio_next_t x = nv_sdio_after_failure(khz, mask >> k & 1 ? 0 : never, blamed);
            khz = x.khz; blamed = blamed || x.blame_card;
        }
        CHECK(khz == 10000);
    }
}

int main() {
    test_healthy();
    test_flaky_contact();
    test_person_swapping();
    test_window();
    test_other_card();
    test_clock();
    return TEST_DONE("sdbus");
}
