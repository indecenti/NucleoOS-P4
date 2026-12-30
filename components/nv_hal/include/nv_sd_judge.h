// nv_sd_judge — is this microSD card healthy? The pure part of nv_sd's hot-plug monitor, host-tested in
// tests/host/unit/test_sdbus.cpp.
//
// The card (slot 0) and the ESP32-C6 (slot 1, Wi-Fi) share one SDMMC controller, one request lock and one
// FIFO reset: a card that stalls holds up the C6 as well, and esp_hosted answers a stalled bus by restarting
// the board (issue #3). So a card that keeps failing is worth telling the user about, and worth disturbing
// less. Judged unreliable when, within 10 minutes, the SAME card (CID serial)
//   - drops out and is back within seconds 3 times (nobody pulls and reinserts a card that fast, that often:
//     slower returns are a person swapping the card, counted but not held against it), or
//   - misses a status ping and answers the next one 5 times.
// Another card starts its own history; the verdict lasts until then, or until the board restarts.
//
// Not thread-safe: nv_sd.cpp calls it under a spinlock. Times are uptime in seconds.
#pragma once
#include <cstdint>
#include <cstring>
#include "nv_sd.h"   // nv_sd_health_t

struct NvSdJudge {
    static constexpr uint32_t kWindowS     = 10 * 60;
    static constexpr uint32_t kQuickBackS  = 5;       // back this soon after being lost = a bad contact or card
    static constexpr int      kReturns     = 3;
    static constexpr int      kBlips       = 5;
    static constexpr uint32_t kPollMs      = 1500;    // hot-plug poll
    static constexpr uint32_t kPollBadMs   = 10000;   // ...while a card judged unreliable is out

    nv_sd_health_t h = {};

    // A card was mounted. True when this makes it unreliable (say so once).
    bool mounted(uint32_t serial, uint32_t now_s) {
        const bool back = lost_ && serial == h.serial;
        const bool quick = back && now_s - h.last_drop_s <= kQuickBackS;
        lost_ = false;
        if (!known_ || serial != h.serial) {
            const uint32_t mounts = h.mounts;
            *this = NvSdJudge();
            h.mounts = mounts;
            h.serial = serial;
            known_ = true;
        }
        h.mounts++;
        if (back) h.returns++;
        if (quick) gentle_ = true;
        return quick && hit(ret_at_, kReturns, ret_i_, now_s);
    }
    // The mounted card stopped answering and was unmounted (an eject is not a loss: don't call this).
    void lost(uint32_t now_s) {
        h.drops++;
        h.last_drop_s = now_s;
        lost_ = true;
    }
    // One missed ping, then an answer. True when this makes the card unreliable.
    bool blip(uint32_t now_s) {
        h.blips++;
        return hit(blip_at_, kBlips, blip_i_, now_s);
    }
    // It fell out and came straight back: mount it at 20 MHz from now on.
    bool gentle() const { return gentle_; }
    // How long the monitor waits before it looks for a card again. Probing a dead card also occupies the
    // controller the C6 needs, so a card known to be bad is asked less often.
    uint32_t retry_ms() const { return h.unreliable ? kPollBadMs : kPollMs; }

private:
    bool known_ = false, lost_ = false, gentle_ = false;
    uint32_t ret_at_[kReturns] = {}, blip_at_[kBlips] = {};   // rings of event times + 1 (0 = empty)
    uint8_t  ret_i_ = 0, blip_i_ = 0;

    bool hit(uint32_t *ring, int n, uint8_t &i, uint32_t now_s) {
        ring[i] = now_s + 1;
        i = (uint8_t)((i + 1) % n);
        for (int k = 0; k < n; k++)
            if (!ring[k] || now_s + 1 - ring[k] > kWindowS) return false;
        if (h.unreliable) return false;   // already said
        h.unreliable = true;
        return true;
    }
};
