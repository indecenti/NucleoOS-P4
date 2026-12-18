// NucleoOS Anima — boot entry.
// Kernel: log · event bus · service registry · memory broker (solo-mode).
// HAL: JD9165 display + GT911 touch + SD + audio + Wi-Fi/Ethernet + USB; then SystemUI, web, WASM.
#include <cstddef>
#include <cstdint>
#include <cstdio>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_chip_info.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "cJSON.h"

#include "nv_log.h"
#include "nv_crash.h"
#include "nv_irqwatch.h"
#include "nv_event_bus.h"
#include "nv_config.h"
#include "nv_time.h"
#include "nv_i18n.h"
#include "nv_theme.h"
#include "nv_service_mgr.h"
#include "system_services.h"
#include "nv_memory_broker.h"
#include "nv_hal.h"
#include "nv_rtc.h"
#include "nv_audio.h"
#include "nv_sd.h"
#include "nv_backup.h"
#include "nv_wifi.h"
#include "nv_sdio_clock.h"
#include "nv_eth.h"
#include "nv_ui.h"
#include "nv_icons.h"   // compressed launcher icons, inflated into PSRAM at boot
#include "nv_ime.h"   // USB-HID keyboard sink -> IME injection
#include "nv_notify.h"
#include "esp_lvgl_port.h"
#include "nv_apps.h"
#include "nv_anima_system.h"   // nv_anima_reminders_start
#include "nv_telemetry.h" // opt-in anonymous statistics (asked by the setup wizard)
#include "nv_ota.h"
#include "nv_appstore.h"
#include "nv_content.h"
#include "nv_dl.h"
#include "nv_keydeck.h"
#include "nv_mqtt.h"
#include "nv_web.h"
#include "nv_auth.h"
#include "nv_wasm.h"
#include "nv_tts.h"
#include "nv_usb.h"
#include "nv_usb_audio.h"
#include "nv_hid_host.h"
#include "nv_xinput.h"
#include "nv_bt.h"
#include "nv_usb_storage.h"
#include "nv_camera.h"

#include <cstring>

static const char *TAG = "boot";

// --- kernel event logger --------------------------------------------------------
// Runs on the PUBLISHER's task (the event bus dispatches synchronously), here the broker
// watchdog's PSRAM stack — keep it to logging only (no flash/NVS).
static void on_lowmem_evt(nv_event_t, const void *d, void *) {
    auto *free_int = static_cast<const size_t *>(d);
    NV_LOGW("evt", "LOW MEMORY event: %u KB free", static_cast<unsigned>(*free_int / 1024));
}

// cJSON allocates one node per value plus every key and string, each well under the 16 KB
// SPIRAM_MALLOC_ALWAYSINTERNAL threshold, so with the default hooks a parsed document lives in
// INTERNAL SRAM (the 150-app store catalog alone is ~200 KB of nodes). The store used to swap the
// hooks around each parse, which raced every other parser; install them once, before any component
// parses, for the whole system. free() releases either tier.
static void *cjson_psram_malloc(size_t n) {
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(n);
}

// Serial heartbeat: free heap by tier every 5 s. Runs on the esp_timer task so app_main can
// return and hand its 12 KB internal stack back to the heap (the main task is deleted on return).
static void heartbeat_cb(void *) {
    static uint32_t tick = 0;
    nv_irqwatch_poll();   // an interrupt storm that resolved before the watchdog: name its source
    NV_LOGI(TAG, "[hb %lu] free SRAM=%u KB (largest %u KB)  PSRAM=%u KB",
            static_cast<unsigned long>(tick++),
            static_cast<unsigned>(nv_mem_free_internal() / 1024),
            static_cast<unsigned>(nv_mem_largest_internal() / 1024),
            static_cast<unsigned>(nv_mem_free_psram() / 1024));
}

// Health probe for the OTA probation (nv_ota_set_ui_probe): the UI task answers within a second.
static bool ui_alive_probe(void) {
    if (!lvgl_port_lock(1000)) return false;
    lvgl_port_unlock();
    return true;
}

// A download (nv_dl, whoever asked) finished or failed: one notification per download, and a tap opens
// the app that asked. The notification ring belongs to the LVGL thread: posted under the port lock.
static void dl_notify(const nv_dl_info_t *d)
{
    char msg[128], tag[16];
    const bool ok = d->state == NV_DL_DONE;
    snprintf(msg, sizeof msg, nv_tr(ok ? NV_STR_DL_DONE_FMT : NV_STR_DL_FAILED_FMT), d->title);
    snprintf(tag, sizeof tag, "dl-%u", (unsigned)d->id);
    nv_note_opts_t o = {};
    o.tag = tag;
    o.app = strcmp(d->owner, "shell") ? d->owner : nullptr;
    if (lvgl_port_lock(2000)) {
        nv_notify_post_ex(ok ? NV_NOTE_OK : NV_NOTE_WARN, nv_tr(NV_STR_DL_TITLE), msg, &o);
        lvgl_port_unlock();
    }
}

extern "C" void app_main(void) {
    nv_log_init();
    // Crash streak first: a boot that keeps dying anywhere below is counted, falls back to safe mode
    // after 3 crashes in a row and to recovery's safety copy after 5 (docs/OTA.md).
    nv_ota_early_boot();
    const bool safe = nv_ota_safe_mode();
    nv_irqwatch_init();   // CPU0 interrupt-storm sentinel + the report of one that reset the chip
    cJSON_Hooks json_hooks = { cjson_psram_malloc, free };
    cJSON_InitHooks(&json_hooks);   // every cJSON document in PSRAM (see cjson_psram_malloc)

    NV_LOGI(TAG, "========================================");
    NV_LOGI(TAG, "  NucleoOS Anima  -  ESP32-P4  -  Phase 1");
    NV_LOGI(TAG, "========================================");

    esp_chip_info_t chip;
    esp_chip_info(&chip);
    NV_LOGI(TAG, "chip: %d core(s), silicon rev v%d.%d",
            chip.cores, chip.revision / 100, chip.revision % 100);

    // Kernel core.
    nv_event_init();
    nv_event_subscribe(NV_EV_LOW_MEMORY, on_lowmem_evt, nullptr);
    nv_config_init();
    // SDIO clock to the C6: a board whose bus failed at 40 MHz keeps the lower clock it fell back to
    // (issue #6). Nothing happens on a board whose bus never failed. May restart once, right here.
    nv_sdio_clock_boot(nv_ota_confirmed());
    nv_sd_mount();    // early + non-fatal: settings restore reads the card before UI config is read
    nv_appstore_content_recover();   // finish a content folder swap a power cut interrupted (web, ANIMA)
    nv_appstore_security_init();     // app.aot runs natively only when the store signed those bytes
    nv_backup_init();  // if NVS was wiped, restore prefs from the SD backup; then auto-back-up
    nv_auth_init();    // paired web clients (after the restore, before a service checks a token)
    nv_i18n_init();    // load saved language before any UI string is resolved
    nv_theme_init();   // compose the active theme (mode/accent/font-scale) before any UI is built
    nv_service_mgr_init();
    nv_mem_broker_init();
    nv_icons_init();   // inflate the launcher/app icons into PSRAM before any UI references them
    // Opt-in statistics: counts this boot (reset reason, a landed update) only with consent. It
    // reads "last_ver" before nv_ui_start() moves it to this version, and so does the setup check:
    // no "last_ver" at all = a device that never booted NucleoOS (new, or factory reset).
    nv_telemetry_init();
    char boot_last_ver[36] = "";
    nv_config_get_str("last_ver", "", boot_last_ver, sizeof boot_last_ver);

    // OTA guard: a freshly installed image stays on probation until it has run 60 s with a live UI and
    // has reached the update server (or is plainly offline); one that dies or freezes first is rolled
    // back by recovery. Also reports what recovery did before this boot.
    nv_ota_init();

    // Network plumbing is created ONCE here, before any module can race for it: nv_wifi's worker
    // (radio auto-enable) and nv_eth_init used to call esp_netif_init/esp_event_loop_create_default
    // concurrently from two cores — both are unlocked check-then-act in IDF, so the loser could end
    // up with a second default event loop that never delivers Wi-Fi events.
    esp_netif_init();
    esp_event_loop_create_default();

    nv_wifi_init(); // Wi-Fi service (radio stays lazy until Settings enables it)
    nv_eth_init();  // wired Ethernet (IP101): plug & play, non-fatal without a cable/PHY
    nv_time_init(); // system clock: seed from build time + SNTP (auto-syncs once online)
    nv_telemetry_start(); // the day's report, once the clock is synced (only with consent)

    if (nv_hal_init()) {
        nv_ota_expect_ui();      // from here a fresh image must keep its UI alive to be confirmed
        nv_hal_backlight_set(nv_config_get_int("brightness", 90));  // restore saved brightness
        nv_rtc_sync();           // I2C bus is up now — seed clock from RX8130 + persist on sync
        // Safe mode (repeated crashes): only the UI, the network, the web console and updates. No
        // audio either: a brownout from the speaker is one of the ways a board keeps resetting.
        if (!safe) {
            nv_audio_init();     // ES8311 DAC over I2S (shares the I2C bus); applies saved volume
            nv_tts_init("en");   // OS-wide offline voice (voice packs on SD /sdcard/data/tts/<lang>)
        }
        nv_apps_register_all();  // populate the app registry (incl. WASM tiles) before the launcher
        nucleo_anima_set_net_mode(nv_config_get_int("anima.net", ANIMA_NET_HYBRID));   // ANIMA's network mode (native + web)
        nv_ui_start();           // SystemUI: status bar + launcher + shade + gestures
        nv_ota_set_ui_probe(ui_alive_probe);
        // First-boot setup wizard (language, Wi-Fi, time, PIN, statistics consent), or just the
        // consent question on a device that was already set up before it existed.
        if (!safe && lvgl_port_lock(2000)) {
            nv_setup_maybe_start(boot_last_ver[0] == 0);
            nv_anima_reminders_start();   // Calendar events ring at their time (toast + chime)
            nv_anima_handsfree_start();   // wake word -> ANIMA (off unless enabled in Settings)
            nv_anima_channels_start();    // Telegram bot (idle until paired in the web Settings)
            nv_apps_store_watch_start();  // store: notify when installed apps have updates
            lvgl_port_unlock();
        }
        if (!safe) {
            nv_keydeck_init();   // remote keyboard + telemetry (idles until Wi-Fi is up)
            nv_mqtt_init();      // Home Assistant over MQTT (off unless Settings > Home enables it)
        }
        nv_web_init();           // web console (idles until Wi-Fi is up; http://nucleov2.local)
        if (!safe) nv_bt_init(); // Bluetooth LE pads, if the user left Bluetooth on (C6 over esp_hosted)
        // One OTG-HS controller, two personalities. HOST (default): a USB speaker/soundbar on the
        // Type-C becomes the system output (nv_audio auto-routes). DEVICE: PC second-screen.
        // Flip with the terminal's `usb host|device` command; a reboot applies it.
        if (safe) {
            NV_LOGW(TAG, "safe mode: USB, Bluetooth, audio, ANIMA services and MQTT left off");
        } else if (nv_config_get_bool("usbhost", true)) {
            nv_usb_audio_init();  // UAC host: hot-plug USB audio on the OTG-HS Type-C
            nv_hid_host_init();    // + keyboard/mouse (on the port directly: see below)
            // + pendrives / card readers -> /usb0../usb6. Behind a hub only High-Speed devices
            // work (IDF has no Transaction Translator on the P4): readers/sticks yes, keyboards no.
            nv_usb_storage_init();
            nv_xinput_init();      // + Xbox 360 / One / Series pads (vendor protocol, not HID) -> nv_pad
        } else
            nv_usb_init();        // USB extend-screen device on the OTG-HS Type-C (PC second screen)
        // nv_hal can't call the IME directly (nv_ui depends on nv_hal) — wire it here. Outside
        // the USB-host branch: Bluetooth keyboards type through the same sink in device mode too.
        nv_hid_host_set_sink([](const char *s) { nv_ime_inject_text(s); },
                            [](int k) { nv_ime_inject_key((nv_ime_remote_key_t)k); });
        nv_hid_host_set_mouse_prefs(nv_config_get_int("m_speed", 100), nv_config_get_int("m_wheel", 3),
                                    nv_config_get_bool("m_inv", false), nv_config_get_bool("m_left", false));
        // Physical keyboard layout: "kblayout" (0 US, 1 IT) once chosen, else follow the UI language.
        {
            const int kl = nv_config_get_int("kblayout", -1);
            nv_hid_host_set_layout(kl >= 0 ? (nv_hid_kbd_layout_t)kl
                                  : nv_i18n_get_lang() == NV_LANG_IT ? NV_HID_KBD_IT : NV_HID_KBD_US);
        }

        // Surface a previous-boot crash (core dump found in flash): warn notification + details
        // in Diagnostics. Posting UI from app_main requires the LVGL lock (keydeck pattern).
        // Once per crash: the dump stays in flash (Diagnostics, /api/crash) until erased, and used to
        // re-announce the same old crash on every boot. Remember which one was already reported.
        nv_crash_last_restart(nullptr);   // logs who asked for the restart, when this boot follows one
        nv_crash_info_t ci;
        if (nv_crash_get(&ci)) {
            char id[48], seen[48];
            snprintf(id, sizeof id, "%.16s@%08lx", ci.elf_sha, (unsigned long)ci.pc);
            nv_config_get_str("crash_seen", "", seen, sizeof seen);
            if (strcmp(id, seen) != 0 && lvgl_port_lock(2000)) {
                char m[96];
                snprintf(m, sizeof m, nv_tr(NV_STR_CRASH_NOTIF_FMT), ci.task, (unsigned)ci.pc);
                nv_notify_post(NV_NOTE_WARN, "System", m);
                lvgl_port_unlock();
                nv_config_set_str("crash_seen", id);
            }
        }
        if (!safe && nv_config_get_bool("chime", true))
            nv_audio_chime();    // brief startup confirmation tone (silent without a speaker)

        // Camera bring-up is confirmed working (continuous capture verified on HW). The boot
        // self-test is off by default now; set "cam_selftest"=true to re-run the continuity probe.
        if (!safe && nv_config_get_bool("cam_selftest", false)) {
            if (nv_camera_start()) {
                vTaskDelay(pdMS_TO_TICKS(1000));
                unsigned f1 = (unsigned)nv_camera_frames();
                vTaskDelay(pdMS_TO_TICKS(2000));
                unsigned f2 = (unsigned)nv_camera_frames();
                NV_LOGI(TAG, "CAM self-test: %u frames @1s, %u @3s (%s)",
                        f1, f2, (f2 > f1 + 5) ? "CONTINUOUS" : "STALLED");
                nv_camera_stop();
            }
        }

        // WASM runtime self-test (exported-function call + host-import path): opt-in via
        // "wasm_selftest"=true — it instantiates two modules on every boot for a log line only.
        if (!safe && nv_config_get_bool("wasm_selftest", false)) {
            int wr = 0; char werr[128] = "";
            if (nv_wasm_run_demo(7, 5, &wr, werr, sizeof werr))
                NV_LOGI(TAG, "WASM self-test OK: 7+5=%d", wr);
            else
                NV_LOGE(TAG, "WASM self-test failed: %s", werr);
            werr[0] = '\0';
            if (!nv_wasm_run_app(werr, sizeof werr))
                NV_LOGE(TAG, "WASM host-import self-test failed: %s", werr);
        }
    } else {
        NV_LOGE(TAG, "HAL init failed — running headless");
    }

    // Updates and the app store moved from the dev PC to GitHub Pages (1.1.108). A saved URL equal
    // to the old compiled-in LAN default was never a choice (Settings saves whatever the field
    // showed), so it goes once and the new default applies. Once only: a local server typed in
    // later for tests stays.
    if (nv_config_get_int("dist_v", 0) < 2) {
        // The old defaults were a LAN address with these exact ports and paths.
        auto old_lan_default = [](const char *u, const char *tail) {
            const size_t t = strlen(tail), n = strlen(u);
            return !strncmp(u, "http://192.168.", 15) && n > t && !strcmp(u + n - t, tail);
        };
        char u[256];
        nv_config_get_str("ota_url", "", u, sizeof(u));
        if (old_lan_default(u, ":8080/manifest.json")) nv_config_set_str("ota_url", "");
        nv_config_get_str("store_url", "", u, sizeof(u));
        if (old_lan_default(u, ":8090")) nv_config_set_str("store_url", "");
        nv_config_set_int("dist_v", 2);
    }

    // Hands-free OTA: on boot, auto-check the saved manifest URL and self-update if a new build is
    // offered (runs on its own task; waits for Wi-Fi). Enabled by default; "ota_auto"=false opts out.
    if (nv_config_get_bool("ota_auto", true)) {
        char ota_url[256];
        nv_ota_get_url(ota_url, sizeof(ota_url));
        nv_ota_boot_autoupdate(ota_url);
    }
    // While running, a newer release is announced (notification + Settings → Update), never
    // installed on its own — also with "ota_auto" off.
    nv_ota_watch_start();
    // Store apps the OS relies on (Terminal: Lua, JavaScript, SQLite) come back on their own when
    // missing from the card; the task ends once they are all there.
    if (!safe) {
        nv_appstore_system_start();
        nv_content_start();            // the SD content the OS needs (web companion, ANIMA data): queue + updates
        nv_dl_set_hook(dl_notify);
        nv_dl_start();                 // the system downloader (ABI 18, shell `dl`): resumes its queue
        nv_anima_store_hook_start();   // a knowledge pack installed from the store reaches ANIMA at once
    }

    // What System Monitor > Services and `ps` list: only what this boot actually started.
    system_services_register(safe, nv_config_get_bool("usbhost", true));

    NV_LOGI(TAG, "boot complete");

    // Periodic heartbeat on the esp_timer task; app_main returns so the main task (12 KB of
    // internal SRAM) is freed instead of idling forever in a delay loop.
    esp_timer_create_args_t hb = {};
    hb.callback = heartbeat_cb;
    hb.name = "nv_hb";
    esp_timer_handle_t hb_timer = nullptr;
    if (esp_timer_create(&hb, &hb_timer) == ESP_OK)
        esp_timer_start_periodic(hb_timer, 5000ULL * 1000ULL);
    heartbeat_cb(nullptr);
}
