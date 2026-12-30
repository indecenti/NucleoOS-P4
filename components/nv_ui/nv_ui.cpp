// nv_ui — SystemUI only: app registry, shared widget kit, app-host API, status bar,
// icon launcher (driven by the registry), notification shade, and gestures.
// Contains NO app-specific code — apps live in the nv_apps component and self-register.
#include <atomic>
#include <string.h>
#include <stdlib.h>   // strdup / free — async app-open request duplication

#include "nv_media.h"     // media keys: play / pause
#include "nv_capture.h"   // the screenshot tool (PrtSc, Win+Shift+S, shade button)
#include "nv_ui.h"
#include "nv_app.h"
#include "nv_icons.h"      // nv_icon_wasm — used to keep WASM apps out of the smart dock
#include "nv_ui_kit.h"
#include "nv_ui_host.h"
#include "nv_ime.h"
#include "nv_gesture.h"
#include "nv_notify.h"
#include "nv_open.h"       // file intents: Back-to-caller, sheet dismissal on close / refresh

#include "esp_timer.h"
#include "lvgl.h"
#include "lvgl_private.h"  // lv_image_decoder_dsc_t full type (wallpaper one-shot decode)
#include "esp_lvgl_port.h"

#include "nv_log.h"
#include "nv_memory_broker.h"
#include "nv_mem_attr.h"   // NV_PSRAM_BSS: cold launcher tables out of internal SRAM
#include "nv_bgwork.h"     // Recents thumbnail SD write runs off the LVGL thread
#include "nv_telemetry.h"  // opt-in usage counts: launches + minutes per app
#include "nv_config.h"
#include "nv_seclog.h"      // lock screen: lockout after wrong PINs
#include "nv_time.h"
#include "nv_hal.h"
#include "nv_hid_host.h"  // physical keyboard hook (wake, lock PIN, shortcuts, navigation)
#include "nv_ui_select.h"
#include "nv_ui_focus.h"   // keyboard focus engine
#include "nv_ui_internal.h" // classic desktop shell seam
#include "nv_usb.h"
#include "nv_wifi.h"
#include "nv_audio.h"
#include "nv_sd.h"
#include "nv_usb_storage.h"
#include "nv_time.h"
#include "nv_i18n.h"
#include "nv_event_bus.h"
#include "nv_fonts.h"
#include "nv_theme.h"
#include "nv_auth.h"   // web pairing prompt

#include "esp_app_desc.h"  // running-firmware version (post-update boot notification)
#include "nv_ota.h"        // newer firmware on offer -> pre-update notification
#include "nv_ss.h"         // async UI requests take the panel back from a live Second Screen session
#include "esp_heap_caps.h" // 64B-aligned PSRAM wallpaper buffers (PPA cache-line requirement)
#include "esp_memory_utils.h"  // esp_ptr_in_drom: flash-resident icons get a PSRAM mirror
#include "driver/ppa.h"
#include "driver/jpeg_decode.h"   // wallpaper: hardware JPEG decode
#include "nv_2d.h"    // hardware rotate of the cached wallpaper (portrait variant)
#include <sys/stat.h>      // wallpaper file presence probe

#include <cstdio>   // snprintf (launcher order persistence keys)
#include <cstdint>  // intptr_t (slot <-> user_data packing)
#include <cstdlib>  // atoi (launcher order: folder tokens)
#include <atomic>
#include <cstring>  // strcmp (PIN compare)
#include "nv_2d.h"         // every PPA / JPEG job goes through the shared 2D-engine lock

static const char *TAG = "ui";

// ================================================================= app registry (public C)
namespace {
// The natives + up to NV_WASM_MAX_APPS (84) installed WASM tiles must fit: 32 once silently dropped
// the last natives when ~16 WASM apps were installed. kMaxEntries/kMaxPages (below) follow from
// this, and kMaxEntries * 32 must stay under the NVS order string (static_assert below).
constexpr int kMaxApps = 116;
NV_PSRAM_BSS const NvApp *g_apps[kMaxApps];   // PSRAM: internal RAM is budgeted
int g_app_n = 0;
void launcher_apps_changed(void);   // fwd: rebuilds the launcher once it exists (defined below)
}  // namespace

void nv_app_register(const NvApp *app) {
    if (!app) return;
    if (g_app_n >= kMaxApps) {
        NV_LOGE(TAG, "app registry full (%d): '%s' not registered", kMaxApps, app->id ? app->id : "?");
        return;
    }
    g_apps[g_app_n++] = app;
    launcher_apps_changed();   // registered while the OS runs (a store install): tile shows now
}
int nv_app_count(void) { return g_app_n; }
const NvApp *nv_app_at(int i) { return (i >= 0 && i < g_app_n) ? g_apps[i] : nullptr; }

// ================================================================= widget kit (public C)
lv_obj_t *nv_kit_scroll_column(lv_obj_t *parent) {
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, lv_pct(100), lv_pct(100));
    lv_obj_set_style_pad_all(c, NV_SP_4, 0);   // spacing scale: 16
    lv_obj_set_style_pad_row(c, NV_SP_3, 0);   // spacing scale: 12
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(c, LV_DIR_VER);
    // A slim auto-hiding scroll indicator so long pages read as scrollable (layer-free).
    lv_obj_set_scrollbar_mode(c, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_color(c, nv_theme_get()->text_dim, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(c, LV_OPA_40, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(c, 4, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(c, LV_RADIUS_CIRCLE, LV_PART_SCROLLBAR);
    return c;
}
void nv_kit_label_set(lv_obj_t *label, const char *text) {
    if (!label || !text) return;
    const char *cur = lv_label_get_text(label);
    if (!cur || strcmp(cur, text) != 0) lv_label_set_text(label, text);
}
void nv_kit_text_color(lv_obj_t *obj, lv_color_t c) {
    if (obj && !lv_color_eq(lv_obj_get_style_text_color(obj, LV_PART_MAIN), c))
        lv_obj_set_style_text_color(obj, c, 0);
}
void nv_kit_bg_color(lv_obj_t *obj, lv_color_t c) {
    if (obj && !lv_color_eq(lv_obj_get_style_bg_color(obj, LV_PART_MAIN), c))
        lv_obj_set_style_bg_color(obj, c, 0);
}
void nv_kit_border_color(lv_obj_t *obj, lv_color_t c) {
    if (obj && !lv_color_eq(lv_obj_get_style_border_color(obj, LV_PART_MAIN), c))
        lv_obj_set_style_border_color(obj, c, 0);
}
lv_obj_t *nv_kit_round_btn(lv_obj_t *parent, const char *sym, lv_event_cb_t cb, bool primary,
                           int size) {
    lv_obj_t *b = nv_kit_button(parent, sym, primary);
    lv_obj_set_size(b, size, size);
    lv_obj_set_style_radius(b, size / 2, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, nullptr);
    return b;
}
void nv_kit_fmt_ms(char *buf, size_t n, int ms) {
    if (ms < 0) ms = 0;
    lv_snprintf(buf, n, "%d:%02d", ms / 60000, (ms / 1000) % 60);
}
lv_obj_t *nv_kit_eq_create(lv_obj_t *parent, lv_obj_t *bars[3], lv_color_t color) {
    lv_obj_t *eq = lv_obj_create(parent);
    lv_obj_remove_style_all(eq);
    lv_obj_set_size(eq, 34, 20);
    lv_obj_set_flex_flow(eq, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(eq, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(eq, 3, 0);
    lv_obj_clear_flag(eq, LV_OBJ_FLAG_SCROLLABLE);
    for (int k = 0; k < 3; k++) {
        bars[k] = lv_obj_create(eq);
        lv_obj_remove_style_all(bars[k]);
        lv_obj_set_size(bars[k], 5, 8);
        lv_obj_set_style_radius(bars[k], 2, 0);
        lv_obj_set_style_bg_opa(bars[k], LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(bars[k], color, 0);
    }
    return eq;
}
static void kit_eq_anim_cb(void *o, int32_t v) { lv_obj_set_height((lv_obj_t *)o, v); }
void nv_kit_eq_run(lv_obj_t *const bars[3], bool run) {
    static const uint32_t kPeriod[3] = {420, 560, 340};
    for (int i = 0; i < 3; i++) {
        if (!bars[i]) return;
        lv_anim_delete(bars[i], nullptr);
        if (run) {
            lv_anim_t a;
            lv_anim_init(&a);
            lv_anim_set_var(&a, bars[i]);
            lv_anim_set_exec_cb(&a, kit_eq_anim_cb);
            lv_anim_set_values(&a, 6, 18);
            lv_anim_set_duration(&a, kPeriod[i]);
            lv_anim_set_playback_duration(&a, kPeriod[i]);
            lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
            lv_anim_start(&a);
        } else {
            lv_obj_set_height(bars[i], 8);
        }
    }
}
int nv_kit_find_ci(const char *hay, const char *needle) {
    if (!needle || !needle[0]) return 0;
    if (!hay) return -1;
    // ASCII-only folding: bytes of a UTF-8 sequence (>= 0x80) never change, so they match exactly.
    auto lc = [](char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; };
    for (int i = 0; hay[i]; i++) {
        int k = 0;
        while (needle[k] && hay[i + k] && lc(hay[i + k]) == lc(needle[k])) k++;
        if (!needle[k]) return i;
    }
    return -1;
}
bool nv_kit_contains_ci(const char *hay, const char *needle) { return nv_kit_find_ci(hay, needle) >= 0; }
lv_obj_t *nv_kit_info(lv_obj_t *parent) {
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_width(l, lv_pct(100));
    lv_obj_set_style_text_color(l, nv_theme_get()->text, 0);  // primary body copy (was text_dim)
    return l;
}
lv_obj_t *nv_kit_row(lv_obj_t *parent, const char *label) {
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_min_height(r, 56, 0);   // >= 44px touch target, with breathing room
    lv_obj_set_style_bg_color(r, nv_theme_get()->surface, 0);
    lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
    // Layer-free tap feedback: rows made CLICKABLE (choice/nav rows) lift to surface2 when pressed;
    // static rows never enter the pressed state, so this is a no-op for them.
    lv_obj_set_style_bg_color(r, nv_theme_get()->surface2, LV_STATE_PRESSED);
    lv_obj_set_style_radius(r, NV_RAD_SM, 0);
    lv_obj_set_style_pad_all(r, NV_SP_4, 0);      // spacing scale: 16
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *l = lv_label_create(r);
    lv_label_set_text(l, label);
    lv_obj_set_style_text_color(l, nv_theme_get()->text, 0);
    return r;
}
// Shared themed button — consistent radius, >=44px target, layer-free pressed feedback.
lv_obj_t *nv_kit_button(lv_obj_t *parent, const char *label, bool primary) {
    const NvTheme *th = nv_theme_get();
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_style_min_height(b, NV_TOUCH_MIN, 0);
    lv_obj_set_style_min_width(b, NV_TOUCH_MIN, 0);
    lv_obj_set_style_radius(b, NV_RAD_SM, 0);
    lv_obj_set_style_pad_hor(b, NV_SP_4, 0);
    lv_obj_set_style_bg_color(b, primary ? th->primary : th->surface3, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_80, LV_STATE_PRESSED);   // press dip, no draw layer
    lv_obj_set_style_text_color(b, primary ? th->on_primary : th->text_strong, 0);
    // Grow the hit box a touch beyond the visual bounds so near-misses still register.
    // NucleoOS buttons are spaced >= NV_SP_3 apart, so 8px never overlaps a neighbour.
    lv_obj_set_ext_click_area(b, NV_SP_2);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, label);
    lv_obj_center(l);
    return b;
}
lv_obj_t *nv_kit_slider_row(lv_obj_t *col, const char *name, int value, int lo, int hi,
                            lv_event_cb_t cb) {
    lv_obj_t *s = lv_slider_create(nv_kit_row(col, name));
    // Fill the remaining row width responsively (was a fixed 320 that could clip long labels).
    lv_obj_set_flex_grow(s, 1);
    lv_obj_set_style_min_width(s, 200, 0);
    lv_obj_set_style_pad_all(s, 6, LV_PART_KNOB);   // enlarge the knob drag target
    lv_slider_set_range(s, lo, hi);
    lv_slider_set_value(s, value, LV_ANIM_OFF);
    lv_obj_add_event_cb(s, cb, LV_EVENT_VALUE_CHANGED, nullptr);
    return s;
}
lv_obj_t *nv_kit_switch_row(lv_obj_t *col, const char *name, bool on, lv_event_cb_t cb) {
    lv_obj_t *sw = lv_switch_create(nv_kit_row(col, name));
    if (on) lv_obj_add_state(sw, LV_STATE_CHECKED);
    lv_obj_add_event_cb(sw, cb, LV_EVENT_VALUE_CHANGED, nullptr);
    return sw;
}
lv_obj_t *nv_kit_textarea_ex(lv_obj_t *parent, const char *placeholder, bool one_line,
                             nv_ime_type_t type, nv_ime_return_t ret) {
    const NvTheme *th = nv_theme_get();
    lv_obj_t *ta = lv_textarea_create(parent);
    lv_textarea_set_one_line(ta, one_line);
    if (placeholder) lv_textarea_set_placeholder_text(ta, placeholder);
    lv_obj_set_style_bg_color(ta, th->surface, 0);
    lv_obj_set_style_bg_opa(ta, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(ta, th->surface2, 0);
    lv_obj_set_style_text_color(ta, th->text, 0);
    lv_obj_set_style_radius(ta, 12, 0);
    nv_ime_bind_ex(ta, type, ret);  // auto-shows the shared IME on tap, class-aware
    return ta;
}
lv_obj_t *nv_kit_textarea(lv_obj_t *parent, const char *placeholder, bool one_line) {
    return nv_kit_textarea_ex(parent, placeholder, one_line, NV_IME_TEXT, NV_IME_RET_DEFAULT);
}

// ================================================================= SystemUI internals
namespace {

constexpr int kStatusH = 34;
constexpr int kHeaderH = 44;
constexpr int kHomeInset = 24;   // reserved bottom band for the home pill + BOTTOM gesture strip

// ---- design scale (spacing / radius / touch) — snap literals onto one deliberate ladder ----
constexpr int kSp2      = 8;    // dense gaps
constexpr int kSp3      = 12;   // default gap
constexpr int kSp4      = 16;   // default padding
constexpr int kRadSm    = 12;   // rows, keys, buttons, textareas
constexpr int kRadMd    = 16;   // cards, tiles, chips
constexpr int kTouchMin = 44;   // minimum touch target (both axes)

// ---- notification shade ----
constexpr uint32_t kShadeMs = 240;  // slide + fade duration

// ---- launcher grid geometry — RUNTIME: recomputed per orientation in grid_compute().
// 6x3 landscape / 3x6 portrait; both are 18 slots per page, so the persisted order maps
// 1:1 across a rotation. Coordinates are strip-local (pages laid side by side).
constexpr int kTileW    = 136;               // transparent hit-box width
constexpr int kTileH    = 122;               // transparent hit-box height
constexpr int kIconY    = 0;                 // icon top within tile
constexpr int kLabelY   = 92;                // label top within tile (4px baseline gap)

struct GridGeom {
    int cols, rows;    // 6x3 landscape / 3x6 portrait
    int cellW, cellH;  // slot pitch
    int padL, padT;    // origin of the page-local slot 0
    int cap;           // slots per page (18 in both orientations)
};
GridGeom s_g;          // valid after grid_compute() (start of build_launcher)

// ---- drag / reorder / pages ----
constexpr uint32_t kSnapDurMs   = 200;   // relayout animation duration
constexpr int      kMaxPages    = 7;     // ceil((116 apps + 8 folders) / 18)
constexpr uint32_t kPageAnimMs  = 220;   // page slide duration
constexpr int      kEdgeFlipPx  = 28;    // finger-at-edge zone that flips the page mid-drag...
constexpr uint32_t kEdgeFlipMs  = 450;   // ...after this dwell
constexpr uint32_t kReorderDwellMs = 200;  // hover a NEW slot this long before neighbours reshuffle
                                           // — lets you settle onto a tile's centre to form a folder
                                           // instead of the target darting away (reorder was instant)

// ---- folders ----
constexpr int kMaxFolders = 8;
constexpr int kFolderCap  = 9;           // members per folder (fits the 3-wide overlay grid)
constexpr int kEntFolder  = 100;         // entry >= kEntFolder -> folder id (entry - kEntFolder)

// ---- smart dock (usage-ranked favorites pill) ----
constexpr int  kDockN    = 5;              // dock slots
constexpr int  kDockIcon = 56;             // rendered icon + tap cell size
constexpr int  kDockH    = 64;             // pill height
constexpr int  kDockMarg = 14;             // pill <-> screen-bottom gap
constexpr char kUsageKeyFmt[] = "lu_%.11s"; // launch counter per app id (NVS key <= 15 chars)

// ---- recents (recency-ordered task switcher; RAM-only, clears on reboot like Android) ----
constexpr int kRecentsN = 6;               // most-recent apps kept (fit on one screen, no scroll)
constexpr int kThumbW   = 176;             // card preview: PPA-downscaled RGB565 grabbed on exit
constexpr int kThumbH   = 104;             // ~panel aspect (1024:600); raw .bin on SD

// ---- order persistence (schema v3: app ids; v2 / v1 read once to migrate) ----
// v3 stores app IDS. v2 stored registry indices, and the registry order isn't stable across
// boots: the /sdcard/apps tiles sit between two groups of native apps, so installing or removing
// one shifted every native after them and a customized Home screen swapped icons at the next
// boot. One string per list also means one NVS entry chain and one commit, not one per slot.
constexpr char kOrdListKey[]    = "lo3";      // entries, "id,id,#2,id" ('#f' = folder f)
constexpr char kFolderListFmt[] = "lf3_%d";   // folder -> member ids "id,id" (absent/"" = free)
constexpr char kFolderNameFmt[] = "lgf%dnm";  // folder -> display name (string, since v2)
constexpr size_t kOrdBlobCap    = 4000;       // NVS string limit (bytes, NUL included)
constexpr char kOrdCountKey[]   = "lgn";      // LEGACY v2: entry count
constexpr char kOrdEntryFmt[]   = "lge%d";    // LEGACY v2: slot -> registry index / folder
constexpr char kFolderNFmt[]    = "lgf%dn";   // LEGACY v2: folder -> member count
constexpr char kFolderMemFmt[]  = "lgf%dm%d"; // LEGACY v2: folder, member -> registry index
constexpr char kOrderKeyFmt[]   = "lord%d";   // LEGACY v1 key

lv_obj_t *s_statusbar = nullptr;
lv_obj_t *s_clock = nullptr;
lv_obj_t *s_date  = nullptr;
lv_obj_t *s_wifi_ico = nullptr;     // status-bar Wi-Fi glyph (driven by qs_wifi config)
lv_obj_t *s_wifi_ssid = nullptr;    // connected SSID shown next to the glyph (hidden when not connected)
lv_obj_t *s_sd_ico = nullptr;       // status-bar SD glyph (visible only while a card is mounted)
lv_obj_t *s_usb_ico = nullptr;      // status-bar USB glyph (visible while a USB drive/card is mounted)
lv_obj_t *s_launcher = nullptr;
lv_obj_t *s_shade_scrim = nullptr;  // full-screen dim + tap-to-close catcher (screen child)
lv_obj_t *s_shade = nullptr;        // sliding panel (child of scrim)
bool      s_shade_open = false;     // single source of truth; blocks double-fire / stuck scrim
bool      s_shade_gesture_on = true; // false => the shade bezel/status swipe is ignored (video player)
lv_obj_t *s_bell        = nullptr;  // status-bar unread badge (bell + count; hidden at 0)
lv_obj_t *s_shade_clock = nullptr;  // shade hero clock — refreshed on every open (was stale)
lv_obj_t *s_shade_date  = nullptr;
lv_obj_t *s_notif_list  = nullptr;  // shade notification list (rebuilt via nv_notify listener)
lv_obj_t *s_notif_clear = nullptr;  // "Clear all" button (hidden while the list is empty)
bool      s_notif_dirty = false;   // list stale: a post/clear arrived while the shade was closed

void refresh_shade_clock(void) {
    if (!s_shade_clock) return;
    char hero[24];
    nv_time_format(hero, sizeof hero, nv_time_is_24h() ? "%H:%M" : "%I:%M %p");
    lv_label_set_text(s_shade_clock, hero);
    struct tm tmv;
    nv_time_now(&tmv);
    lv_label_set_text_fmt(s_shade_date, "%s %d %s", nv_i18n_wday_short(tmv.tm_wday), tmv.tm_mday,
                          nv_i18n_month_short(tmv.tm_mon));
}

void update_bell(void) {
    if (!s_bell) return;
    const int u = nv_notify_unread();
    if (u > 0) {
        lv_label_set_text_fmt(s_bell, LV_SYMBOL_BELL " %d", u);
        lv_obj_remove_flag(s_bell, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_bell, LV_OBJ_FLAG_HIDDEN);
    }
}

// Themed wallpaper: a subtle vertical gradient (canvas -> surface) behind the launcher and the
// lock screen. Layer-free (inline gradient fill — no shadow/transform, safe on the P4 sw
// renderer). A future SD image override slots in here. Re-applied on theme change.
void apply_wallpaper(lv_obj_t *o) {
    const NvTheme *th = nv_theme_get();
    lv_obj_set_style_bg_color(o, th->bg, 0);
    lv_obj_set_style_bg_grad_color(o, th->surface, 0);
    lv_obj_set_style_bg_grad_dir(o, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
}

// -------------------------------------------------------------- wallpaper (SD, decode-once)
// A user wallpaper at /sdcard/wallpaper.jpg (exactly panel-sized, 1024x600) is decoded ONCE
// into a 64-byte-aligned PSRAM buffer and blitted as a plain lv_image behind the page strip —
// LVGL never re-decodes it, so per-frame cost equals any static bitmap. The portrait variant
// is produced on demand by the P4 PPA (hardware rotate, blocking, ~ms — the driver handles
// cache sync for aligned buffers) and cached too: orientation toggles stay instant.
// Any failure (no SD, missing/undersized file, decoder error, OOM) falls back to the themed
// gradient silently — the wallpaper is strictly additive.
constexpr char kWallPath[]   = "/sdcard/wallpaper.jpg";
constexpr char kWallLvPath[] = "S:/sdcard/wallpaper.jpg";
// PPA rotation (counter-clockwise) used for the portrait variant. If the portrait wallpaper
// shows upside down on hardware, flip this to PPA_SRM_ROTATION_ANGLE_270 — nothing else moves.
constexpr ppa_srm_rotation_angle_t kWallPortraitAngle = PPA_SRM_ROTATION_ANGLE_90;

uint8_t       *s_wall_land = nullptr;   // panel-native (1024x600) RGB565, 64B-aligned PSRAM
uint8_t       *s_wall_port = nullptr;   // rotated 600x1024 variant (lazy, PPA-generated)
lv_image_dsc_t s_wall_dsc;              // src descriptor; re-pointed per orientation
bool           s_wall_failed = false;   // decode failed once -> stop retrying this boot

int wall_w(void) { return LV_HOR_RES > LV_VER_RES ? LV_HOR_RES : LV_VER_RES; }  // 1024
int wall_h(void) { return LV_HOR_RES > LV_VER_RES ? LV_VER_RES : LV_HOR_RES; }  // 600

// The wallpaper through the hardware JPEG decoder: whole image, RGB565, straight into PSRAM.
// (LVGL 9.5's software JPEG decoder works tile by tile and hands back no full buffer.)
bool wall_load_hw(size_t file_len) {
    const int W = wall_w(), H = wall_h();
    jpeg_decode_memory_alloc_cfg_t in_cfg = {};
    in_cfg.buffer_direction = JPEG_DEC_ALLOC_INPUT_BUFFER;
    size_t in_cap = 0;
    uint8_t *jpg = (uint8_t *)jpeg_alloc_decoder_mem((file_len + 63) & ~(size_t)63, &in_cfg, &in_cap);
    if (!jpg) return false;
    bool ok = false;
    FILE *f = fopen(kWallPath, "rb");
    if (f) {
        ok = fread(jpg, 1, file_len, f) == file_len;
        fclose(f);
    }
    jpeg_decode_picture_info_t info = {};
    ok = ok && jpeg_decoder_get_info(jpg, (uint32_t)file_len, &info) == ESP_OK &&
         (int)info.width == W && (int)info.height == H;
    jpeg_decoder_handle_t dec = nullptr;
    if (ok) {
        jpeg_decode_engine_cfg_t eng = {};
        eng.timeout_ms = 200;
        ok = jpeg_new_decoder_engine(&eng, &dec) == ESP_OK;
    }
    uint8_t *px = nullptr;
    if (ok) {
        jpeg_decode_memory_alloc_cfg_t out_cfg = {};
        out_cfg.buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER;
        size_t out_cap = 0;
        const size_t rows = ((size_t)H + 15) / 16 * 16;             // whole MCUs (4:2:0)
        px = (uint8_t *)jpeg_alloc_decoder_mem((size_t)W * rows * 2, &out_cfg, &out_cap);
        jpeg_decode_cfg_t cfg = {};
        cfg.output_format = JPEG_DECODE_OUT_FORMAT_RGB565;
        cfg.rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR;                // LVGL / panel byte order
        cfg.conv_std = JPEG_YUV_RGB_CONV_STD_BT601;
        uint32_t outsz = 0;
        ok = px && nv_2d_jpeg_decode(dec, &cfg, jpg, (uint32_t)file_len, px, (uint32_t)out_cap, &outsz) == ESP_OK;
        if (!ok && px) { free(px); px = nullptr; }
    }
    if (dec) jpeg_del_decoder_engine(dec);
    free(jpg);
    if (!ok) return false;
    s_wall_land = px;                                               // 1024-wide rows: tight
    NV_LOGI(TAG, "wallpaper: %dx%d decoded by the JPEG engine", W, H);
    return true;
}

bool wall_load_landscape(void) {
    if (s_wall_land) return true;
    if (s_wall_failed || !nv_sd_is_mounted()) return false;
    struct stat st;
    if (stat(kWallPath, &st) != 0) return false;   // no file: silent, retry on next rebuild
    if (wall_load_hw((size_t)st.st_size)) return true;

    lv_image_decoder_dsc_t dsc;
    if (lv_image_decoder_open(&dsc, kWallLvPath, nullptr) != LV_RESULT_OK) {
        NV_LOGW(TAG, "wallpaper: decoder open failed");
        s_wall_failed = true;
        return false;
    }
    const lv_draw_buf_t *db = dsc.decoded;
    const int W = wall_w(), H = wall_h();
    if (db && (int)db->header.w == W && (int)db->header.h == H &&
        db->header.cf == LV_COLOR_FORMAT_RGB565) {
        // Tight, cache-line-aligned PSRAM copy (the decoder's stride may be padded; the PPA
        // needs 64B alignment on both buffers).
        s_wall_land = (uint8_t *)heap_caps_aligned_calloc(64, 1, (size_t)W * H * 2,
                                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_wall_land) {
            const uint32_t src_stride = db->header.stride ? db->header.stride : (uint32_t)W * 2;
            for (int y = 0; y < H; y++)
                memcpy(s_wall_land + (size_t)y * W * 2,
                       (const uint8_t *)db->data + (size_t)y * src_stride, (size_t)W * 2);
            NV_LOGI(TAG, "wallpaper: cached %dx%d RGB565 in PSRAM", W, H);
        }
    } else {
        NV_LOGW(TAG, "wallpaper: need exactly %dx%d RGB565 jpg (got %ux%u cf=%d)",
                W, H, db ? (unsigned)db->header.w : 0, db ? (unsigned)db->header.h : 0,
                db ? (int)db->header.cf : -1);
        s_wall_failed = true;
    }
    lv_image_decoder_close(&dsc);
    return s_wall_land != nullptr;
}

bool wall_ensure_portrait(void) {
    if (s_wall_port) return true;
    if (!s_wall_land) return false;
    const int W = wall_w(), H = wall_h();
    s_wall_port = (uint8_t *)heap_caps_aligned_calloc(64, 1, (size_t)W * H * 2,
                                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_wall_port) return false;

    ppa_client_handle_t cl = nullptr;
    ppa_client_config_t ccfg = {};
    ccfg.oper_type = PPA_OPERATION_SRM;
    if (ppa_register_client(&ccfg, &cl) != ESP_OK) {
        heap_caps_free(s_wall_port);
        s_wall_port = nullptr;
        return false;
    }
    ppa_srm_oper_config_t op = {};
    op.in.buffer         = s_wall_land;
    op.in.pic_w          = W;
    op.in.pic_h          = H;
    op.in.block_w        = W;
    op.in.block_h        = H;
    op.in.srm_cm         = PPA_SRM_COLOR_MODE_RGB565;
    op.out.buffer        = s_wall_port;
    op.out.buffer_size   = (uint32_t)W * H * 2;
    op.out.pic_w         = H;                       // rotated: 600 x 1024
    op.out.pic_h         = W;
    op.out.srm_cm        = PPA_SRM_COLOR_MODE_RGB565;
    op.rotation_angle    = kWallPortraitAngle;
    op.scale_x           = 1.0f;
    op.scale_y           = 1.0f;
    op.mode              = PPA_TRANS_MODE_BLOCKING;
    const esp_err_t err = nv_2d_srm(cl, &op);
    ppa_unregister_client(cl);
    if (err != ESP_OK) {
        NV_LOGW(TAG, "wallpaper: PPA rotate failed (%d)", (int)err);
        heap_caps_free(s_wall_port);
        s_wall_port = nullptr;
    }
    return s_wall_port != nullptr;
}

// Called from build_launcher: adds the wallpaper image (if available for the current
// orientation) as the FIRST launcher child, so everything else draws above it.
void wall_attach(lv_obj_t *launcher) {
    if (!wall_load_landscape()) return;
    const bool portrait = LV_VER_RES > LV_HOR_RES;
    const uint8_t *buf = portrait ? (wall_ensure_portrait() ? s_wall_port : nullptr)
                                  : s_wall_land;
    if (!buf) return;
    s_wall_dsc = {};
    s_wall_dsc.header.magic  = LV_IMAGE_HEADER_MAGIC;
    s_wall_dsc.header.cf     = LV_COLOR_FORMAT_RGB565;
    s_wall_dsc.header.w      = LV_HOR_RES;
    s_wall_dsc.header.h      = LV_VER_RES;
    s_wall_dsc.header.stride = (uint32_t)LV_HOR_RES * 2;
    s_wall_dsc.data          = buf;
    s_wall_dsc.data_size     = (uint32_t)LV_HOR_RES * LV_VER_RES * 2;
    lv_obj_t *w = lv_image_create(launcher);
    lv_image_set_src(w, &s_wall_dsc);
    // Full-screen image on a status-bar-inset launcher: shift up so the visible part is the
    // image's lower region (the top kStatusH px sit under the status bar and are clipped).
    lv_obj_align(w, LV_ALIGN_TOP_MID, 0, -kStatusH);
    lv_obj_remove_flag(w, LV_OBJ_FLAG_CLICKABLE);
}

lv_obj_t *s_app = nullptr;          // current foreground app (solo-mode); NULL at home
lv_obj_t *s_app_title = nullptr;    // header title label (apps may retitle it)
lv_obj_t *s_app_content = nullptr;  // app content area (apps rebuild it for in-app nav)
lv_obj_t *s_app_hdr = nullptr;      // header bar (resized in place on display rotation)
lv_obj_t *s_app_pill = nullptr;     // home indicator (re-anchors itself; kept for symmetry)
bool      s_fullscreen = false;      // a game asked for the whole panel (no status bar / header / pill)
bool      s_classic = false;         // classic desktop shell on (nv_ui_classic.cpp): desktop + taskbar
bool      s_min = false;
bool      s_switching = false;
bool      s_building = false;        // an app's build() is running (open_app)       // close_app() leaves one app for another (it stays a task)             // classic: the open app is minimized (alive, plane hidden)
bool      s_cfg_classic = false;     // Settings: "ui_classic" (always classic)
bool      s_cfg_auto = false;        // Settings: "ui_cls_auto" (classic while mouse + keyboard)

// App window geometry for the active shell. Tablet: under the status bar, 44 px header, home-pill
// inset. Classic: from the top down to the taskbar, title bar, no inset.
int32_t app_top(void)       { return s_classic ? 0 : kStatusH; }
int32_t app_plane_h(void)   { return LV_VER_RES - (s_classic ? nvclassic::kTaskH : kStatusH); }
int32_t app_hdr_h(void)     { return s_classic ? nvclassic::kTitleH : kHeaderH; }
int32_t app_content_h(void) { return app_plane_h() - app_hdr_h() - (s_classic ? 0 : kHomeInset); }
void (*s_app_back)(void) = nullptr; // in-app back handler; NULL => Back closes the app
bool s_exit_locked = false;  // the setup wizard runs: bottom-edge Home / Recents do nothing
bool (*s_leave_guard)(void) = nullptr;   // the open app asks first before the user leaves it (nv_ui_set_leave_guard)
// The user is leaving the open app (gesture, Back, a key): true when its guard took over (it asks, and
// leaves by itself if confirmed). Only the user's own ways out pass here, never automation's.
bool leave_blocked(void) { return s_app && s_leave_guard && s_leave_guard(); }
nv_ui_key_cb s_app_key = nullptr;   // in-app key handler (nv_ui_set_key_handler); NULL = none
const NvApp *s_app_cur = nullptr;   // descriptor of the open app; NULL at home (for live re-render)

// The open app's screen generation (nv_ui_app_token): a new value on every build and teardown.
// Written on the LVGL thread, read by background jobs, hence atomic. Never 0.
std::atomic<uint32_t> s_app_token{1};
void app_token_bump(void) {
    uint32_t t = s_app_token.load(std::memory_order_relaxed) + 1;
    if (t == 0) t = 1;
    s_app_token.store(t, std::memory_order_release);
}

// Build the open app's content (open, rebuild): a fresh screen generation first. s_building is
// set for every build, a rebuild included: the classic desktop's windowed rule
// (nv_ui_app_fullscreen) reads it, and a rebuilt app must come back the way it opened.
bool s_rebuilding = false;   // the build in progress follows an NV_APP_REBUILD teardown
void app_build(const NvApp *a, bool rebuild = false) {
    app_token_bump();
    s_building = true;
    s_rebuilding = rebuild;
    a->build(s_app_content);
    s_rebuilding = false;
    s_building = false;
}

// The open app's content is about to be deleted or cleaned: its close hook runs while every widget
// is still alive, then the screen generation moves on so late background results are dropped.
// A hook that closes or rebuilds the app from inside itself is ignored (s_tearing): the teardown
// in progress already does it.
bool s_tearing = false;
void app_teardown(nv_app_teardown_t why) {
    if (s_app_cur && s_app_cur->close) {
        s_tearing = true;
        s_app_cur->close(why);
        s_tearing = false;
    }
    app_token_bump();
}

// Translated launcher/title label for an app: nv_tr(name_id) when set, else the English .name.
const char *app_label(const NvApp *a) {
    if (!a) return "";
    return a->name_id >= 0 ? nv_tr((nv_str_id_t)a->name_id) : a->name;
}

// Launcher icon for an app, served from PSRAM. The built-in icons are 80x80 ARGB8888 C arrays
// (25.6 KB each) in flash, read over a DIO 80 MHz bus through a 128 KB L2 cache shared with PSRAM.
// Every launcher redraw also streams the 1.2 MB wallpaper through that cache, so each frame of a
// page slide re-fetched ~460 KB of icon pixels from slow flash. A one-time copy into PSRAM (hex bus,
// 200 MHz) takes that off the frame. Icons already in RAM (WASM icons loaded from SD) pass through;
// on allocation failure the flash original is used.
constexpr int kIconMirrorN = kMaxApps + 8;
struct IconMirror { const lv_image_dsc_t *src; lv_image_dsc_t *dst; };
NV_PSRAM_BSS IconMirror s_icon_mirror[kIconMirrorN];   // LVGL thread only; lives for the boot

const lv_image_dsc_t *app_icon_orig(const NvApp *a) {
    const lv_image_dsc_t *src = a ? a->icon : nullptr;
    if (!src || !esp_ptr_in_drom(src) || !src->data || !src->data_size ||
        !esp_ptr_in_drom(src->data))
        return src;
    int free_i = -1;
    for (int i = 0; i < kIconMirrorN; i++) {
        if (s_icon_mirror[i].src == src) return s_icon_mirror[i].dst;
        if (!s_icon_mirror[i].src && free_i < 0) free_i = i;
    }
    if (free_i < 0) return src;
    auto *dsc = (lv_image_dsc_t *)heap_caps_malloc(sizeof(lv_image_dsc_t), MALLOC_CAP_SPIRAM);
    auto *px = (uint8_t *)heap_caps_aligned_alloc(64, src->data_size, MALLOC_CAP_SPIRAM);
    if (!dsc || !px) {
        heap_caps_free(dsc);
        heap_caps_free(px);
        return src;
    }
    memcpy(px, src->data, src->data_size);
    *dsc = *src;
    dsc->data = px;
    s_icon_mirror[free_i] = {src, dsc};
    return dsc;
}

// An app icon pre-shrunk to `size` px, cached in PSRAM. lv_image_set_scale() is a software
// transform redone on every redraw — the dock sits over the page strip, so its five scaled icons
// were re-transformed on every frame of a page slide (likewise folder minis and search rows). This
// area-averages once (alpha-weighted, so transparent edges don't bleed dark) and the result blits
// like any icon. Falls back to the full-size icon (callers keep their scale then) on any failure.
// ---- Themed icons (Settings > Display > Icons, "icon_pack"): 0 = the original icons, 1 = the
// originals toned to the accent, 2 = the "line" pack on the SD card (/sdcard/system/icons/line/
// <id>.argb, 80x80 white glyphs) coloured with the accent. Built-in apps only; store apps keep
// their own icon. Missing files fall back to the original. Everything lives in PSRAM.
constexpr int kThemedN = 32;
struct ThemedIcon { const NvApp *a; lv_image_dsc_t dsc; uint8_t *px; };
NV_PSRAM_BSS ThemedIcon s_themed[kThemedN];
NV_PSRAM_BSS int s_icon_mode;

const lv_image_dsc_t *app_icon_orig(const NvApp *a);   // fwd

const lv_image_dsc_t *themed_icon(const NvApp *a) {
    for (ThemedIcon &t : s_themed) if (t.a == a) return t.px ? &t.dsc : nullptr;
    ThemedIcon *slot = nullptr;
    for (ThemedIcon &t : s_themed) if (!t.a) { slot = &t; break; }
    if (!slot) return nullptr;
    slot->a = a;                                       // remembered even on failure (no retry storm)
    constexpr int kPx = 80;
    const size_t bytes = (size_t)kPx * kPx * 4;
    uint8_t *px = (uint8_t *)heap_caps_aligned_alloc(64, bytes, MALLOC_CAP_SPIRAM);
    if (!px) return nullptr;
    const lv_color_t c = nvclassic::icon_color();
    bool ok = false;
    if (s_icon_mode == 2) {                            // line pack: alpha from the file, colour ours
        char path[64];
        lv_snprintf(path, sizeof path, "/sdcard/system/icons/line/%s.argb", a->id);
        if (FILE *f = fopen(path, "rb")) {
            ok = fread(px, 1, bytes, f) == bytes;
            fclose(f);
        }
        for (size_t i = 0; ok && i < bytes; i += 4) { px[i] = c.blue; px[i + 1] = c.green; px[i + 2] = c.red; }
    } else {                                           // toned: keep the shape and shading
        const lv_image_dsc_t *o = app_icon_orig(a);
        ok = o && o->data && o->header.cf == LV_COLOR_FORMAT_ARGB8888 && o->header.w == kPx &&
             o->header.h == kPx;
        for (size_t i = 0; ok && i < bytes; i += 4) {
            const uint8_t *s = o->data + i;
            const int lum = (s[0] * 29 + s[1] * 150 + s[2] * 77) >> 8;           // B G R
            const int lc = 64 + lum * 191 / 255;                                   // keep detail
            px[i]     = (uint8_t)((s[0] * 2 + c.blue  * lc / 255 * 3) / 5);
            px[i + 1] = (uint8_t)((s[1] * 2 + c.green * lc / 255 * 3) / 5);
            px[i + 2] = (uint8_t)((s[2] * 2 + c.red   * lc / 255 * 3) / 5);
            px[i + 3] = s[3];
        }
    }
    if (!ok) { heap_caps_free(px); return nullptr; }
    slot->px = px;
    slot->dsc = {};
    slot->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    slot->dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
    slot->dsc.header.w = kPx;
    slot->dsc.header.h = kPx;
    slot->dsc.header.stride = kPx * 4;
    slot->dsc.data_size = bytes;
    slot->dsc.data = px;
    return &slot->dsc;
}

const lv_image_dsc_t *app_icon(const NvApp *a) {
    if (s_icon_mode && a && !a->user)
        if (const lv_image_dsc_t *t = themed_icon(a)) return t;
    return app_icon_orig(a);
}

// Every installed app can be in the Classic "All apps" list (150+ with the console games): past
// the 96 it had, icons came back null and the rows showed no icon. Entries are never evicted (an
// image widget may still show one), so the table is sized for all of them (12 B each, PSRAM).
constexpr int kIconScaledN = 256;
struct IconScaled { const lv_image_dsc_t *src; int size; lv_image_dsc_t *dst; };
NV_PSRAM_BSS IconScaled s_icon_scaled[kIconScaledN];

// Icon mode or colour changed: drop the themed and downscaled copies (rebuilt on next use).
void icons_reset(void) {
    s_icon_mode = nv_config_get_int("icon_pack", 0);
    for (ThemedIcon &t : s_themed) { if (t.px) { lv_image_cache_drop(&t.dsc); heap_caps_free(t.px); } t = {}; }
    for (IconScaled &c : s_icon_scaled) {
        if (c.dst) { lv_image_cache_drop(c.dst); heap_caps_free((void *)c.dst->data); heap_caps_free(c.dst); }
        c = {};
    }
}

const lv_image_dsc_t *icon_scaled(const NvApp *a, int size) {
    const lv_image_dsc_t *src = app_icon(a);
    if (!src || !src->data || src->header.cf != LV_COLOR_FORMAT_ARGB8888) return nullptr;
    const int sw = src->header.w, sh = src->header.h;
    if (size <= 0 || size >= sw || size >= sh) return nullptr;
    int free_i = -1;
    for (int i = 0; i < kIconScaledN; i++) {
        if (s_icon_scaled[i].src == src && s_icon_scaled[i].size == size) return s_icon_scaled[i].dst;
        if (!s_icon_scaled[i].src && free_i < 0) free_i = i;
    }
    if (free_i < 0) return nullptr;
    const uint32_t stride = (uint32_t)size * 4;
    auto *dsc = (lv_image_dsc_t *)heap_caps_calloc(1, sizeof(lv_image_dsc_t), MALLOC_CAP_SPIRAM);
    auto *px = (uint8_t *)heap_caps_aligned_alloc(64, stride * size, MALLOC_CAP_SPIRAM);
    if (!dsc || !px) {
        heap_caps_free(dsc);
        heap_caps_free(px);
        return nullptr;
    }
    const uint8_t *in = (const uint8_t *)src->data;
    const uint32_t in_stride = src->header.stride ? src->header.stride : (uint32_t)sw * 4;
    for (int dy = 0; dy < size; dy++) {
        const int y0 = dy * sh / size, y1 = LV_MAX(y0 + 1, ((dy + 1) * sh + size - 1) / size);
        for (int dx = 0; dx < size; dx++) {
            const int x0 = dx * sw / size, x1 = LV_MAX(x0 + 1, ((dx + 1) * sw + size - 1) / size);
            uint32_t sa = 0, sb = 0, sg = 0, sr = 0, n = 0;
            for (int y = y0; y < y1 && y < sh; y++) {
                const uint8_t *p = in + y * in_stride + x0 * 4;   // B G R A
                for (int x = x0; x < x1 && x < sw; x++, p += 4) {
                    sb += p[0] * p[3]; sg += p[1] * p[3]; sr += p[2] * p[3]; sa += p[3]; n++;
                }
            }
            uint8_t *o = px + dy * stride + dx * 4;
            o[0] = sa ? (uint8_t)(sb / sa) : 0;
            o[1] = sa ? (uint8_t)(sg / sa) : 0;
            o[2] = sa ? (uint8_t)(sr / sa) : 0;
            o[3] = n ? (uint8_t)(sa / n) : 0;
        }
    }
    dsc->header.magic  = LV_IMAGE_HEADER_MAGIC;
    dsc->header.cf     = LV_COLOR_FORMAT_ARGB8888;
    dsc->header.w      = (uint32_t)size;
    dsc->header.h      = (uint32_t)size;
    dsc->header.stride = stride;
    dsc->data_size     = stride * size;
    dsc->data          = px;
    s_icon_scaled[free_i] = {src, size, dsc};
    return dsc;
}

// Prewarm, in small steps at idle: the themed icons (an SD read each for the "line" pack) and, in the
// Classic shell, the 24 px copies the Start menu lists. Done lazily they were paid on the first
// launcher view or the first Start menu (hundreds of ms). One app per 30 ms tick on the LVGL thread
// (the image caches are not thread-safe), a few seconds after boot and after an icon-theme change.
lv_timer_t *s_prewarm;
int s_prewarm_i;
void icons_prewarm_tick(lv_timer_t *t) {
    if (s_prewarm_i >= nv_app_count()) { lv_timer_delete(t); s_prewarm = nullptr; return; }
    lv_timer_set_period(t, 30);
    const NvApp *a = nv_app_at(s_prewarm_i++);
    if (!a) return;
    app_icon(a);                                   // themed copy (no-op with the original icons)
    if (s_classic) icon_scaled(a, 24);             // Start menu rows
}
void icons_prewarm(uint32_t delay_ms) {
    s_prewarm_i = 0;
    if (!s_prewarm) s_prewarm = lv_timer_create(icons_prewarm_tick, delay_ms, nullptr);
    else { lv_timer_set_period(s_prewarm, delay_ms); lv_timer_reset(s_prewarm); }
}

// Show `a`'s icon at `size` px in `img`: the pre-shrunk copy when available, else the full icon
// with a draw-time scale (the old path).
void img_set_icon_sized(lv_obj_t *img, const NvApp *a, int size) {
    if (const lv_image_dsc_t *d = icon_scaled(a, size)) {
        lv_image_set_src(img, d);
        return;
    }
    lv_image_set_src(img, app_icon(a));
    const lv_image_dsc_t *full = app_icon(a);
    if (full && full->header.w) lv_image_set_scale(img, (uint32_t)(256 * size / (int)full->header.w));
}

// ---- launcher model + edit-mode state ----
// An ENTRY occupies one grid slot: an app (value = registry index) or a folder
// (value = kEntFolder + folder id). Folders hold app registry indices only — no nesting.
constexpr int kMaxEntries = kMaxApps + kMaxFolders;   // 124; fits within kMaxPages pages
static_assert(kMaxEntries <= kMaxPages * 18, "launcher entries must fit kMaxPages pages of 18");

struct Folder {
    char name[24];
    int  mem[kFolderCap];   // app registry indices
    int  n;                 // member count; 0 == free record
};
NV_PSRAM_BSS Folder s_folders[kMaxFolders];   // LVGL thread only

lv_obj_t *s_strip = nullptr;                  // wide slide plane: pages laid side by side
lv_obj_t *s_dots  = nullptr;                  // page indicator (one dot child per page)
NV_PSRAM_BSS lv_obj_t *s_tiles[kMaxEntries];  // tile obj per VISUAL slot; index == slot
NV_PSRAM_BSS int s_order[kMaxEntries];        // slot -> entry (the model)
int       s_tile_n             = 0;           // number of live entries
int       s_pages              = 1;           // page count (= ceil(s_tile_n / s_g.cap))
int       s_page               = 0;           // current page (kept across rebuilds, clamped)

bool      s_launcher_edit      = false;      // true while in edit/reorder mode
int       s_drag_slot          = -1;         // slot index of the tile being dragged, or -1
int       s_merge_slot         = -1;         // armed folder-merge target slot while dragging, or -1
uint32_t  s_edge_since         = 0;          // lv_tick when the drag entered an edge zone (0 = outside)
int       s_reorder_pending    = -1;         // slot the drag is dwelling over for a reorder, or -1
uint32_t  s_reorder_since      = 0;          // lv_tick when that dwell started (0 = none)

bool entry_is_folder(int e) { return e >= kEntFolder; }
Folder *entry_folder(int e) { return entry_is_folder(e) ? &s_folders[e - kEntFolder] : nullptr; }

void folder_open(int f);        // fwd: modal folder overlay (defined after the search overlay)
void rebuild_launcher(void);    // fwd: delete + rebuild the launcher subtree (defined below)
void dock_refresh(void);        // fwd: re-rank + rebuild the smart dock (defined below)
void usage_bump(const NvApp *a);           // fwd: launch counter (smart dock ranking)
void usage_schedule(void);                 // fwd: commit the queued counters (at home only)
void recents_push(const NvApp *a);         // fwd: recency-ordered task switcher (defined below)
uint8_t *thumb_slot(const char *id);       // fwd: Recents preview cache slot to fill (fixed slab)
void thumb_commit(const char *id, bool ok);  // fwd: that slot now holds a valid preview (or not)
void open_recents(void);                   // fwd: recents overlay (bottom-edge swipe at home)
void search_open(lv_event_t *);            // fwd: search overlay (swipe-down gesture opens it)
void search_close_deferred(void);          // fwd: dismiss the search overlay (Back / left-edge)
bool search_is_open(void);                 // fwd: true while the search overlay is up

// -------------------------------------------------------------- status bar
bool ui_asleep(void);   // fwd: panel blanked by screen sleep (defined with the sleep section)

void status_tick(lv_timer_t *) {
    if (ui_asleep()) return;   // panel blanked: nothing to redraw (state-change notices run on wake)
    // The 2D accelerator was retired (a PPA job never finished, nv_2d_srm): say so once, or the user
    // only sees videos and games stay black. The rotated display already draws on the CPU.
    static bool s_ppa_noted = false;
    if (!s_ppa_noted && !nv_2d_ppa_ok()) {
        s_ppa_noted = true;
        nv_notify_post(NV_NOTE_WARN, "NucleoOS", nv_tr(NV_STR_PPA_RETIRED));
    }
    char tbuf[24];
    nvui::clock_text(tbuf, sizeof(tbuf));
    nv_kit_label_set(s_clock, tbuf);
    if (s_date) {
        // Localized date: strftime's %a/%b are C-locale (English only), so build it from the
        // active language's calendar names instead.
        struct tm tmv;
        nv_time_now(&tmv);
        char dbuf[32];
        lv_snprintf(dbuf, sizeof dbuf, "%s %02d %s", nv_i18n_wday_short(tmv.tm_wday), tmv.tm_mday,
                    nv_i18n_month_short(tmv.tm_mon));
        nv_kit_label_set(s_date, dbuf);
    }
    // Right cluster: the Wi-Fi glyph reflects the real radio state (heap HUD removed — that debug
    // readout lives in Settings > Memory / Diagnostics now, not the always-on status bar).
    if (s_wifi_ico) {
        const nv_wifi_state_t st = nvui::wifi_state();
        // "Online" = associated with an IP AND the internet was actually reached (SNTP synced).
        // SNTP is a one-shot-per-connection sync, so this needs no continuous ping.
        const bool online = (st == NV_WIFI_CONNECTED) && nv_time_is_synced();

        // Glyph colour encodes connectivity, not raw signal: green = online (internet confirmed),
        // accent = linked but not yet online / scanning / connecting, red = failed, dim = off.
        const lv_color_t c = nvui::wifi_color(nv_theme_get(), st);
        nv_kit_text_color(s_wifi_ico, c);

        // SSID label next to the glyph: show the connected network name, hide it otherwise.
        if (s_wifi_ssid) {
            char ssid[33] = "";
            // Connected but the Wi-Fi lock was busy this second: keep what is shown. Hiding the name for
            // a tick reflowed the status bar twice (a flicker and two redraws of it).
            if (st == NV_WIFI_CONNECTED && nv_wifi_get_connected(ssid, sizeof(ssid), nullptr, 0, nullptr)) {
                nv_kit_label_set(s_wifi_ssid, ssid);
                nv_kit_text_color(s_wifi_ssid, c);
                if (lv_obj_has_flag(s_wifi_ssid, LV_OBJ_FLAG_HIDDEN)) lv_obj_remove_flag(s_wifi_ssid, LV_OBJ_FLAG_HIDDEN);
            } else if (st != NV_WIFI_CONNECTED && !lv_obj_has_flag(s_wifi_ssid, LV_OBJ_FLAG_HIDDEN)) {
                lv_obj_add_flag(s_wifi_ssid, LV_OBJ_FLAG_HIDDEN);
            }
        }

        // Feedback on state changes (runs on the LVGL thread -> safe to touch widgets/toasts).
        static int  s_last_wifi_st = -1;
        static bool s_last_online  = false;
        static int64_t s_fail_since = 0;           // a non-password failure, still being retried
        // Not found / link lost: the service retries by itself (at boot the AP is often not seen
        // on the first try). Say something only if it is still down a minute later.
        if (s_fail_since && st == NV_WIFI_CONNECTED) s_fail_since = 0;
        if (s_fail_since && esp_timer_get_time() - s_fail_since > 60 * 1000000LL) {
            s_fail_since = 0;
            nv_note_opts_t o = {};
            o.tag = "wifi";
            o.app = "settings";
            o.page = "network";
            nv_notify_post_ex(NV_NOTE_WARN, "Wi-Fi", nv_i18n_get_lang() == NV_LANG_IT
                              ? "Rete Wi-Fi non raggiungibile - riprovo automaticamente"
                              : "Wi-Fi network out of reach - retrying automatically", &o);
        }
        if ((int)st != s_last_wifi_st) {
            if (st == NV_WIFI_CONNECTED) {
                char ip[16] = "";
                nv_wifi_get_connected(nullptr, 0, ip, sizeof(ip), nullptr);
                char m[64];
                lv_snprintf(m, sizeof(m), "%s  -  IP %s", nv_tr(NV_STR_WIFI_CONNECTED), ip);
                // Quiet: the "online" toast right after says it; one "wifi" note in the shade,
                // replaced by the next connect / failure instead of piling up on every reconnect.
                nv_note_opts_t o = {};
                o.tag = "wifi";
                o.quiet = true;
                nv_notify_post_ex(NV_NOTE_OK, "Wi-Fi", m, &o);
            } else if (st == NV_WIFI_FAILED && !nv_wifi_last_fail_auth()) {
                if (!s_fail_since) s_fail_since = esp_timer_get_time();
            } else if (st == NV_WIFI_FAILED) {             // the password: say it now
                nv_note_opts_t o = {};
                o.tag = "wifi";
                o.app = "settings";
                o.page = "network";
                nv_notify_post_ex(NV_NOTE_WARN, "Wi-Fi", nv_tr(NV_STR_WIFI_FAILED), &o);
            }
            s_last_wifi_st = (int)st;
        }
        if (online != s_last_online) {
            if (online) nv_toast(NV_NOTE_OK, nv_tr(NV_STR_WIFI_ONLINE));  // transient only
            s_last_online = online;
        }
    }
    nvui::storage_icons(s_sd_ico, s_usb_ico);   // SD / USB glyphs only while mounted
}

// -------------------------------------------------------------- notification shade
// Object tree (Android-style):
//   s_shade_scrim (screen child; full-screen dim + tap-to-close; hidden when closed)
//   └─ s_shade    (panel; slides y from -height -> 0; child of scrim so raising/hiding
//                  the scrim moves the whole subtree at once)
//   nv_gesture TOP edge strip (centralized) owns the open/close bezel swipes
// s_shade_open is the single source of truth; both open/close are idempotent under it, and
// the scrim's HIDDEN flag is added ONLY by the close-completed callback so an interrupted
// animation can never leave a stuck, dead scrim.

void sync_qs_chips(void);  // fwd: defined with the quick-settings toggles below
void rebuild_notif_list(void);  // fwd: shade notification cards (defined below)

// ---- geometry --------------------------------------------------------------------------------
// The panel covers almost the whole screen, so notifications get real room instead of a sliver
// under a wall of chips. A dim band stays visible at the bottom: a tap-to-close target and a hint
// of what's underneath.
constexpr int kShadeGapBottom = 56;
constexpr int kQsD            = 56;   // round quick-toggle diameter (>= touch min)
constexpr int kHdrBtnD        = 44;   // header icon buttons
int32_t shade_height(void) { return LV_VER_RES - kShadeGapBottom; }

// Only the panel animates. The scrim dims at once and stays put: a fading full-screen scrim
// invalidated all 1024x600 px on every frame (launcher + wallpaper redrawn under an alpha blend),
// whereas a moving opaque panel over a static scrim only dirties the band the panel sweeps.
void shade_anim_y(void *var, int32_t v) { lv_obj_set_y((lv_obj_t *)var, v); }
void shade_closed_done(lv_anim_t *) {  // hide the scrim subtree only once the panel is gone
    if (s_shade_scrim) lv_obj_add_flag(s_shade_scrim, LV_OBJ_FLAG_HIDDEN);
    nv_gesture_set_edge_enabled(NV_GESTURE_EDGE_BOTTOM, true);   // parked while the shade was up
}
void shade_slide_to(int32_t y, uint32_t ms, lv_anim_path_cb_t path, lv_anim_completed_cb_t done) {
    lv_anim_delete(s_shade, shade_anim_y);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_shade);
    lv_anim_set_exec_cb(&a, shade_anim_y);
    lv_anim_set_values(&a, lv_obj_get_y(s_shade), y);
    lv_anim_set_duration(&a, ms);
    lv_anim_set_path_cb(&a, path);
    if (done) lv_anim_set_completed_cb(&a, done);
    lv_anim_start(&a);
}

void touch_claim(void);     // fwd: tap guard — this press is a drag, not a tap
void notif_list_fit(void);  // fwd: list scrolls only when its cards overflow (drag-to-close otherwise)

void open_shade(void) {
    if (!s_shade || s_shade_open) return;   // idempotent: no double-open
    s_shade_open = true;

    // Dismiss the keyboard so it can't sit over the shade, then raise the whole shade subtree
    // above the app plane AND the IME, and keep the catcher just under it.
    nv_ime_hide();
    refresh_shade_clock();                   // hero clock/date current at the moment of open
    sync_qs_chips();                         // re-read real state (Settings may have changed it)
    nv_notify_mark_read();                   // opening the shade clears the status-bar badge
    if (s_notif_dirty) rebuild_notif_list(); // posts that arrived while closed
    lv_obj_remove_flag(s_shade_scrim, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_shade_scrim);   // scrim (+ panel child) to top
    // The BOTTOM strip (swipe-up home/recents) would sit over the dim close band and swallow the
    // taps meant to close the shade; park it while the shade is up (restored in shade_closed_done).
    nv_gesture_set_edge_enabled(NV_GESTURE_EDGE_BOTTOM, false);
    nv_gesture_raise();                      // edge strips back on top (close swipe stays reachable)
    notif_list_fit();

    shade_slide_to(0, kShadeMs, lv_anim_path_ease_out, nullptr);
    lv_obj_set_style_bg_opa(s_shade_scrim, nv_theme_get()->scrim_opa, 0);  // theme-tuned dim, at once
    NV_LOGI(TAG, "notification shade opened");
}

void close_shade(void) {
    if (!s_shade || !s_shade_open) return;   // idempotent: no double-close
    s_shade_open = false;
    // Duration scales with the distance left, so a panel already dragged most of the way up
    // finishes quickly instead of replaying the full slide.
    const int32_t h = lv_obj_get_height(s_shade);
    const int32_t left = h + lv_obj_get_y(s_shade);
    uint32_t ms = h > 0 ? (uint32_t)(kShadeMs * left / h) : kShadeMs;
    if (ms < 90) ms = 90;
    shade_slide_to(-h, ms, lv_anim_path_ease_in, shade_closed_done);
    NV_LOGI(TAG, "notification shade closing");
}

void scrim_tap_cb(lv_event_t *) { close_shade(); }   // tap the dim area below the panel

// nv_gesture TOP edge: swipe DOWN opens the shade, swipe UP closes it (strip sits above the panel)
void top_edge_cb(lv_dir_t dir, void *) {
    if (dir == LV_DIR_BOTTOM) { if (s_shade_gesture_on) open_shade(); }
    else if (dir == LV_DIR_TOP && s_shade_open) close_shade();
}
void status_gesture(lv_event_t *) {  // redundant path: swipe down on the status bar -> open
    if (!s_shade_gesture_on) return;
    lv_indev_t *ind = lv_indev_active();
    if (ind && lv_indev_get_gesture_dir(ind) == LV_DIR_BOTTOM) open_shade();
}
// Flick fallback: a fast upward flick anywhere on the panel arrives as a GESTURE (the panel stops
// gesture bubbling, so it is the gesture target for all its content).
void shade_gesture(lv_event_t *) {
    lv_indev_t *ind = lv_indev_active();
    if (ind && lv_indev_get_gesture_dir(ind) == LV_DIR_TOP) close_shade();
}

// ---- drag-to-close ---------------------------------------------------------------------------
// The panel follows the finger up from anywhere on it (header, toggles, notification area, grip)
// and settles on release: past a fifth of its height or a flick closes, anything less springs
// back. Content forwards PRESSED/PRESSING/RELEASED here through LV_OBJ_FLAG_EVENT_BUBBLE
// (shade_bubble); sliders keep their drags, and a notification list that is actually scrolling
// keeps its own. A drag claims the press, so the control under the finger never fires.
constexpr int kShadeSlop  = 12;
constexpr int kShadeFling = 6;   // smoothed px per indev read
enum ShadeDrag : uint8_t { SD_IDLE, SD_UNDECIDED, SD_DRAGGING, SD_OFF };
ShadeDrag  s_sd_mode = SD_IDLE;
lv_point_t s_sd_start = {0, 0};
int32_t    s_sd_vy = 0;

void shade_settle(void) {
    const int32_t y = lv_obj_get_y(s_shade), h = lv_obj_get_height(s_shade);
    if (y < -h / 5 || s_sd_vy <= -kShadeFling) {
        close_shade();
    } else {
        shade_slide_to(0, 160, lv_anim_path_ease_out, nullptr);   // spring back open
    }
}

void shade_drag_cb(lv_event_t *e) {
    if (!s_shade || !s_shade_open) return;
    lv_indev_t *ind = lv_indev_active();
    if (!ind) return;
    lv_point_t p;
    lv_indev_get_point(ind, &p);
    switch (lv_event_get_code(e)) {
        case LV_EVENT_PRESSED:
            s_sd_mode = SD_UNDECIDED;
            s_sd_start = p;
            s_sd_vy = 0;
            break;
        case LV_EVENT_PRESSING: {
            if (s_sd_mode != SD_UNDECIDED && s_sd_mode != SD_DRAGGING) return;
            if (lv_indev_get_scroll_obj(ind)) {       // the notification list took the drag
                if (s_sd_mode == SD_DRAGGING) shade_settle();
                s_sd_mode = SD_OFF;
                return;
            }
            const int dx = p.x - s_sd_start.x, dy = p.y - s_sd_start.y;
            if (s_sd_mode == SD_UNDECIDED) {
                if (LV_ABS(dx) > kShadeSlop && LV_ABS(dx) > LV_ABS(dy)) { s_sd_mode = SD_OFF; return; }
                if (dy > -kShadeSlop || LV_ABS(dy) < LV_ABS(dx)) return;   // only upward drags
                s_sd_mode = SD_DRAGGING;
                touch_claim();
                lv_anim_delete(s_shade, shade_anim_y);
                lv_obj_remove_state(lv_event_get_target_obj(e), LV_STATE_PRESSED);
                s_sd_start.y -= kShadeSlop;           // start tracking without a jump
            }
            lv_point_t v;
            lv_indev_get_vect(ind, &v);
            s_sd_vy = (s_sd_vy + 2 * v.y) / 3;
            int32_t y = p.y - s_sd_start.y;
            if (y > 0) y = 0;                          // never pulled below its open position
            lv_obj_set_y(s_shade, y);
            break;
        }
        case LV_EVENT_RELEASED:
        case LV_EVENT_PRESS_LOST: {
            const ShadeDrag m = s_sd_mode;
            s_sd_mode = SD_IDLE;
            if (m == SD_DRAGGING) shade_settle();
            break;
        }
        default: break;
    }
}

// Forward press/drag events from shade content up to the panel. Sliders own their drags.
void shade_bubble(lv_obj_t *o) {
    if (lv_obj_check_type(o, &lv_slider_class)) return;
    lv_obj_add_flag(o, LV_OBJ_FLAG_EVENT_BUBBLE);
    const uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) shade_bubble(lv_obj_get_child(o, (int32_t)i));
}

// ---- quick toggles (icon only) -----------------------------------------------------------------
void qs_toggle(lv_event_t *e) {
    lv_obj_t *b = lv_event_get_target_obj(e);
    auto *key = static_cast<const char *>(lv_event_get_user_data(e));
    const bool on = lv_obj_has_state(b, LV_STATE_CHECKED);
    nv_config_set_bool(key, on);
    NV_LOGI(TAG, "quick setting '%s' = %d", key, on);
}
// Wi-Fi toggle: actually powers the radio (nv_wifi) in addition to persisting the toggle, so the
// quick setting reflects and controls real state instead of a dead flag.
void qs_wifi_toggle(lv_event_t *e) {
    const bool on = lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED);
    nv_wifi_set_enabled(on);
    nv_config_set_bool("qs_wifi", on);
    NV_LOGI(TAG, "wi-fi radio %s", on ? "on" : "off");
}
// Mute toggle: live-applies to the codec (same key/path as Settings -> Sound).
void qs_mute_toggle(lv_event_t *e) {
    const bool on = lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED);
    nv_audio_set_mute(on);
    nv_config_set_bool("mute", on);
}
void qs_lock_cb(lv_event_t *) { close_shade(); nv_ui_lock(); }   // momentary action, not a toggle

// Screenshot: the capture tool (nv_capture), region mode, once the shade has closed.
void qs_screenshot_cb(lv_event_t *) {
    close_shade();
    nv_capture_start(NV_CAPTURE_REGION, 350);   // after the shade has left the screen
}
void qs_settings_cb(lv_event_t *) {
    close_shade();
    // Open on the next cycle: the header button that fired this lives in the tree open_app raises
    // over, and nv_ui_open_app_id tears down any foreground app first.
    lv_async_call([](void *) { nv_ui_open_app_id("settings"); }, nullptr);
}

// Dark-theme toggle: recomposes the theme; THEME_CHANGED triggers the async UI rebuild (the
// shade re-opens closed — acceptable, the whole chrome re-skins in one pass).
void qs_theme_toggle(lv_event_t *e) {
    const bool dark = lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED);
    nv_theme_set_mode(dark ? NV_THEME_DARK : NV_THEME_LIGHT);
}
// Rotate toggle: swap landscape (1024x600) <-> portrait (600x1024). nv_disp switches to partial
// rendering with PPA rotation into the back buffer; the whole chrome then rebuilds via the same deferred path a
// theme change uses (grid_compute() re-reads LV_HOR_RES there). Strips resize here because
// they are NOT rebuilt by the refresh.
void on_ui_invalidate(nv_event_t, const void *, void *);   // fwd: coalesced async UI rebuild
void qs_rotate_toggle(lv_event_t *e) {
    const bool portrait = lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED);
    nv_config_set_int("rotation", portrait ? 90 : 0);
    lv_display_set_rotation(lv_display_get_default(),
                            portrait ? LV_DISPLAY_ROTATION_90 : LV_DISPLAY_ROTATION_0);
    nv_gesture_relayout();
    on_ui_invalidate((nv_event_t)0, nullptr, nullptr);
    NV_LOGI(TAG, "display rotation -> %d", portrait ? 90 : 0);
}

// A tap flips the toggle; a long press only names it (icon-only controls stay discoverable).
// Not LV_OBJ_FLAG_CHECKABLE: LVGL flips checkable buttons on every release, long presses too.
void qs_flip_cb(lv_event_t *e) {
    lv_obj_t *b = lv_event_get_target_obj(e);
    if (lv_obj_has_state(b, LV_STATE_CHECKED)) lv_obj_remove_state(b, LV_STATE_CHECKED);
    else                                       lv_obj_add_state(b, LV_STATE_CHECKED);
    lv_obj_send_event(b, LV_EVENT_VALUE_CHANGED, nullptr);
}
void qs_name_cb(lv_event_t *e) {
    const char *name = static_cast<const char *>(lv_event_get_user_data(e));
    if (name) nv_toast(NV_NOTE_INFO, name);
}

// Round icon button (header actions + quick toggles share the look).
lv_obj_t *shade_icon_btn(lv_obj_t *parent, const char *sym, int d, const char *name) {
    const NvTheme *th = nv_theme_get();
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, d, d);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_set_style_bg_color(b, th->surface2, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(b, th->surface3, LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(b, th->primary, LV_STATE_CHECKED);
    lv_obj_set_style_text_color(b, th->text, 0);
    lv_obj_set_style_text_color(b, th->on_primary, LV_STATE_CHECKED);
    if (name) lv_obj_add_event_cb(b, qs_name_cb, LV_EVENT_LONG_PRESSED, (void *)name);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, sym);
    lv_obj_center(l);
    return b;
}

// initial_on: -1 => read `key` from config; else force the starting state.
lv_obj_t *qs_chip(lv_obj_t *parent, const char *sym, const char *name, const char *key,
                  lv_event_cb_t cb = qs_toggle, int initial_on = -1) {
    lv_obj_t *b = shade_icon_btn(parent, sym, kQsD, name);
    const bool on = (initial_on >= 0) ? (initial_on != 0) : nv_config_get_bool(key, false);
    if (on) lv_obj_add_state(b, LV_STATE_CHECKED);
    lv_obj_add_event_cb(b, qs_flip_cb, LV_EVENT_SHORT_CLICKED, nullptr);
    lv_obj_add_event_cb(b, cb, LV_EVENT_VALUE_CHANGED, (void *)key);
    return b;
}

// Toggle refs + re-sync: state can change elsewhere (Settings pages), so every shade open
// re-reads the real sources instead of trusting the state captured at build time.
lv_obj_t *s_qs_wifi = nullptr, *s_qs_dark = nullptr, *s_qs_mute = nullptr, *s_qs_rot = nullptr;

void qs_set(lv_obj_t *chip, bool on) {
    if (!chip) return;
    if (on) lv_obj_add_state(chip, LV_STATE_CHECKED);
    else    lv_obj_remove_state(chip, LV_STATE_CHECKED);
}
void sync_qs_chips(void) {
    qs_set(s_qs_wifi, nv_wifi_is_enabled());
    qs_set(s_qs_dark, nv_theme_get_mode() == NV_THEME_DARK);
    qs_set(s_qs_mute, nv_config_get_bool("mute", false));
    qs_set(s_qs_rot, nv_config_get_int("rotation", 0) == 90);
    // DND has no other UI surface yet; its toggle state IS the source of truth.
}
// Sliders: apply LIVE on VALUE_CHANGED, persist ONCE on RELEASED (a drag fires dozens of
// VALUE_CHANGED — writing NVS on each would wear flash and stutter the drag).
void shade_bright_cb(lv_event_t *e) {
    const int v = lv_slider_get_value(lv_event_get_target_obj(e));
    if (lv_event_get_code(e) == LV_EVENT_VALUE_CHANGED) nv_hal_backlight_set(v);
    else nv_config_set_int("brightness", v);
}
void shade_volume_cb(lv_event_t *e) {
    const int v = lv_slider_get_value(lv_event_get_target_obj(e));
    if (lv_event_get_code(e) == LV_EVENT_VALUE_CHANGED) nv_audio_set_volume(v);
    else nv_config_set_int("volume", v);
}

// icon + slider row (shared by brightness and volume); compact track, generous knob hit area
lv_obj_t *shade_slider_row(lv_obj_t *parent, const NvTheme *th, const char *sym,
                           int min, int max, int val, lv_event_cb_t cb) {
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, lv_pct(100), 28);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, kSp3, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *ico = lv_label_create(row);
    lv_label_set_text(ico, sym);
    lv_obj_set_style_text_color(ico, th->text_dim, 0);
    lv_obj_set_width(ico, 22);

    lv_obj_t *sl = lv_slider_create(row);
    lv_obj_set_flex_grow(sl, 1);
    lv_obj_set_height(sl, 8);
    lv_slider_set_range(sl, min, max);
    lv_slider_set_value(sl, val, LV_ANIM_OFF);
    // Track = muted primary (like the Settings sliders): surface3 all but vanished on shade_bg, so
    // the unfilled range was invisible. A plain translucent fill, no draw layer.
    lv_obj_set_style_bg_color(sl, th->primary, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(sl, LV_OPA_20, LV_PART_MAIN);
    lv_obj_set_style_bg_color(sl, th->primary, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(sl, th->primary, LV_PART_KNOB);
    lv_obj_set_style_pad_all(sl, 7, LV_PART_KNOB);
    lv_obj_set_ext_click_area(sl, 12);                 // thin track, finger-sized target
    lv_obj_add_event_cb(sl, cb, LV_EVENT_VALUE_CHANGED, nullptr);
    lv_obj_add_event_cb(sl, cb, LV_EVENT_RELEASED, nullptr);
    return row;
}

// ---- notification center ---------------------------------------------------------------------
// Deferred: clearing rebuilds the card list and hides the "Clear all" button itself — do that on
// the next LVGL cycle, not inside the button's own CLICKED dispatch.
void notif_clear_cb(lv_event_t *) {
    if (lv_async_call([](void *) { nv_notify_clear(); }, nullptr) != LV_RESULT_OK) nv_notify_clear();
}
// Swipe a card sideways to dismiss it. Deferred for the same reason (the card is rebuilt away).
void notif_dismiss(void *id) {
    lv_async_call([](void *p) { nv_notify_remove((uint32_t)(uintptr_t)p); }, id);
}

// Tap on an actionable card: open its app (nv_notify_activate closes the shade). Deferred too.
void notif_open_cb(lv_event_t *e) {
    lv_async_call([](void *p) { nv_notify_activate((uint32_t)(uintptr_t)p); }, lv_event_get_user_data(e));
}

lv_obj_t *s_notif_count = nullptr;   // "Notifications (n)" header label

// The list only scrolls when its cards overflow; otherwise a drag on it closes the shade.
void notif_list_fit(void) {
    if (!s_notif_list) return;
    lv_obj_update_layout(s_notif_list);
    const bool overflow = lv_obj_get_scroll_bottom(s_notif_list) > 0 ||
                          lv_obj_get_scroll_top(s_notif_list) > 0;
    if (overflow) lv_obj_add_flag(s_notif_list, LV_OBJ_FLAG_SCROLLABLE);
    else          lv_obj_remove_flag(s_notif_list, LV_OBJ_FLAG_SCROLLABLE);
}

void rebuild_notif_list(void) {
    if (!s_notif_list) return;
    s_notif_dirty = false;
    lv_obj_clean(s_notif_list);
    lv_obj_scroll_to_y(s_notif_list, 0, LV_ANIM_OFF);
    const NvTheme *th = nv_theme_get();
    const int n = nv_notify_count();

    if (s_notif_clear) {   // "Clear all" only makes sense with something to clear
        if (n) lv_obj_remove_flag(s_notif_clear, LV_OBJ_FLAG_HIDDEN);
        else   lv_obj_add_flag(s_notif_clear, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_notif_count) {
        if (n) lv_label_set_text_fmt(s_notif_count, "%s  %d", nv_tr(NV_STR_NOTIFICATIONS), n);
        else   lv_label_set_text(s_notif_count, nv_tr(NV_STR_NOTIFICATIONS));
    }

    if (!n) {
        lv_obj_t *empty = lv_label_create(s_notif_list);
        lv_label_set_text_fmt(empty, LV_SYMBOL_BELL "  %s", nv_tr(NV_STR_NO_NOTIFICATIONS));
        lv_obj_set_style_text_color(empty, th->text_dim, 0);
        lv_obj_set_width(empty, lv_pct(100));
        lv_obj_set_style_text_align(empty, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_pad_top(empty, kSp4 * 2, 0);
        shade_bubble(empty);
        notif_list_fit();
        return;
    }

    for (int i = 0; i < n; i++) {
        const NvNote *note = nv_notify_get(i);
        if (!note) break;

        lv_obj_t *card = lv_obj_create(s_notif_list);
        lv_obj_remove_style_all(card);
        lv_obj_set_size(card, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(card, th->surface2, 0);
        lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(card, kRadSm, 0);          // 12
        lv_obj_set_style_pad_hor(card, kSp3, 0);           // 12
        lv_obj_set_style_pad_ver(card, kSp2, 0);           // 8
        lv_obj_set_style_pad_column(card, kSp3, 0);        // 12
        lv_obj_set_flex_flow(card, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *ico = lv_label_create(card);
        lv_label_set_text(ico, nv_note_kind_symbol(note->kind));
        lv_obj_set_style_text_color(ico, nv_note_kind_color(note->kind), 0);

        lv_obj_t *col = lv_obj_create(card);
        lv_obj_remove_style_all(col);
        lv_obj_set_flex_grow(col, 1);
        lv_obj_set_height(col, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
        lv_obj_clear_flag(col, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *title = lv_label_create(col);
        lv_label_set_text(title, note->title);
        lv_obj_set_style_text_font(title, &nv_font_14, 0);
        lv_obj_set_style_text_color(title, th->text_dim, 0);

        lv_obj_t *body = lv_label_create(col);
        lv_label_set_text(body, note->text);
        lv_obj_set_style_text_color(body, th->text_strong, 0);
        lv_obj_set_width(body, lv_pct(100));
        lv_label_set_long_mode(body, LV_LABEL_LONG_MODE_WRAP);

        lv_obj_t *when = lv_label_create(card);
        if (note->repeat > 1) lv_label_set_text_fmt(when, "x%u  %s", (unsigned)note->repeat, note->when);
        else                  lv_label_set_text(when, note->when);
        lv_obj_set_style_text_font(when, &nv_font_14, 0);
        lv_obj_set_style_text_color(when, th->text_dim, 0);

        // Sideways swipe dismisses this one card; vertical drags still bubble to drag-to-close.
        void *id = (void *)(uintptr_t)note->id;
        nv_gesture_bind(card, LV_DIR_LEFT,  notif_dismiss, id);
        nv_gesture_bind(card, LV_DIR_RIGHT, notif_dismiss, id);
        // A note with an action (e.g. "updates available" -> the store): tap opens it.
        if (note->app[0]) {
            lv_obj_t *go = lv_label_create(card);
            lv_label_set_text(go, LV_SYMBOL_RIGHT);
            lv_obj_set_style_text_color(go, th->text_dim, 0);
            lv_obj_set_style_bg_color(card, th->surface3, LV_STATE_PRESSED);
            lv_obj_add_event_cb(card, notif_open_cb, LV_EVENT_CLICKED, id);
        }
        shade_bubble(card);
    }
    notif_list_fit();
}

// nv_notify listener: every post/clear/mark_read refreshes the badge and the shade list.
// The cards are only visible with the shade open, so a post/clear while it is closed just marks
// the list stale (open_shade rebuilds it) instead of deleting + recreating every card each time.
void on_notify_changed(void) {
    update_bell();
    if (s_shade_open) rebuild_notif_list();
    else              s_notif_dirty = true;
}

// A newer firmware is on offer (nv_ota's background watch or a manual check): tell the user once
// per version. Installing stays theirs (Settings → Update) or the next boot's auto-update.
void ota_notice_tick(lv_timer_t *) {
    static uint32_t seen_gen = 0;
    static char told[32] = "";
    // What recovery did on the way to this boot (installed / failed / rolled back), once.
    char boot_note[128];
    if (nv_ota_take_boot_notice(boot_note, sizeof boot_note)) nv_notify_post(NV_NOTE_INFO, "NucleoOS", boot_note);
    // A layout-v1 board can't take updates any more: say how to move it to layout v2, once per boot.
    static bool legacy_told = false;
    if (!legacy_told && !nv_ota_layout_ok()) {
        legacy_told = true;
        nv_notify_post(NV_NOTE_INFO, "NucleoOS", nv_tr(NV_STR_UPDATE_REFLASH));
    }
    const uint32_t g = nv_ota_generation();
    if (g == seen_gen) return;
    seen_gen = g;
    const char *v = nv_ota_available_version();
    if (nv_ota_state() != NV_OTA_AVAILABLE || !v[0] || !strcmp(v, told)) return;
    lv_snprintf(told, sizeof told, "%s", v);
    char m[96];
    lv_snprintf(m, sizeof m, nv_tr(NV_STR_UPDATE_AVAILABLE), v);
    nv_note_opts_t o = {};
    o.tag = "os-update";
    o.app = "settings";
    o.page = "update";
    nv_notify_post_ex(NV_NOTE_INFO, "NucleoOS", m, &o);   // tap: Settings > Update
}

void grip_tap_cb(lv_event_t *) { close_shade(); }

// Layout (landscape): [clock date ........ shot lock settings]
//                     [5 round toggles | brightness / volume sliders]
//                     [Notifications n ................... clear]
//                     [cards, filling the rest]
//                     [grip]
// Portrait wraps the sliders under the toggles.
void build_shade_content(lv_obj_t *panel, const NvTheme *th) {
    // --- header: clock + date on one line, icon actions on the right ---
    lv_obj_t *hdr = lv_obj_create(panel);
    lv_obj_remove_style_all(hdr);
    lv_obj_set_size(hdr, lv_pct(100), kHdrBtnD);
    lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(hdr, kSp3, 0);
    lv_obj_clear_flag(hdr, LV_OBJ_FLAG_SCROLLABLE);

    s_shade_clock = lv_label_create(hdr);
    lv_obj_set_style_text_font(s_shade_clock, &nv_font_28, 0);
    lv_obj_set_style_text_color(s_shade_clock, th->text_strong, 0);
    s_shade_date = lv_label_create(hdr);
    lv_obj_set_style_text_color(s_shade_date, th->text_dim, 0);
    lv_obj_set_flex_grow(s_shade_date, 1);
    refresh_shade_clock();

    lv_obj_t *shot = shade_icon_btn(hdr, LV_SYMBOL_IMAGE, kHdrBtnD, nv_tr(NV_STR_SCREENSHOT));
    lv_obj_add_event_cb(shot, qs_screenshot_cb, LV_EVENT_SHORT_CLICKED, nullptr);
    lv_obj_t *lockb = shade_icon_btn(hdr, LV_SYMBOL_POWER, kHdrBtnD, nv_tr(NV_STR_LOCK_NOW));
    lv_obj_add_event_cb(lockb, qs_lock_cb, LV_EVENT_SHORT_CLICKED, nullptr);
    lv_obj_t *setb = shade_icon_btn(hdr, LV_SYMBOL_SETTINGS, kHdrBtnD, nv_tr(NV_STR_APP_SETTINGS));
    lv_obj_add_event_cb(setb, qs_settings_cb, LV_EVENT_SHORT_CLICKED, nullptr);

    // --- controls: round toggles + sliders (same row in landscape, wrapped in portrait) ---
    lv_obj_t *ctl = lv_obj_create(panel);
    lv_obj_remove_style_all(ctl);
    lv_obj_set_size(ctl, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(ctl, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(ctl, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(ctl, kSp4 + kSp2, 0);  // 24 between the groups
    lv_obj_set_style_pad_row(ctl, kSp3, 0);
    lv_obj_clear_flag(ctl, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *qs = lv_obj_create(ctl);
    lv_obj_remove_style_all(qs);
    lv_obj_set_size(qs, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(qs, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(qs, kSp3, 0);
    lv_obj_clear_flag(qs, LV_OBJ_FLAG_SCROLLABLE);
    s_qs_wifi = qs_chip(qs, LV_SYMBOL_WIFI, "Wi-Fi", "qs_wifi", qs_wifi_toggle,
                        nv_wifi_is_enabled());
    s_qs_dark = qs_chip(qs, LV_SYMBOL_TINT, nv_tr(NV_STR_DARK), "thmode", qs_theme_toggle,
                        nv_theme_get_mode() == NV_THEME_DARK);
    qs_chip(qs, LV_SYMBOL_BELL, nv_tr(NV_STR_DND), "qs_dnd");   // real: nv_notify reads it live
    s_qs_mute = qs_chip(qs, LV_SYMBOL_MUTE, nv_tr(NV_STR_MUTE), "mute", qs_mute_toggle);
    s_qs_rot = qs_chip(qs, LV_SYMBOL_REFRESH, nv_tr(NV_STR_ROTATE), "rotation", qs_rotate_toggle,
                       nv_config_get_int("rotation", 0) == 90);

    lv_obj_t *sliders = lv_obj_create(ctl);
    lv_obj_remove_style_all(sliders);
    lv_obj_set_height(sliders, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(sliders, 1);
    lv_obj_set_style_min_width(sliders, 300, 0);       // too narrow beside the toggles -> wraps
    lv_obj_set_flex_flow(sliders, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(sliders, 0, 0);
    lv_obj_clear_flag(sliders, LV_OBJ_FLAG_SCROLLABLE);
    shade_slider_row(sliders, th, LV_SYMBOL_EYE_OPEN, 5, 100,
                     nv_config_get_int("brightness", 90), shade_bright_cb);
    shade_slider_row(sliders, th, LV_SYMBOL_VOLUME_MAX, 0, 100,
                     nv_config_get_int("volume", 60), shade_volume_cb);

    // --- notification header: title + count, clear-all icon ---
    lv_obj_t *nh = lv_obj_create(panel);
    lv_obj_remove_style_all(nh);
    lv_obj_set_size(nh, lv_pct(100), 40);
    lv_obj_set_flex_flow(nh, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(nh, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_border_side(nh, LV_BORDER_SIDE_TOP, 0);    // hairline section divider
    lv_obj_set_style_border_width(nh, 1, 0);
    lv_obj_set_style_border_color(nh, th->surface3, 0);
    lv_obj_clear_flag(nh, LV_OBJ_FLAG_SCROLLABLE);

    s_notif_count = lv_label_create(nh);
    lv_label_set_text(s_notif_count, nv_tr(NV_STR_NOTIFICATIONS));
    lv_obj_set_style_text_font(s_notif_count, &nv_font_14, 0);
    lv_obj_set_style_text_color(s_notif_count, th->text_dim, 0);

    s_notif_clear = shade_icon_btn(nh, LV_SYMBOL_TRASH, 36, nv_tr(NV_STR_CLEAR_ALL));
    lv_obj_add_event_cb(s_notif_clear, notif_clear_cb, LV_EVENT_SHORT_CLICKED, nullptr);

    // --- notification list: all the remaining height ---
    s_notif_list = lv_obj_create(panel);
    lv_obj_remove_style_all(s_notif_list);
    lv_obj_set_width(s_notif_list, lv_pct(100));
    lv_obj_set_flex_grow(s_notif_list, 1);
    lv_obj_set_flex_flow(s_notif_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_notif_list, kSp2, 0);   // 8
    lv_obj_set_scroll_dir(s_notif_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_notif_list, LV_SCROLLBAR_MODE_ACTIVE);

    // --- grip: tap (or drag) to close ---
    lv_obj_t *griprow = lv_obj_create(panel);
    lv_obj_remove_style_all(griprow);
    lv_obj_set_size(griprow, lv_pct(100), 28);
    lv_obj_set_flex_flow(griprow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(griprow, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(griprow, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(griprow, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(griprow, grip_tap_cb, LV_EVENT_SHORT_CLICKED, nullptr);
    lv_obj_t *grip = lv_obj_create(griprow);
    lv_obj_remove_style_all(grip);
    lv_obj_set_size(grip, 56, 5);
    lv_obj_set_style_bg_color(grip, th->text_dim, 0);
    lv_obj_set_style_bg_opa(grip, LV_OPA_60, 0);
    lv_obj_set_style_radius(grip, LV_RADIUS_CIRCLE, 0);
    lv_obj_remove_flag(grip, LV_OBJ_FLAG_CLICKABLE);

    // Everything but the sliders forwards its drags to the panel (drag-to-close); the list's
    // cards get the same treatment when (re)built.
    shade_bubble(hdr);
    shade_bubble(ctl);
    shade_bubble(nh);
    shade_bubble(s_notif_list);
    shade_bubble(griprow);
    rebuild_notif_list();
}

void build_shade(lv_obj_t *scr) {
    const NvTheme *th = nv_theme_get();

    // --- scrim: full-screen dim + tap-to-close, starts hidden & transparent ---
    s_shade_scrim = lv_obj_create(scr);
    lv_obj_remove_style_all(s_shade_scrim);
    lv_obj_set_size(s_shade_scrim, LV_HOR_RES, LV_VER_RES);
    lv_obj_align(s_shade_scrim, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_bg_color(s_shade_scrim, th->scrim, 0);
    lv_obj_set_style_bg_opa(s_shade_scrim, LV_OPA_TRANSP, 0);   // dim level set on open
    lv_obj_add_flag(s_shade_scrim, LV_OBJ_FLAG_CLICKABLE);      // catches taps on the dim area
    lv_obj_remove_flag(s_shade_scrim, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_shade_scrim, LV_OBJ_FLAG_HIDDEN);         // closed == hidden
    lv_obj_add_event_cb(s_shade_scrim, scrim_tap_cb, LV_EVENT_CLICKED, nullptr);

    // --- panel: child of scrim; raising/hiding the scrim moves the whole shade ---
    const int32_t h = shade_height();
    s_shade = lv_obj_create(s_shade_scrim);
    lv_obj_remove_style_all(s_shade);
    lv_obj_set_size(s_shade, LV_HOR_RES, h);
    lv_obj_set_pos(s_shade, 0, -h);                             // parked above the top edge
    lv_obj_set_style_bg_color(s_shade, th->shade_bg, 0);
    lv_obj_set_style_bg_opa(s_shade, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_shade, 0, 0);
    lv_obj_set_style_pad_hor(s_shade, kSp4, 0);                 // 16
    lv_obj_set_style_pad_top(s_shade, kSp3, 0);                 // 12
    lv_obj_set_style_pad_bottom(s_shade, 0, 0);                 // the grip row is the bottom pad
    lv_obj_set_style_pad_row(s_shade, kSp3, 0);                 // 12
    lv_obj_set_flex_flow(s_shade, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_flag(s_shade, LV_OBJ_FLAG_CLICKABLE);            // drag-to-close from empty areas
    lv_obj_clear_flag(s_shade, LV_OBJ_FLAG_SCROLLABLE);
    // The panel is the gesture target for all its content (flick-up fallback) and the end of the
    // event bubble chain: it must not forward clicks to the scrim, whose tap closes the shade.
    nv_gesture_isolate(s_shade);
    lv_obj_remove_flag(s_shade, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_event_cb(s_shade, shade_gesture, LV_EVENT_GESTURE, nullptr);
    lv_obj_add_event_cb(s_shade, shade_drag_cb, LV_EVENT_PRESSED, nullptr);
    lv_obj_add_event_cb(s_shade, shade_drag_cb, LV_EVENT_PRESSING, nullptr);
    lv_obj_add_event_cb(s_shade, shade_drag_cb, LV_EVENT_RELEASED, nullptr);
    lv_obj_add_event_cb(s_shade, shade_drag_cb, LV_EVENT_PRESS_LOST, nullptr);

    build_shade_content(s_shade, th);
}

// -------------------------------------------------------------- app host (solo-mode)
void close_app(void);
void exit_edit_mode(void);         // fwd: launcher edit mode (defined below)
void back_clicked(lv_event_t *) {
    // nv_open first: an open "Open with" sheet eats Back, and an app opened on a file returns to
    // the app that asked (Files, ANIMA...) instead of closing to the launcher.
    if (nv_open_on_back(s_app_back == nullptr)) return;
    if (s_app_back) s_app_back();  // in-app back (app-defined sub-page pop)
    else if (!leave_blocked()) close_app();
}

// nv_gesture LEFT edge (strip enabled while an app OR the search overlay is up): swipe right ->
// back. An open shade suppresses the in-app strips (the shade owns the overlay). At home the strip
// is enabled only for the search overlay, so with no app open a right-swipe dismisses search.
void left_edge_cb(lv_dir_t dir, void *) {
    if (dir != LV_DIR_RIGHT) return;
    if (s_shade_open) { close_shade(); return; }   // Back dismisses the shade first
    if (s_app) { back_clicked(nullptr); return; }
    search_close_deferred();   // no-op if search isn't open (guarded inside)
}
// nv_gesture BOTTOM edge (always enabled): swipe up -> home when an app is open, or the
// recents/task-switcher overlay when already at home. Android-style single gesture.
void bottom_edge_cb(lv_dir_t dir, void *) {
    if (dir != LV_DIR_TOP || s_shade_open || s_exit_locked) return;
    if (search_is_open()) { search_close_deferred(); return; }  // swipe-up dismisses search too
    if (s_app) { if (!leave_blocked()) close_app(); }
    else       open_recents();
}

// No slide any more: moving a whole 1024x560 app redrew all of it (and re-ran its layout: translate
// is a layout property) for 190 ms, 40-100 ms a frame through PSRAM, and the app was only usable at
// the end. An app now appears the moment its first frame is ready.
// How long an app takes to show up, logged for every launch ("ready in 84 ms: build 31 ms"):
// from the tap's open_app() to the first finished frame that contains the app. The number every
// UI speed change is measured against (tools: grep "ready in" in /api/logs).
int64_t s_open_t0, s_open_built;
const char *s_open_name = "";
void app_ready_cb(lv_event_t *e) {
    lv_display_remove_event_cb_with_user_data((lv_display_t *)lv_event_get_target(e), app_ready_cb, nullptr);
    if (!s_open_t0) return;
    const int64_t now = esp_timer_get_time();
    NV_LOGI(TAG, "'%s' ready in %d ms: build %d ms", s_open_name, (int)((now - s_open_t0) / 1000),
            (int)((s_open_built - s_open_t0) / 1000));
    s_open_t0 = 0;
}
void app_slide_in(lv_obj_t *app) {
    (void)app;
    if (!s_open_t0) return;
    s_open_built = esp_timer_get_time();
    lv_display_add_event_cb(lv_display_get_default(), app_ready_cb, LV_EVENT_REFR_READY, nullptr);
}

// (Re)build the open app's header for the active shell: the tablet title, or the classic title
// bar (nv_ui_classic). Recreated rather than restyled, so no handler of the other shell survives.
void app_header_build(const NvApp *a) {
    if (!s_app) return;
    if (s_app_hdr) lv_obj_delete(s_app_hdr);
    lv_obj_t *hdr = lv_obj_create(s_app);
    s_app_hdr = hdr;
    lv_obj_move_to_index(hdr, 0);
    lv_obj_remove_style_all(hdr);
    lv_obj_set_size(hdr, LV_HOR_RES, app_hdr_h());
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_clear_flag(hdr, LV_OBJ_FLAG_SCROLLABLE);
    if (s_fullscreen) lv_obj_add_flag(hdr, LV_OBJ_FLAG_HIDDEN);
    if (s_classic) {
        s_app_title = nvclassic::frame_header(hdr, a);
        return;
    }
    const NvTheme *th = nv_theme_get();
    lv_obj_set_style_bg_color(hdr, th->header, 0);
    lv_obj_set_style_bg_opa(hdr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(hdr, kSp3, 0);            // 12: align with status bar edge
    // Elevation: a hairline bottom border separates the chrome from the canvas.
    // (No box-shadow: shadow blur forces an off-screen draw layer that stalls the ESP32-P4
    //  software renderer -> task-WDT. Border alone is layer-free.)
    lv_obj_set_style_border_side(hdr, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(hdr, 1, 0);
    lv_obj_set_style_border_color(hdr, th->surface2, 0);

    // No back button: navigation is gesture-based (Android-12 style) — LEFT-edge swipe = back,
    // BOTTOM-edge swipe-up = home (see the home pill below). Material top bar = a left-aligned
    // title only.
    s_app_title = lv_label_create(hdr);
    lv_label_set_text(s_app_title, a ? app_label(a) : "");
    lv_obj_set_style_text_font(s_app_title, &nv_font_20, 0);  // header title = hierarchy peak
    lv_obj_set_style_text_color(s_app_title, th->text_strong, 0);
    lv_obj_align(s_app_title, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_width(s_app_title, LV_HOR_RES - 2 * kSp4);
    lv_label_set_long_mode(s_app_title, LV_LABEL_LONG_MODE_DOTS);
}

// Re-lay the open app's window for the active shell (shell switch, rotation, leaving fullscreen).
void app_frame_apply(void) {
    if (!s_app) return;
    lv_obj_set_size(s_app, LV_HOR_RES, app_plane_h());
    lv_obj_align(s_app, LV_ALIGN_TOP_MID, 0, app_top());
    app_header_build(s_app_cur);
    if (s_app_content) {
        lv_obj_set_size(s_app_content, LV_HOR_RES, app_content_h());
        lv_obj_align(s_app_content, LV_ALIGN_TOP_MID, 0, app_hdr_h());
    }
    if (s_app_pill) {
        if (s_classic || s_fullscreen) lv_obj_add_flag(s_app_pill, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_clear_flag(s_app_pill, LV_OBJ_FLAG_HIDDEN);
    }
    nv_gesture_set_edge_enabled(NV_GESTURE_EDGE_LEFT, !s_classic);
    nv_gesture_set_edge_enabled(NV_GESTURE_EDGE_BOTTOM, !s_classic);
    nv_gesture_raise();
}

}  // namespace

// Fullscreen app mode (games): cover the whole panel. Hide the status bar, header and home pill and
// stretch the app plane + content to the full 1024x600 so a full-size game canvas isn't clipped by
// the chrome. Restore just re-shows the status bar; header/content/pill are rebuilt on the next
// open_app. Safe to call from an app's build() (header already exists; the pill checks s_fullscreen
// when it is created just after build). Public (extern "C" via nv_ui.h) — apps_app.cpp calls it.
void nv_ui_app_fullscreen(bool on) {
    // Desktop policy: on the classic desktop a built-in app opens in its window even if it asks
    // for the whole panel at start (camera); games (WASM) and later user toggles (the video
    // player's fullscreen button) still get it.
    if (on && s_classic && s_building && s_app_cur && !s_app_cur->user) return;
    s_fullscreen = on;
    if (s_classic) nvclassic::set_fullscreen(on);
    if (on) {
        if (s_statusbar)    lv_obj_add_flag(s_statusbar, LV_OBJ_FLAG_HIDDEN);
        if (s_app)        { lv_obj_set_size(s_app, LV_HOR_RES, LV_VER_RES);
                            lv_obj_align(s_app, LV_ALIGN_TOP_MID, 0, 0); }
        if (s_app_hdr)      lv_obj_add_flag(s_app_hdr, LV_OBJ_FLAG_HIDDEN);
        if (s_app_pill)     lv_obj_add_flag(s_app_pill, LV_OBJ_FLAG_HIDDEN);
        if (s_app_content){ lv_obj_set_size(s_app_content, LV_HOR_RES, LV_VER_RES);
                            lv_obj_align(s_app_content, LV_ALIGN_TOP_MID, 0, 0); }
    } else {
        // Full restore so this is a safe runtime TOGGLE (the video player flips it on/off live),
        // not just a build-time one-shot: re-show the chrome and put the app plane + content back to
        // their windowed geometry (mirrors open_app's layout at lines above).
        if (s_statusbar && !s_classic) lv_obj_clear_flag(s_statusbar, LV_OBJ_FLAG_HIDDEN);
        if (s_app_hdr)      lv_obj_clear_flag(s_app_hdr, LV_OBJ_FLAG_HIDDEN);
        app_frame_apply();   // windowed geometry of the active shell (header rebuilt, pill, strips)
    }
}

// Route Back to an app handler (a fullscreen game pops its own screen) instead of closing; nullptr
// restores default. nv_ui_close_app lets the app close itself. (close_app / s_app_back are visible
// here as anonymous-namespace members declared earlier in this file.)
void nv_ui_set_back_handler(void (*fn)(void)) { s_app_back = fn; }
void nv_ui_set_exit_locked(bool on) {
    s_exit_locked = on;
    nv_ui_set_shade_gesture_enabled(!on);
}
void nv_ui_close_app(void) { close_app(); }
void nv_ui_set_leave_guard(bool (*fn)(void)) { s_leave_guard = fn; }
bool nv_ui_leave_asked(void) { return leave_blocked(); }

// ---- suspended-task state (nv_ui.h)
namespace {
constexpr int kStateSlots = 8, kStateMax = 1024;
struct StateSlot { char id[32]; uint16_t len; uint32_t used; uint8_t data[kStateMax]; };   // id: WASM ids are <= 31 chars
NV_PSRAM_BSS StateSlot s_state[kStateSlots];
NV_PSRAM_BSS uint32_t s_state_clock;
StateSlot *state_find(const char *id) {
    for (StateSlot &t : s_state) if (t.len && !strcmp(t.id, id)) return &t;   // t.id always NUL-terminated
    return nullptr;
}
void state_drop(const NvApp *a) {
    if (!a || !a->id) return;
    if (StateSlot *t = state_find(a->id)) t->len = 0;
}
}  // namespace

bool nv_ui_state_save(const void *data, size_t len) {
    if (!s_app_cur || !s_app_cur->id || !data || !len || len > kStateMax) return false;
    if (strlen(s_app_cur->id) >= sizeof s_state[0].id) return false;   // truncated: could never be found
    StateSlot *t = state_find(s_app_cur->id);
    if (!t) {                                         // a free slot, else the least recently used
        t = &s_state[0];
        for (StateSlot &c : s_state) {
            if (!c.len) { t = &c; break; }
            if (c.used < t->used) t = &c;
        }
    }
    lv_strlcpy(t->id, s_app_cur->id, sizeof t->id);
    memcpy(t->data, data, len);
    t->len = (uint16_t)len;
    t->used = ++s_state_clock;
    return true;
}

size_t nv_ui_state_load(void *out, size_t cap) {
    if (!s_app_cur || !s_app_cur->id || !out) return 0;
    StateSlot *t = state_find(s_app_cur->id);
    if (!t || t->len > cap) return 0;
    memcpy(out, t->data, t->len);
    return t->len;
}
void nv_ui_set_key_handler(nv_ui_key_cb cb) { s_app_key = cb; }

namespace {

void open_app(const NvApp *a) {
    exit_edit_mode();  // leave a clean launcher state if a tap raced edit mode (no-op otherwise)
    if (s_app || !a) return;
    s_fullscreen = false;   // reset; a game's build() re-enables it via nv_ui_app_fullscreen(true)
    NV_LOGI(TAG, "launch '%s' — broker requests %u KB", a->name, (unsigned)(a->ram_budget / 1024));
    s_open_t0 = esp_timer_get_time();
    s_open_name = a->name;
    // Broker gate: if the budget can't be met even after the caches are dropped, refuse the launch
    // (never crash — the manifest ram_budget of a WASM app is untrusted).
    if (!nv_mem_request(a->ram_budget)) {
        nv_toast(NV_NOTE_WARN, nv_tr(NV_STR_LAUNCH_NO_MEMORY));
        return;
    }
    s_app_back = nullptr;
    s_app_key = nullptr;
    nv_ui_set_shortcuts(nullptr, 0);
    s_app_cur = a;  // remember the open descriptor so a language change can re-render it live
    // The setup wizard is not an app the user picked: no dock ranking, no Recents card.
    const bool system_flow = a->id && !strcmp(a->id, "setup");
    if (!system_flow) {
        usage_bump(a);   // feed the smart-dock ranking (only successful launches count)
        recents_push(a); // move to front of the recency-ordered task switcher
    }
    // Opt-in statistics: system apps, and store apps (their installer leaves an "origin" marker);
    // a side-loaded app's id is never counted.
    bool countable = !system_flow && a->user == nullptr;
    if (!system_flow && a->user != nullptr && a->id) {
        char mark[80];
        snprintf(mark, sizeof mark, "/sdcard/apps/%.31s/origin", a->id);
        struct stat st;
        countable = stat(mark, &st) == 0;
    }
    nv_telemetry_app_open(a->id, countable);

    lv_obj_add_flag(s_launcher, LV_OBJ_FLAG_HIDDEN);

    s_app = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(s_app);
    lv_obj_set_size(s_app, LV_HOR_RES, app_plane_h());
    lv_obj_align(s_app, LV_ALIGN_TOP_MID, 0, app_top());
    lv_obj_set_style_bg_color(s_app, nv_theme_get()->bg, 0);
    lv_obj_set_style_bg_opa(s_app, LV_OPA_COVER, 0);
    lv_obj_clear_flag(s_app, LV_OBJ_FLAG_SCROLLABLE);
    // MANDATORY containment (nv_gesture standard): no gesture bubbles past the app plane, so an
    // in-app swipe (scroll drift, text-field tap, content gesture) can NEVER trigger a system
    // action like go-home. System gestures live exclusively on the bezel edge strips.
    nv_gesture_isolate(s_app);

    const NvTheme *th = nv_theme_get();
    s_app_hdr = nullptr;
    app_header_build(a);   // tablet title or classic title bar

    s_app_content = lv_obj_create(s_app);
    lv_obj_remove_style_all(s_app_content);
    // Reserve the bottom home-indicator band so app content never sits under the BOTTOM gesture strip.
    lv_obj_set_size(s_app_content, LV_HOR_RES, app_content_h());
    lv_obj_align(s_app_content, LV_ALIGN_TOP_MID, 0, app_hdr_h());
    lv_obj_clear_flag(s_app_content, LV_OBJ_FLAG_SCROLLABLE);

    if (a->build) {
        app_build(a);
    } else {
        lv_obj_t *c = nv_kit_scroll_column(s_app_content);
        lv_label_set_text_fmt(nv_kit_info(c), "%s\n\n%s", app_label(a),
                              nv_tr(NV_STR_APP_COMING_SOON));
    }

    // Home indicator ("pill") — a subtle rounded bar at the bottom center; the BOTTOM edge strip
    // owns the swipe-up-to-home gesture, so the pill itself is a visual affordance only.
    lv_obj_t *pill = lv_obj_create(s_app);
    s_app_pill = pill;
    lv_obj_remove_style_all(pill);
    lv_obj_set_size(pill, 132, 5);
    lv_obj_align(pill, LV_ALIGN_BOTTOM_MID, 0, -8);
    lv_obj_set_style_radius(pill, 3, 0);
    lv_obj_set_style_bg_color(pill, th->text_dim, 0);
    lv_obj_set_style_bg_opa(pill, LV_OPA_50, 0);
    lv_obj_clear_flag(pill, LV_OBJ_FLAG_CLICKABLE);
    if (s_fullscreen || s_classic) lv_obj_add_flag(pill, LV_OBJ_FLAG_HIDDEN);   // full panel / classic

    // System gestures in-app (centralized in nv_gesture): LEFT edge right-swipe -> back,
    // BOTTOM edge up-swipe -> home, TOP edge down-swipe -> shade. Enable the app-only strips and
    // re-raise all strips above the freshly-created app plane.
    nv_gesture_set_edge_enabled(NV_GESTURE_EDGE_LEFT, !s_classic);   // classic: title bar + taskbar
    nv_gesture_set_edge_enabled(NV_GESTURE_EDGE_BOTTOM, !s_classic);
    nv_gesture_raise();
    s_min = false;
    if (s_classic) nvclassic::on_app_changed();

    // Slide-in: a translate_y offset animation (layer-free) gives a modern "push up" without the
    // whole-object opacity fade that would stall the P4 software renderer.
    app_slide_in(s_app);
}

// Recents / taskbar preview of an app's window: a PPA downscale of what is on the panel now (~ms),
// kept in the RAM cache, persisted to SD by the background worker. Only while the window is
// actually showing — a minimized app keeps the picture taken when it was minimized.
void thumb_capture(const NvApp *a) {
    if (!(a && a->id)) return;
    {
        uint8_t *px = thumb_slot(a->id);
        const bool grabbed = px && nv_hal_thumbnail_grab(px, kThumbW, kThumbH);
        thumb_commit(a->id, grabbed);
        if (grabbed) {
            const size_t len = (size_t)kThumbW * kThumbH * 2;
            struct ThumbJob { char path[96]; uint8_t *px; size_t len; };
            ThumbJob *j = nv_sd_is_mounted() ? (ThumbJob *)malloc(sizeof(ThumbJob)) : nullptr;
            uint8_t *copy = j ? (uint8_t *)heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
                              : nullptr;
            if (j && copy) {
                memcpy(copy, px, len);
                snprintf(j->path, sizeof j->path, "/sdcard/nucleos/recents/%s.bin", a->id);
                j->px  = copy;
                j->len = len;
                const bool queued = nv_bgwork_submit(
                    [](void *arg) {
                        ThumbJob *t = (ThumbJob *)arg;
                        mkdir("/sdcard/nucleos", 0777);
                        mkdir("/sdcard/nucleos/recents", 0777);
                        FILE *f = fopen(t->path, "wb");
                        if (f) { fwrite(t->px, 1, t->len, f); fclose(f); }
                        heap_caps_free(t->px);
                        free(t);
                    },
                    j);
                if (!queued) { heap_caps_free(copy); free(j); }
            } else {
                heap_caps_free(copy);
                free(j);
            }
        }
    }
}

void close_app(void) {
    if (!s_app || s_tearing) return;
    const NvApp *closing = s_app_cur;
    nv_telemetry_app_close();
    nv_open_on_app_closed(s_app_cur ? s_app_cur->id : nullptr);   // its file intent + sheet go away
    // If the app was left in fullscreen (game, or the video player closed mid-FS), restore the
    // status bar so the launcher we return to isn't left chrome-less. s_fullscreen is reset here
    // too (open_app also resets it, but a stale `true` would wrongly hide the next app's home pill).
    if (s_fullscreen) {
        if (s_statusbar && !s_classic) lv_obj_clear_flag(s_statusbar, LV_OBJ_FLAG_HIDDEN);
        if (s_classic) nvclassic::set_fullscreen(false);
        s_fullscreen = false;
    }
    // Grab a Recents preview of the app's last screen BEFORE tearing it down (PPA downscale of
    // the live framebuffer, ~ms). The SD write goes to the background worker — inline it stalled
    // the close animation for tens of ms. Best-effort + additive at every step: a failure (or a
    // full worker queue) just leaves the card icon-only.
    // The grab goes straight into the Recents RAM cache (so Recents never waits on SD); a copy is
    // persisted to SD for the next boot.
    if (!s_min) thumb_capture(s_app_cur);   // minimized: the screen shows the desktop
    nv_ime_hide();  // a bound field is about to be deleted; drop the IME binding first
    app_teardown(s_switching ? NV_APP_SWITCH : NV_APP_CLOSE);   // widgets still alive here
    // Forget the app's widgets BEFORE deleting them. Apps free their resources in LV_EVENT_DELETE on
    // their content, and some call back into the UI from there (a game restores the chrome with
    // nv_ui_app_fullscreen(false)). LVGL deletes children first, so by then the header and pill are
    // already freed: touching them froze taskLVGL in an LVGL assert, intermittently, depending on
    // whether that memory had been reused.
    lv_obj_t *app = s_app;
    s_app = nullptr;
    s_app_title = nullptr;
    s_app_content = nullptr;
    s_app_hdr = nullptr;
    s_app_pill = nullptr;
    lv_obj_delete(app);
    s_app_back = nullptr;
    s_leave_guard = nullptr;   // a question never outlives its app
    s_app_key = nullptr;
    nv_ui_set_shortcuts(nullptr, 0);
    nv_ime_set_submit_cb(nullptr, nullptr);   // a return hook never outlives its app
    s_app_cur = nullptr;
    nv_gesture_set_edge_enabled(NV_GESTURE_EDGE_LEFT, false);    // back strip is in-app only
    // BOTTOM strip stays enabled at home: there it opens Recents (see bottom_edge_cb).
    if (!s_classic) lv_obj_clear_flag(s_launcher, LV_OBJ_FLAG_HIDDEN);
    s_min = false;
    dock_refresh();   // the launch that just ended may have changed the usage ranking
    usage_schedule(); // ...and its counter reaches NVS now, at home
    NV_LOGI(TAG, "app closed -> launcher");
    if (!s_switching) state_drop(closing);   // closed for real: next time it starts fresh
    if (s_classic) nvclassic::on_app_closed(closing, s_switching);
}

// -------------------------------------------------------------- smart dock (usage-ranked)
// A floating favorites pill the OS curates ITSELF: apps are ranked by real launch counters
// (persisted per app id), so the five most-used apps are always one tap away on every page.
// No manual pinning to manage — the dock adapts to how the device is actually used.
lv_obj_t *s_dock = nullptr;   // pill object; child of s_launcher (does not slide with pages)

// Launch counters are bumped on every app open, but an NVS commit is a cache-disabling flash write
// that stalls both cores — and it ran right before the app built and slid in. Bumps are queued and
// committed back at home, a moment after the app closes: a flash write while an app runs stalls it
// (audible in games: a 50 ms audio gap) and can starve the display's framebuffer DMA, which shows
// as a blue flash. usage_get() folds pending ones in so ranking never lags.
constexpr int      kUsagePendN     = 6;
constexpr uint32_t kUsageCommitMs  = 2500;
struct UsagePend { char key[16]; int n; };
UsagePend   s_usage_pend[kUsagePendN];
int         s_usage_pend_n = 0;
lv_timer_t *s_usage_timer = nullptr;

void usage_flush(void) {
    for (int i = 0; i < s_usage_pend_n; i++)
        nv_config_set_int(s_usage_pend[i].key,
                          nv_config_get_int(s_usage_pend[i].key, 0) + s_usage_pend[i].n);
    s_usage_pend_n = 0;
}
void usage_flush_cb(lv_timer_t *) {
    s_usage_timer = nullptr;   // one-shot: LVGL deletes the timer after this returns
    if (s_app) return;         // an app is open: close_app() schedules the commit
    usage_flush();
}
void usage_schedule(void) {
    if (!s_usage_pend_n) return;
    if (s_usage_timer) {
        lv_timer_reset(s_usage_timer);
    } else if ((s_usage_timer = lv_timer_create(usage_flush_cb, kUsageCommitMs, nullptr))) {
        lv_timer_set_repeat_count(s_usage_timer, 1);
    }
}

uint32_t usage_get(const NvApp *a) {
    char key[16];
    snprintf(key, sizeof key, kUsageKeyFmt, a->id);
    int n = nv_config_get_int(key, 0);
    for (int i = 0; i < s_usage_pend_n; i++)
        if (strcmp(s_usage_pend[i].key, key) == 0) n += s_usage_pend[i].n;
    return (uint32_t)n;
}

void usage_bump(const NvApp *a) {
    char key[16];
    snprintf(key, sizeof key, kUsageKeyFmt, a->id);
    int i = 0;
    while (i < s_usage_pend_n && strcmp(s_usage_pend[i].key, key) != 0) i++;
    if (i == s_usage_pend_n) {
        if (s_usage_pend_n == kUsagePendN) usage_flush();   // queue full: commit now (rare)
        i = s_usage_pend_n++;
        lv_snprintf(s_usage_pend[i].key, sizeof s_usage_pend[i].key, "%s", key);
        s_usage_pend[i].n = 0;
    }
    s_usage_pend[i].n++;
    usage_schedule();          // a bump outside an app (none today) commits at once too
}

// Top-N registry indices by launch count (insertion sort into a tiny fixed array). Ties and
// never-launched apps fall back to registry order, so the dock is full from the first boot.
void dock_rank(int out[kDockN], int *out_n) {
    uint32_t best[kDockN];
    int n = 0;
    const int napp = nv_app_count();
    for (int i = 0; i < napp; i++) {
        const NvApp *ai = nv_app_at(i);
        // WASM apps/games never auto-rank into the smart dock — they live in Apps. Only WASM tiles
        // carry a record in NvApp.user (the icon compare used to miss per-app icons / nv_icon_wgame).
        if (ai->user != nullptr) continue;
        const uint32_t c = usage_get(ai);
        int pos = n;
        while (pos > 0 && c > best[pos - 1]) pos--;
        if (pos >= kDockN) continue;
        const int last = (n < kDockN) ? n : kDockN - 1;
        for (int j = last; j > pos; j--) {
            best[j] = best[j - 1];
            out[j]  = out[j - 1];
        }
        best[pos] = c;
        out[pos]  = i;
        if (n < kDockN) n++;
    }
    *out_n = n;
}

void dock_launch_cb(lv_event_t *e) {
    open_app(nv_app_at((int)(intptr_t)lv_event_get_user_data(e)));
}

void build_dock(void) {
    int idx[kDockN];
    int n = 0;
    dock_rank(idx, &n);
    if (!n || !s_launcher) return;
    const NvTheme *th = nv_theme_get();

    s_dock = lv_obj_create(s_launcher);
    lv_obj_remove_style_all(s_dock);
    lv_obj_set_size(s_dock, LV_SIZE_CONTENT, kDockH);
    lv_obj_align(s_dock, LV_ALIGN_BOTTOM_MID, 0, -kDockMarg);
    lv_obj_set_style_radius(s_dock, kDockH / 2, 0);
    lv_obj_set_style_bg_color(s_dock, th->surface, 0);
    lv_obj_set_style_bg_opa(s_dock, LV_OPA_80, 0);
    lv_obj_set_style_border_width(s_dock, 1, 0);
    lv_obj_set_style_border_color(s_dock, th->surface3, 0);
    lv_obj_set_style_pad_hor(s_dock, kSp4, 0);
    lv_obj_set_style_pad_column(s_dock, kSp3, 0);
    lv_obj_set_flex_flow(s_dock, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_dock, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(s_dock, LV_OBJ_FLAG_SCROLLABLE);

    for (int i = 0; i < n; i++) {
        const NvApp *a = nv_app_at(idx[i]);
        if (!a) continue;
        lv_obj_t *cell = lv_obj_create(s_dock);   // tap cell clips the 80px icon box to 56px
        lv_obj_remove_style_all(cell);
        lv_obj_set_size(cell, kDockIcon, kDockIcon);
        lv_obj_set_style_radius(cell, kRadSm, 0);
        lv_obj_set_style_bg_opa(cell, LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_color(cell, th->text_strong, LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(cell, LV_OPA_10, LV_STATE_PRESSED);
        lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(cell, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(cell, dock_launch_cb, LV_EVENT_CLICKED, (void *)(intptr_t)idx[i]);

        lv_obj_t *img = lv_image_create(cell);
        img_set_icon_sized(img, a, kDockIcon);   // pre-shrunk 80 -> 56 px (no per-frame transform)
        lv_obj_center(img);
        lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
    }
}

// Cheap re-rank: the pill is a handful of objects, so delete + rebuild beats bookkeeping.
void dock_refresh(void) {
    if (s_dock) {
        lv_obj_delete(s_dock);
        s_dock = nullptr;
    }
    build_dock();
}

// -------------------------------------------------------------- recents (task switcher)
// A recency-ordered overlay (most-recent first) opened by the bottom-edge swipe at home.
// Complements the smart dock (which ranks by frequency): recents answers "what was I just in".
int s_recents[kRecentsN];
int s_recents_n = 0;
lv_obj_t *s_recents_ov = nullptr;   // full-screen overlay while open; nullptr when closed

// Recents previews live in a small PSRAM cache fed straight from close_app's framebuffer grab, so
// opening Recents normally touches no SD at all (it used to fopen+fread up to 6 x 36.6 KB inside
// the bottom-swipe callback). The SD copy still carries previews across reboots: a miss (first
// Recents after boot) reads the file once and keeps it. LRU by use; LVGL thread only. A slot is
// only ever overwritten when evicted, never while the overlay shows it (every card touched while
// building the overlay is newer than any eviction victim, and the cache outsizes the card count).
// The slots are one slab allocated at SystemUI start and never freed: a buffer allocated per app
// close sat right behind the closing app's big buffers (the grab runs before teardown) and, once
// those were freed, split the free PSRAM — after a long session the camera found no 4 MB block.
constexpr int    kThumbCacheN = kRecentsN + 2;
constexpr size_t kThumbBytes  = (size_t)kThumbW * kThumbH * 2;   // multiple of 64: slots stay aligned
struct ThumbCache { char id[32]; uint8_t *px; bool valid; uint32_t used; };
NV_PSRAM_BSS ThumbCache s_thumb_cache[kThumbCacheN];
uint32_t s_thumb_clock = 0;

void thumb_init(void) {
    if (s_thumb_cache[0].px) return;
    auto *slab = (uint8_t *)heap_caps_aligned_calloc(64, kThumbCacheN, kThumbBytes,
                                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!slab) { NV_LOGW(TAG, "Recents previews off: no PSRAM for the slab"); return; }
    for (int i = 0; i < kThumbCacheN; i++) s_thumb_cache[i] = {"", slab + (size_t)i * kThumbBytes, false, 0};
}

uint8_t *thumb_get(const char *id) {
    for (ThumbCache &t : s_thumb_cache)
        if (t.valid && strncmp(t.id, id, sizeof t.id) == 0) { t.used = ++s_thumb_clock; return t.px; }
    return nullptr;
}
uint8_t *thumb_slot(const char *id) {   // the slot for id: its own, an empty one, or the LRU
    if (!s_thumb_cache[0].px) return nullptr;
    ThumbCache *slot = nullptr;
    for (ThumbCache &t : s_thumb_cache)
        if (t.id[0] && strncmp(t.id, id, sizeof t.id) == 0) { slot = &t; break; }
    if (!slot) {
        for (ThumbCache &t : s_thumb_cache)
            if (!slot || !t.valid || (slot->valid && t.used < slot->used)) { slot = &t; if (!t.valid) break; }
    }
    lv_snprintf(slot->id, sizeof slot->id, "%s", id);
    slot->valid = false;   // being refilled: never shown half-written
    slot->used = ++s_thumb_clock;
    return slot->px;
}
void thumb_commit(const char *id, bool ok) {
    for (ThumbCache &t : s_thumb_cache)
        if (t.id[0] && strncmp(t.id, id, sizeof t.id) == 0) { t.valid = ok; if (!ok) t.id[0] = 0; return; }
}

int app_index(const NvApp *a) {
    const int n = nv_app_count();
    for (int i = 0; i < n; i++) if (nv_app_at(i) == a) return i;
    return -1;
}

void recents_push(const NvApp *a) {
    const int idx = app_index(a);
    if (idx < 0) return;
    int tmp[kRecentsN];
    int w = 0;
    tmp[w++] = idx;                                    // new front
    for (int i = 0; i < s_recents_n && w < kRecentsN; i++)
        if (s_recents[i] != idx) tmp[w++] = s_recents[i];  // keep the rest, deduped
    s_recents_n = w;
    for (int i = 0; i < w; i++) s_recents[i] = tmp[i];
}

// Scrim / card taps fire from the overlay or a child of it: close (then open the picked app) one
// LVGL loop later, like search_close_deferred. A direct recents_close() drops a pending one.
bool s_recents_pending = false;
int  s_recents_open = -1;   // registry index to open once the deferred close ran (-1 = none)
void recents_close_apply(void *);
void recents_close(void) {
    if (s_recents_pending) {
        lv_async_call_cancel(recents_close_apply, nullptr);
        s_recents_pending = false;
        s_recents_open = -1;
    }
    if (!s_recents_ov) return;
    lv_obj_delete(s_recents_ov);   // canvases reference thumb-cache buffers, which stay cached
    s_recents_ov = nullptr;
    nv_gesture_raise();   // keep the edge strips above whatever is now top-most
}
void recents_close_apply(void *) {
    s_recents_pending = false;
    const int idx = s_recents_open;
    s_recents_open = -1;
    recents_close();
    if (idx >= 0) open_app(nv_app_at(idx));
}
void recents_close_deferred(int open_idx) {
    if (s_recents_pending || !s_recents_ov) return;
    if (lv_async_call(recents_close_apply, nullptr) == LV_RESULT_OK) {
        s_recents_pending = true;
        s_recents_open = open_idx;
    }
}
void recents_scrim_cb(lv_event_t *) { recents_close_deferred(-1); }
void recents_card_cb(lv_event_t *e) {
    recents_close_deferred((int)(intptr_t)lv_event_get_user_data(e));
}

void open_recents(void) {
    if (s_recents_ov || s_app || s_shade_open) return;   // only from a clean home
    const NvTheme *th = nv_theme_get();

    s_recents_ov = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_recents_ov);
    lv_obj_set_size(s_recents_ov, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_bg_color(s_recents_ov, th->scrim, 0);
    lv_obj_set_style_bg_opa(s_recents_ov, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_recents_ov, LV_OBJ_FLAG_CLICKABLE);   // tap the backdrop to dismiss
    lv_obj_remove_flag(s_recents_ov, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_recents_ov, recents_scrim_cb, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *title = lv_label_create(s_recents_ov);
    lv_label_set_text(title, nv_tr(NV_STR_RECENTS));
    lv_obj_set_style_text_font(title, &nv_font_20, 0);
    lv_obj_set_style_text_color(title, th->text_strong, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, kStatusH + kSp4);

    if (s_recents_n == 0) {
        lv_obj_t *empty = lv_label_create(s_recents_ov);
        lv_label_set_text(empty, nv_tr(NV_STR_NO_RECENTS));
        lv_obj_set_style_text_color(empty, th->text_dim, 0);
        lv_obj_center(empty);
        nv_focus_prefer(s_recents_ov);   // keys act on the overlay, not the launcher under it
        return;
    }

    // Horizontal, center-snapped strip of app cards (most-recent first).
    lv_obj_t *row = lv_obj_create(s_recents_ov);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, lv_pct(100), 240);
    lv_obj_center(row);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, kSp4, 0);
    lv_obj_set_style_pad_hor(row, kHomeInset, 0);
    lv_obj_set_scroll_dir(row, LV_DIR_HOR);
    lv_obj_set_scroll_snap_x(row, LV_SCROLL_SNAP_CENTER);

    for (int i = 0; i < s_recents_n; i++) {
        const NvApp *a = nv_app_at(s_recents[i]);
        if (!a) continue;
        lv_obj_t *card = lv_obj_create(row);
        lv_obj_remove_style_all(card);
        lv_obj_set_size(card, 200, 220);
        lv_obj_set_style_radius(card, kRadMd, 0);
        lv_obj_set_style_bg_color(card, th->surface, 0);
        lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(card, 1, 0);
        lv_obj_set_style_border_color(card, th->surface3, 0);
        lv_obj_set_style_pad_all(card, kSp4, 0);
        lv_obj_set_style_pad_row(card, kSp3, 0);
        lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(card, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(card, recents_card_cb, LV_EVENT_CLICKED, (void *)(intptr_t)s_recents[i]);

        // Preview: the app's last-screen thumbnail if one was captured on exit, else its icon.
        // RAM cache first; the SD copy is read at most once per app per boot.
        uint8_t *tb = a->id ? thumb_get(a->id) : nullptr;
        if (!tb && a->id && nv_sd_is_mounted()) {
            char tp[96];
            snprintf(tp, sizeof tp, "/sdcard/nucleos/recents/%s.bin", a->id);
            if (FILE *tf = fopen(tp, "rb")) {
                tb = thumb_slot(a->id);
                const bool ok = tb && fread(tb, 1, kThumbBytes, tf) == kThumbBytes;
                fclose(tf);
                thumb_commit(a->id, ok);
                if (!ok) tb = nullptr;
            }
        }
        if (tb) {
            // NOTE: no radius/clip_corner here — clip_corner hangs the P4 software renderer
            // (see the draw-layers WDT lesson). Square preview is fine.
            lv_obj_t *cv = lv_canvas_create(card);
            lv_canvas_set_buffer(cv, tb, kThumbW, kThumbH, LV_COLOR_FORMAT_RGB565);
            lv_obj_remove_flag(cv, LV_OBJ_FLAG_CLICKABLE);
        } else {
            lv_obj_t *img = lv_image_create(card);
            lv_image_set_src(img, app_icon(a));
            lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
        }

        lv_obj_t *nm = lv_label_create(card);
        lv_label_set_text(nm, app_label(a));
        lv_obj_set_style_text_color(nm, th->text_strong, 0);
    }
}

// -------------------------------------------------------------- launcher grid math
// Recompute the grid for the CURRENT orientation. Verified fits (dock + dots band below):
//   landscape 1024x566: padL 24, 6 cols span 976; rows end at 442; dots ~478; dock 488..552
//   portrait   600x990: padL 52, 3 cols span 496; rows end at 886; dots ~902; dock 912..976
void grid_compute(void) {
    const int W = LV_HOR_RES;
    const bool portrait = LV_VER_RES > W;
    s_g.cols  = portrait ? 3 : 6;
    s_g.rows  = portrait ? 6 : 3;
    s_g.cellW = portrait ? 180 : 168;
    s_g.cellH = portrait ? 140 : 128;
    s_g.padT  = 64;   // leaves room for the search pill (44px @ y10)
    s_g.padL  = (W - ((s_g.cols - 1) * s_g.cellW + kTileW)) / 2;
    s_g.cap   = s_g.cols * s_g.rows;
}

// slot -> tile top-left in STRIP coords (each page occupies one screen-width of the strip).
void slot_xy(int slot, int *x, int *y) {
    const int page  = slot / s_g.cap;
    const int local = slot % s_g.cap;
    *x = page * LV_HOR_RES + s_g.padL + (local % s_g.cols) * s_g.cellW;
    *y = s_g.padT + (local / s_g.cols) * s_g.cellH;
}

int nearest_slot(int px, int py) {
    // px,py = dragged tile's current top-left in STRIP coords.
    // Clamp numerators non-negative first so integer division rounds half-up cleanly
    // (truncation-toward-zero would bias when dragged left of / above the origin).
    if (px < 0) px = 0;
    int page = px / LV_HOR_RES;
    if (page > s_pages - 1) page = s_pages - 1;
    int nx = px - page * LV_HOR_RES - s_g.padL; if (nx < 0) nx = 0;
    int ny = py - s_g.padT;                     if (ny < 0) ny = 0;
    int col = (nx + s_g.cellW / 2) / s_g.cellW;
    if (col > s_g.cols - 1) col = s_g.cols - 1;
    int row = (ny + s_g.cellH / 2) / s_g.cellH;
    if (row > s_g.rows - 1) row = s_g.rows - 1;
    int t = page * s_g.cap + row * s_g.cols + col;
    if (t >= s_tile_n) t = s_tile_n - 1;
    return t;
}

// -------------------------------------------------------------- launcher order persistence
// Every id fits the NVS string limit, separators included (ids are at most 31 chars).
static_assert(kMaxEntries * 32 < (int)kOrdBlobCap, "launcher order must fit one NVS string");

void order_save(void);   // fwd: the one-time migration saves from order_load

// Registry index of the app with this id (`len` chars, not NUL-terminated), -1 if none.
int app_index_of(const char *id, size_t len) {
    const int napp = nv_app_count();
    for (int i = 0; i < napp; i++) {
        const NvApp *a = nv_app_at(i);
        if (a && a->id && strlen(a->id) == len && memcmp(a->id, id, len) == 0) return i;
    }
    return -1;
}

// Calls fn(token, len) for each comma-separated token of `s`.
template <typename Fn> void each_token(const char *s, Fn fn) {
    while (*s) {
        const char *e = strchr(s, ',');
        const size_t len = e ? (size_t)(e - s) : strlen(s);
        if (len) fn(s, len);
        if (!e) break;
        s = e + 1;
    }
}

// Schema v3. Folders load first (members resolved by id against the registry, no duplicates),
// then the entry list; unknown ids and invalid records are dropped and every unreferenced app is
// appended, so registry growth (an OTA or a store install adds an app) or a corrupt record can
// never lose an icon. Without v3 data the v2 (indices) or v1 records are read once against the
// current registry and saved again as ids.
void order_load(void) {
    const int napp = nv_app_count();
    bool used[kMaxApps] = {false};
    // Apps without a home icon (terminal tools) count as placed: no entry, folder or orphan slot
    // takes them, and the next order_save() drops any saved by an older build.
    for (int i = 0; i < napp; i++) used[i] = !nv_app_on_home(nv_app_at(i));
    char *blob = (char *)heap_caps_malloc(kOrdBlobCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool v3 = false;
    if (blob) {
        nv_config_get_str(kOrdListKey, "\x01", blob, kOrdBlobCap);   // sentinel: key absent
        v3 = blob[0] != '\x01';
    }
    // Out of memory: the registry order for this session. Reading the legacy records instead could
    // save a stale v2 order over a newer v3 one.
    const bool legacy = blob && !v3;
    bool migrate = false;   // set when v2 / v1 data was found (a fresh device saves nothing)

    // ---- folders (id == array index; n == 0 marks a free record) ----
    for (int f = 0; f < kMaxFolders; f++) {
        Folder *fo = &s_folders[f];
        fo->n = 0;
        fo->name[0] = '\0';
        char key[16];
        if (v3) {
            char members[kFolderCap * 32];
            snprintf(key, sizeof key, kFolderListFmt, f);
            nv_config_get_str(key, "", members, sizeof members);
            each_token(members, [&](const char *id, size_t len) {
                const int v = app_index_of(id, len);
                if (v >= 0 && !used[v] && fo->n < kFolderCap) { fo->mem[fo->n++] = v; used[v] = true; }
            });
        } else if (legacy) {
            snprintf(key, sizeof key, kFolderNFmt, f);
            int n = nv_config_get_int(key, 0);
            if (n < 2) continue;                     // a real folder has >= 2 members
            if (n > kFolderCap) n = kFolderCap;
            migrate = true;
            for (int m = 0; m < n; m++) {
                snprintf(key, sizeof key, kFolderMemFmt, f, m);
                const int v = nv_config_get_int(key, -1);
                if (v >= 0 && v < napp && !used[v]) { fo->mem[fo->n++] = v; used[v] = true; }
            }
        }
        if (fo->n < 2) {                         // decayed below a real folder: dissolve
            for (int m = 0; m < fo->n; m++) used[fo->mem[m]] = false;
            fo->n = 0;
            continue;
        }
        snprintf(key, sizeof key, kFolderNameFmt, f);
        nv_config_get_str(key, nv_tr(NV_STR_FOLDER), fo->name, sizeof fo->name);
    }

    // ---- entries ----
    int n = 0;
    bool fseen[kMaxFolders] = {false};
    auto add_folder = [&](int f) {
        if (f >= 0 && f < kMaxFolders && s_folders[f].n >= 2 && !fseen[f] && n < kMaxEntries) {
            fseen[f] = true;
            s_order[n++] = kEntFolder + f;
        }
    };
    auto add_app = [&](int v) {
        if (v >= 0 && v < napp && !used[v] && n < kMaxEntries) { used[v] = true; s_order[n++] = v; }
    };
    const int persisted = legacy ? nv_config_get_int(kOrdCountKey, -1) : -1;
    if (v3) {
        each_token(blob, [&](const char *id, size_t len) {
            if (id[0] == '#') add_folder(len > 1 ? atoi(id + 1) : -1);   // '#f' token (atoi stops at ',')
            else add_app(app_index_of(id, len));
        });
    } else if (persisted >= 0) {
        // LEGACY v2: registry indices, valid against the registry of the boot that wrote them.
        migrate = true;
        const int lim = persisted > kMaxEntries ? kMaxEntries : persisted;
        for (int i = 0; i < lim; i++) {
            char key[16];
            snprintf(key, sizeof key, kOrdEntryFmt, i);
            const int v = nv_config_get_int(key, -1);
            if (v >= kEntFolder) add_folder(v - kEntFolder);
            else add_app(v);
        }
    } else if (legacy) {
        // LEGACY v1 migration: "lord%d" was a plain app permutation (no folders).
        for (int i = 0; i < napp && i < kMaxEntries; i++) {
            char key[8];
            snprintf(key, sizeof key, kOrderKeyFmt, i);
            const int v = nv_config_get_int(key, -1);
            if (v >= 0) migrate = true;
            add_app(v);
        }
    }
    free(blob);
    // Orphans go at the end: folders with valid members but no slot, then unreferenced apps.
    for (int f = 0; f < kMaxFolders; f++) add_folder(f);
    for (int a = 0; a < napp; a++) add_app(a);

    s_tile_n = n;
    if (migrate) order_save();   // once: from now on the order is kept by app id
    s_pages = (n + s_g.cap - 1) / s_g.cap;
    if (s_pages < 1) s_pages = 1;
    if (s_pages > kMaxPages) s_pages = kMaxPages;   // defensive; kMaxEntries fits kMaxPages
    // Resume on the last-viewed page — from NVS once per boot only. Later rebuilds (theme, lang,
    // rotation, folder edits) keep the in-memory page: the NVS copy is saved lazily (lpage_save_later)
    // and may lag the page the user is actually on.
    static bool s_page_restored = false;
    if (!s_page_restored) {
        s_page = nv_config_get_int("lpage", s_page);
        s_page_restored = true;
    }
    if (s_page > s_pages - 1) s_page = s_pages - 1;
    if (s_page < 0) s_page = 0;
}

// Write-if-changed: every nv_config_set_int is an NVS commit (a cache-disabling flash write that
// stalls both cores), and exit_edit_mode() saves after EVERY long-press/drag session — up to ~130
// commits even when nothing moved. Reading first costs a hash lookup, not a flash erase.
void set_int_if_changed(const char *key, int v) {
    if (nv_config_get_int(key, -0x7fffffff) != v) nv_config_set_int(key, v);
}
void set_str_if_changed(const char *key, const char *v) {
    char cur[32];
    nv_config_get_str(key, "\x01", cur, sizeof cur);   // sentinel default: "absent" != any real name
    if (strcmp(cur, v) != 0) nv_config_set_str(key, v);
}
// Same for the id lists, compared through `scratch` (kOrdBlobCap bytes). `absent` is what a missing
// key counts as: "" for a folder (a free record needs no write), a sentinel for the entry list.
void set_list_if_changed(const char *key, const char *v, char *scratch, const char *absent) {
    nv_config_get_str(key, absent, scratch, kOrdBlobCap);
    if (strcmp(scratch, v) != 0) nv_config_set_str(key, v);
}

// Appends the id of registry app `v` (or "#f" for a folder entry) to `out`, comma-separated.
// An app without an id can't be kept: it comes back as an orphan at the end.
void list_add(char *out, size_t &o, int v) {
    char tok[40];
    if (v >= kEntFolder) {
        snprintf(tok, sizeof tok, "#%d", v - kEntFolder);
    } else {
        const NvApp *a = nv_app_at(v);
        if (!a || !a->id || !a->id[0] || strchr(a->id, ',') || strlen(a->id) >= sizeof tok) return;
        snprintf(tok, sizeof tok, "%s", a->id);
    }
    const size_t len = strlen(tok);
    if (o + len + 2 > kOrdBlobCap) return;
    if (o) out[o++] = ',';
    memcpy(out + o, tok, len + 1);
    o += len;
}

void order_save(void) {
    char *list = (char *)heap_caps_malloc(2 * kOrdBlobCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!list) return;
    char *scratch = list + kOrdBlobCap;
    size_t o = 0;
    list[0] = '\0';
    for (int i = 0; i < s_tile_n; i++) list_add(list, o, s_order[i]);
    set_list_if_changed(kOrdListKey, list, scratch, "\x01");
    char key[16];
    for (int f = 0; f < kMaxFolders; f++) {
        o = 0;
        list[0] = '\0';
        for (int m = 0; m < s_folders[f].n; m++) list_add(list, o, s_folders[f].mem[m]);
        snprintf(key, sizeof key, kFolderListFmt, f);
        set_list_if_changed(key, list, scratch, "");
        if (s_folders[f].n) {
            snprintf(key, sizeof key, kFolderNameFmt, f);
            set_str_if_changed(key, s_folders[f].name);
        }
    }
    free(list);
}

// -------------------------------------------------------------- tile positioning / relayout
void anim_set_x(void *var, int32_t v) { lv_obj_set_x((lv_obj_t *)var, v); }
void anim_set_y(void *var, int32_t v) { lv_obj_set_y((lv_obj_t *)var, v); }

void tile_apply_pos(int slot, bool animate) {
    lv_obj_t *tile = s_tiles[slot];
    if (!tile) return;
    lv_obj_set_user_data(tile, (void *)(intptr_t)slot);  // slot is authoritative; keep it current
    int x, y;
    slot_xy(slot, &x, &y);
    if (!animate) {
        lv_obj_set_pos(tile, x, y);
        return;
    }
    // Already resting at the target slot: skip the anim. commit_reorder() calls relayout_all()
    // on every slot boundary the finger crosses; without this guard all 18 tiles fire an x+y
    // anim each pass (36 anims), even the ones that never move — an anim storm the P4 software
    // renderer chokes on.
    if (lv_obj_get_x_aligned(tile) == x && lv_obj_get_y_aligned(tile) == y) return;

    lv_anim_t ax;
    lv_anim_init(&ax);
    lv_anim_set_var(&ax, tile);
    lv_anim_set_exec_cb(&ax, anim_set_x);
    lv_anim_set_values(&ax, lv_obj_get_x_aligned(tile), x);
    lv_anim_set_duration(&ax, kSnapDurMs);
    lv_anim_set_path_cb(&ax, lv_anim_path_ease_out);
    lv_anim_start(&ax);

    lv_anim_t ay;
    lv_anim_init(&ay);
    lv_anim_set_var(&ay, tile);
    lv_anim_set_exec_cb(&ay, anim_set_y);
    lv_anim_set_values(&ay, lv_obj_get_y_aligned(tile), y);
    lv_anim_set_duration(&ay, kSnapDurMs);
    lv_anim_set_path_cb(&ay, lv_anim_path_ease_out);
    lv_anim_start(&ay);
}

void relayout_all(bool animate) {
    for (int slot = 0; slot < s_tile_n; slot++) {
        // The actively-dragged tile follows the finger; don't animate it out from under the drag.
        // Its user_data/slot is still refreshed so it lands on the right slot after release/exit.
        if (animate && slot == s_drag_slot) {
            lv_obj_set_user_data(s_tiles[slot], (void *)(intptr_t)slot);
            continue;
        }
        tile_apply_pos(slot, animate);
    }
}

// -------------------------------------------------------------- pages (slide + dots)
void dots_update(void) {
    if (!s_dots) return;
    const NvTheme *th = nv_theme_get();
    const int n = (int)lv_obj_get_child_count(s_dots);
    for (int i = 0; i < n; i++) {
        lv_obj_t *d = lv_obj_get_child(s_dots, i);
        lv_obj_set_style_bg_color(d, i == s_page ? th->accent : th->text_dim, 0);
        lv_obj_set_style_bg_opa(d, i == s_page ? LV_OPA_COVER : LV_OPA_40, 0);
    }
}

// Persist the current page for the next boot, off the interaction path: an NVS commit is a
// cache-disabling flash write that stalls both cores, and strip_goto() used to issue it at the
// very start of the slide animation (a guaranteed hitch on every page turn). Debounced so a burst
// of flips writes once, after the strip has settled.
lv_timer_t *s_lpage_timer = nullptr;
void lpage_save_cb(lv_timer_t *) {
    s_lpage_timer = nullptr;              // one-shot: LVGL deletes the timer after this returns
    set_int_if_changed("lpage", s_page);
}
void lpage_save_later(void) {
    if (s_lpage_timer) { lv_timer_reset(s_lpage_timer); return; }
    s_lpage_timer = lv_timer_create(lpage_save_cb, 1500, nullptr);
    if (s_lpage_timer) lv_timer_set_repeat_count(s_lpage_timer, 1);
}

// Slide the strip to a page (x-position animation — layer-free, same as tile snapping). `ms` is
// the slide duration; the pager passes a shorter one when the finger already did most of the work.
void strip_goto_ms(int page, uint32_t ms) {
    if (!s_strip) return;
    if (page < 0) page = 0;
    if (page > s_pages - 1) page = s_pages - 1;
    if (page != s_page) {
        lpage_save_later();                 // resume here next boot (deferred flash write)
        if (ms) nv_audio_click();           // page-turn tick (honors the key-click pref)
    }
    s_page = page;
    const int target = -page * LV_HOR_RES;
    lv_anim_delete(s_strip, anim_set_x);
    const int from = lv_obj_get_x_aligned(s_strip);
    if (!ms || from == target) {
        lv_obj_set_x(s_strip, target);
    } else {
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_strip);
        lv_anim_set_exec_cb(&a, anim_set_x);
        lv_anim_set_values(&a, from, target);
        lv_anim_set_duration(&a, ms);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
    }
    dots_update();
}
void strip_goto(int page, bool animate) { strip_goto_ms(page, animate ? kPageAnimMs : 0); }

void dot_clicked(lv_event_t *e) {
    strip_goto((int)(intptr_t)lv_event_get_user_data(e), true);
}

// Highlight the armed folder-merge target (accent border only — layer-free).
void merge_mark(int slot, bool on) {
    if (slot < 0 || slot >= kMaxEntries || !s_tiles[slot]) return;
    lv_obj_set_style_border_width(s_tiles[slot], on ? 2 : 0, 0);
    lv_obj_set_style_border_color(s_tiles[slot], nv_theme_get()->accent, 0);
}

// -------------------------------------------------------------- drag plate (rearrange cue)
// While a drag/merge is in progress every tile shows an opaque plate behind its icon. Two jobs:
// it's the "you can rearrange now" cue (replacing the old jiggle wobble the P4 renderer couldn't
// keep up with), and it turns the per-frame wallpaper recomposite under each moving tile into a
// cheap solid fill — the SW renderer can't afford the PSRAM wallpaper reblit on the visible tiles
// at 30 fps. Shown only during an active drag; cleared the instant it ends. Icons at rest sit
// transparent over the wallpaper, no box.
void plate_all(bool on) {
    const NvTheme *th = nv_theme_get();
    for (int slot = 0; slot < s_tile_n; slot++) {
        lv_obj_t *t = s_tiles[slot];
        if (!t) continue;
        if (on) {
            lv_obj_set_style_bg_color(t, th->surface, 0);
            lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
            // The dragged tile is held down (LV_STATE_PRESSED); override the faint press
            // highlight so its box stays solid like the rest.
            lv_obj_set_style_bg_color(t, th->surface, LV_STATE_PRESSED);
            lv_obj_set_style_bg_opa(t, LV_OPA_COVER, LV_STATE_PRESSED);
        } else {
            lv_obj_set_style_bg_opa(t, LV_OPA_TRANSP, 0);       // transparent over the wallpaper
            lv_obj_set_style_bg_color(t, th->text_strong, LV_STATE_PRESSED);  // restore the
            lv_obj_set_style_bg_opa(t, LV_OPA_10, LV_STATE_PRESSED);          // normal tap highlight
        }
    }
}

// -------------------------------------------------------------- edit-mode enter / exit
// Edit mode itself is now invisible (no wobble, no box): the box appears per-drag via plate_all()
// and clears on release, so tiles at rest look identical to normal home.
void enter_edit_mode(void) {
    if (s_launcher_edit) return;
    s_launcher_edit = true;
    NV_LOGI(TAG, "launcher edit mode ON");
}

void exit_edit_mode(void) {
    if (!s_launcher_edit) return;
    s_launcher_edit = false;
    s_drag_slot = -1;
    merge_mark(s_merge_slot, false);
    s_merge_slot = -1;
    s_edge_since = 0;
    s_reorder_pending = -1;
    s_reorder_since   = 0;
    plate_all(false);  // clear any lingering drag plate + restore the normal tap highlight
    for (int slot = 0; slot < s_tile_n; slot++) {
        lv_obj_t *tile = s_tiles[slot];
        if (!tile) continue;
        lv_anim_delete(tile, anim_set_x);  // kill any in-flight snap so the set_pos below wins
        lv_anim_delete(tile, anim_set_y);
    }
    relayout_all(false);  // snap any half-dragged tile back to its exact slot, no anim
    order_save();
    NV_LOGI(TAG, "launcher edit mode OFF (order saved)");
}

// -------------------------------------------------------------- reorder (drag-insert)
void commit_reorder(int from, int to) {
    if (from == to) {
        relayout_all(true);  // settle
        return;
    }
    int app = s_order[from];
    lv_obj_t *tile = s_tiles[from];
    if (to > from) {
        for (int i = from; i < to; i++) {
            s_order[i] = s_order[i + 1];
            s_tiles[i] = s_tiles[i + 1];
        }
    } else {  // to < from
        for (int i = from; i > to; i--) {
            s_order[i] = s_order[i - 1];
            s_tiles[i] = s_tiles[i - 1];
        }
    }
    s_order[to] = app;
    s_tiles[to] = tile;
    relayout_all(true);  // animate every tile (incl. shifted neighbors) to its new slot
}

// -------------------------------------------------------------- folder merge (drag app onto tile)
int s_pending_merge_from = -1, s_pending_merge_to = -1;

// A drop on slot t merges INTO it iff the dragged tile's center sits close to t's center
// (otherwise it's a plain reorder) and the model allows it: only apps can be dropped; the
// target may be an app (new folder — needs a free record) or a folder with room left.
int merge_target(int from, lv_obj_t *tile) {
    if (entry_is_folder(s_order[from])) return -1;          // folders don't nest
    const int cx = lv_obj_get_x_aligned(tile) + kTileW / 2;
    const int cy = lv_obj_get_y_aligned(tile) + kTileH / 2;
    const int t = nearest_slot(lv_obj_get_x_aligned(tile), lv_obj_get_y_aligned(tile));
    if (t == from || t < 0 || t >= s_tile_n) return -1;
    int tx, ty;
    slot_xy(t, &tx, &ty);
    if (LV_ABS(cx - (tx + kTileW / 2)) > kTileW / 2) return -1;   // generous centre zone: hovering
    if (LV_ABS(cy - (ty + kTileH / 2)) > kTileH / 2) return -1;   // a tile leans toward merge

    const Folder *fo = entry_folder(s_order[t]);
    if (fo) return fo->n < kFolderCap ? t : -1;
    for (int f = 0; f < kMaxFolders; f++)
        if (!s_folders[f].n) return t;                      // a free record exists
    return -1;
}

// Deferred via lv_async_call: mutates the model then rebuilds the launcher. The drop event
// fired on a tile this rebuild deletes, so doing it inline would free the object mid-event.
void merge_apply_async(void *) {
    const int from = s_pending_merge_from, to = s_pending_merge_to;
    s_pending_merge_from = s_pending_merge_to = -1;
    if (from < 0 || to < 0 || from >= s_tile_n || to >= s_tile_n || from == to) return;
    const int app = s_order[from];
    if (entry_is_folder(app)) return;
    Folder *fo = entry_folder(s_order[to]);
    if (!fo) {                                   // app onto app: allocate a folder record
        int f = 0;
        while (f < kMaxFolders && s_folders[f].n) f++;
        if (f == kMaxFolders) return;
        fo = &s_folders[f];
        lv_snprintf(fo->name, sizeof fo->name, "%s", nv_tr(NV_STR_FOLDER));
        fo->mem[0] = s_order[to];
        fo->n = 1;
        s_order[to] = kEntFolder + f;
    }
    if (fo->n >= kFolderCap) return;             // guard (merge_target already vetoed this)
    fo->mem[fo->n++] = app;
    for (int i = from; i < s_tile_n - 1; i++) s_order[i] = s_order[i + 1];  // close the gap
    s_tile_n--;
    order_save();
    rebuild_launcher();                          // exits edit mode; pages recount
    NV_LOGI(TAG, "folder merge: app %d -> '%s' (%d members)", app, fo->name, fo->n);
}

// -------------------------------------------------------------- tap guard (tap vs swipe)
// LVGL 9 still delivers SHORT_CLICKED / CLICKED / LONG_PRESSED to the pressed object after the
// finger has travelled, whenever no scrollable ancestor claimed the drag (lv_indev.c release path
// only checks scroll_obj). So a swipe that started on a launcher icon flipped the page AND opened
// the app on release, and a slow swipe held past the long-press time armed edit mode. LVGL hands
// those events to the indev's own callbacks first, and lv_indev_stop_processing() keeps them from
// reaching the object — so one guard per pointer indev fixes every widget at once. RELEASED is
// never blocked: widgets clear their pressed state there.
constexpr int kTapSlop = 20;           // px of travel before a press stops being a tap (~3 mm)
// Press state per pointer indev (touch, USB/BLE mouse, remote automation): each one has its own
// start point and claim, so a mouse click can't be judged against where the finger went down.
struct PressSt { lv_indev_t *ind; lv_point_t pt; bool claimed; };
NV_PSRAM_BSS PressSt s_press[4];   // zeroed at boot like .bss
PressSt &press_st(lv_indev_t *ind) {
    static PressSt none;                       // outside an indev event (debug dump): claim nothing
    if (!ind) { none = PressSt{}; return none; }
    for (PressSt &st : s_press) if (st.ind == ind) return st;
    for (PressSt &st : s_press) if (!st.ind) { st.ind = ind; return st; }
    return s_press[0];                         // more than 4 pointers: share a slot, like before
}
// The press being handled now (event callbacks run under the indev that produced them).
PressSt &press_cur(void) { return press_st(lv_indev_active()); }
void touch_claim(void) { press_cur().claimed = true; }

// ---- input trace (diagnostics, GET /api/ui/input): the last kInTraceN indev events of every
// pointer indev, captured here because every indev event passes through this callback first.
// Object pointers are recorded with their class/parent chain at dispatch time (valid then) and are
// only compared, never dereferenced, when dumped later.
struct InTrace {
    uint32_t tick; lv_indev_t *ind; uint16_t code; uint8_t stopped; int16_t x, y;
    lv_obj_t *obj, *par, *gpar; const lv_obj_class_t *cls;
};
constexpr int kInTraceN = 40;
NV_PSRAM_BSS InTrace s_intrace[kInTraceN];   // diagnostics, LVGL thread only
int     s_intrace_w = 0;
void intrace_add(lv_indev_t *ind, lv_event_code_t code, lv_point_t p, lv_obj_t *obj, bool stopped) {
    InTrace &t = s_intrace[s_intrace_w++ % kInTraceN];
    t.tick = lv_tick_get(); t.ind = ind; t.code = (uint16_t)code; t.stopped = stopped;
    t.x = (int16_t)p.x; t.y = (int16_t)p.y; t.obj = obj;
    const bool ok = obj && lv_obj_is_valid(obj);
    t.cls  = ok ? lv_obj_get_class(obj) : nullptr;
    t.par  = ok ? lv_obj_get_parent(obj) : nullptr;
    t.gpar = (t.par && lv_obj_is_valid(t.par)) ? lv_obj_get_parent(t.par) : nullptr;
}

void tap_guard_cb(lv_event_t *e) {
    lv_indev_t *ind = (lv_indev_t *)lv_event_get_target(e);
    const lv_event_code_t code = lv_event_get_code(e);
    lv_point_t p;
    lv_indev_get_point(ind, &p);
    lv_obj_t *obj = (lv_obj_t *)lv_event_get_param(e);
    PressSt &st = press_st(ind);
    if (code == LV_EVENT_PRESSED) {
        st.pt = p;
        st.claimed = false;
        nv_focus_clear();                      // touch / mouse took over: hide the keyboard focus ring
        intrace_add(ind, code, p, obj, false);
        return;
    }
    if (code != LV_EVENT_SHORT_CLICKED && code != LV_EVENT_CLICKED &&
        code != LV_EVENT_LONG_PRESSED && code != LV_EVENT_LONG_PRESSED_REPEAT) {
        intrace_add(ind, code, p, obj, false);
        return;
    }
    const int dx = p.x - st.pt.x, dy = p.y - st.pt.y;
    const bool stop = st.claimed || lv_indev_get_gesture_dir(ind) != LV_DIR_NONE ||
                      dx * dx + dy * dy > kTapSlop * kTapSlop;
    intrace_add(ind, code, p, obj, stop);
    if (stop) lv_indev_stop_processing(ind);
}

// Attach the guard to every pointer indev that lacks it. Idempotent and cheap; re-run from the 1 Hz
// sleep tick so indevs created later (USB mouse, the remote-automation pointer) are covered too.
void tap_guard_scan(void) {
    for (lv_indev_t *i = lv_indev_get_next(nullptr); i; i = lv_indev_get_next(i)) {
        if (lv_indev_get_type(i) != LV_INDEV_TYPE_POINTER) continue;
        bool has = false;
        const uint32_t n = lv_indev_get_event_count(i);
        for (uint32_t k = 0; k < n && !has; k++)
            has = lv_event_dsc_get_cb(lv_indev_get_event_dsc(i, k)) == tap_guard_cb;
        if (!has) lv_indev_add_event_cb(i, tap_guard_cb, LV_EVENT_ALL, nullptr);
    }
}

// -------------------------------------------------------------- pager (finger-tracking page swipe)
// The page strip follows the finger as soon as a press turns into a mostly-horizontal drag, then
// settles on release: a flick, or a drag past kPagerCommit of the width, moves one page; anything
// less springs back. Hooked on the tiles, the strip and the launcher background so a swipe can
// start anywhere on the grid. Paging claims the press, so the icon under the finger never
// launches (tap guard). Touching a strip that is still settling catches it mid-slide.
constexpr int kPagerSlop    = 14;     // px before a press is classified horizontal vs vertical
constexpr int kPagerFling   = 6;      // smoothed px per indev read (~16 ms) that counts as a flick
constexpr int kPagerCommitD = 4;      // drag past 1/kPagerCommitD of the width commits the flip
enum PagerMode : uint8_t { PG_IDLE, PG_UNDECIDED, PG_PAGING, PG_OFF };
PagerMode  s_pg_mode = PG_IDLE;
lv_point_t s_pg_start = {0, 0};
int32_t    s_pg_press_x = 0;          // finger x at press (commit threshold measures finger travel)
int32_t    s_pg_x0 = 0;               // strip x when tracking started
int        s_pg_page0 = 0;            // page the strip was nearest to at press
int32_t    s_pg_vx = 0;               // smoothed horizontal velocity, px per indev read

bool pager_usable(void) { return s_strip && s_pages > 1 && !s_launcher_edit && s_drag_slot < 0; }

int32_t floor_div(int32_t a, int32_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

// Pick the page to settle on: a flick goes to the neighbour in the flick's direction; otherwise a
// finger drag past 1/kPagerCommitD of the width commits one page from where it started; anything
// shorter settles on the nearest page (so a strip caught mid-slide and released finishes its trip).
void pager_settle(int32_t finger_dx) {
    const int32_t w = LV_HOR_RES;
    const int32_t x = lv_obj_get_x_aligned(s_strip);
    const int32_t pos = -x;                                // strip offset in px (+ = later pages)
    int target;
    if (s_pg_vx <= -kPagerFling)             target = -floor_div(-pos, w);   // ceil: flick left
    else if (s_pg_vx >= kPagerFling)         target = floor_div(pos, w);     // floor: flick right
    else if (finger_dx <= -w / kPagerCommitD) target = s_pg_page0 + 1;
    else if (finger_dx >= w / kPagerCommitD)  target = s_pg_page0 - 1;
    else                                      target = floor_div(pos + w / 2, w);
    if (target < 0) target = 0;
    if (target > s_pages - 1) target = s_pages - 1;
    // Duration scales with the distance left; a flick finishes faster than a slow drag.
    const int32_t left = LV_ABS(-target * w - x);
    uint32_t ms = 90 + (uint32_t)(left * (int32_t)kPageAnimMs / w);
    if (LV_ABS(s_pg_vx) >= kPagerFling) ms = ms * 2 / 3;
    if (ms > kPageAnimMs) ms = kPageAnimMs;
    strip_goto_ms(target, ms);
}

void pager_event_cb(lv_event_t *e) {
    if (!s_strip) return;
    lv_indev_t *ind = lv_indev_active();
    if (!ind || lv_indev_get_type(ind) != LV_INDEV_TYPE_POINTER) return;
    lv_point_t p;
    lv_indev_get_point(ind, &p);
    switch (lv_event_get_code(e)) {
        case LV_EVENT_PRESSED: {
            if (!pager_usable()) { s_pg_mode = PG_OFF; return; }
            s_pg_mode = PG_UNDECIDED;
            s_pg_start = p;
            s_pg_press_x = p.x;
            s_pg_vx = 0;
            const bool settling = lv_anim_get(s_strip, anim_set_x) != nullptr;
            lv_anim_delete(s_strip, anim_set_x);
            s_pg_x0 = lv_obj_get_x_aligned(s_strip);
            s_pg_page0 = (int)((-s_pg_x0 + LV_HOR_RES / 2) / LV_HOR_RES);
            if (s_pg_page0 < 0) s_pg_page0 = 0;
            if (s_pg_page0 > s_pages - 1) s_pg_page0 = s_pages - 1;
            if (settling) {                    // caught mid-slide: this press is a page grab
                s_pg_mode = PG_PAGING;
                touch_claim();
            }
            break;
        }
        case LV_EVENT_PRESSING: {
            if (s_pg_mode != PG_UNDECIDED && s_pg_mode != PG_PAGING) return;
            if (!pager_usable()) {             // a long-press drag took over (edit mode)
                if (s_pg_mode == PG_PAGING) pager_settle(p.x - s_pg_press_x);
                s_pg_mode = PG_OFF;
                return;
            }
            const int dx = p.x - s_pg_start.x, dy = p.y - s_pg_start.y;
            if (s_pg_mode == PG_UNDECIDED) {
                if (LV_ABS(dy) > kPagerSlop && LV_ABS(dy) >= LV_ABS(dx)) {
                    s_pg_mode = PG_OFF;        // vertical: swipe-down search / gestures own it
                    return;
                }
                if (LV_ABS(dx) <= kPagerSlop || LV_ABS(dx) < LV_ABS(dy)) return;
                s_pg_mode = PG_PAGING;
                touch_claim();
                lv_obj_remove_state(lv_event_get_target_obj(e), LV_STATE_PRESSED);  // drop tap tint
                s_pg_start.x += dx > 0 ? kPagerSlop : -kPagerSlop;   // start tracking without a jump
            }
            lv_point_t v;
            lv_indev_get_vect(ind, &v);
            s_pg_vx = (s_pg_vx + 2 * v.x) / 3;
            int32_t x = s_pg_x0 + (p.x - s_pg_start.x);
            const int32_t min_x = -(s_pages - 1) * LV_HOR_RES;
            if (x > 0) x /= 3;                                  // rubber band before the first page
            else if (x < min_x) x = min_x + (x - min_x) / 3;    // ...and past the last
            if (x != lv_obj_get_x_aligned(s_strip)) lv_obj_set_x(s_strip, x);
            break;
        }
        case LV_EVENT_RELEASED:
        case LV_EVENT_PRESS_LOST: {
            const PagerMode m = s_pg_mode;
            s_pg_mode = PG_IDLE;
            if (m == PG_PAGING) pager_settle(p.x - s_pg_press_x);
            break;
        }
        default: break;
    }
}

void pager_hook(lv_obj_t *o) {
    lv_obj_add_event_cb(o, pager_event_cb, LV_EVENT_PRESSED,    nullptr);
    lv_obj_add_event_cb(o, pager_event_cb, LV_EVENT_PRESSING,   nullptr);
    lv_obj_add_event_cb(o, pager_event_cb, LV_EVENT_RELEASED,   nullptr);
    lv_obj_add_event_cb(o, pager_event_cb, LV_EVENT_PRESS_LOST, nullptr);
}

// -------------------------------------------------------------- tile events (launch/drag/reorder)
void tile_event_cb(lv_event_t *e) {
    lv_obj_t *tile = lv_event_get_target_obj(e);
    int slot = (int)(intptr_t)lv_obj_get_user_data(tile);

    switch (lv_event_get_code(e)) {
        case LV_EVENT_SHORT_CLICKED: {
            if (s_launcher_edit) return;  // edit mode: tiles only drag, never launch
            const int ent = s_order[slot];
            if (entry_is_folder(ent)) folder_open(ent - kEntFolder);
            else                      open_app(nv_app_at(ent));
            break;
        }

        case LV_EVENT_LONG_PRESSED: {
            if (!s_launcher_edit) enter_edit_mode();
            s_drag_slot = slot;                     // this tile is now the drag subject
            plate_all(true);                        // drag started: opaque box behind every icon
            s_edge_since = 0;
            s_reorder_pending = -1;
            s_reorder_since   = 0;
            lv_indev_t *ind = lv_indev_active();
            if (ind) lv_indev_reset_long_press(ind);
            break;
        }

        case LV_EVENT_PRESSING: {
            if (!s_launcher_edit || s_drag_slot != slot) return;
            lv_indev_t *ind = lv_indev_active();
            if (!ind) return;
            lv_point_t v;
            lv_indev_get_vect(ind, &v);
            if (v.x || v.y)   // PRESSING keeps firing while the finger is still — needed below
                lv_obj_set_pos(tile, lv_obj_get_x_aligned(tile) + v.x,
                                     lv_obj_get_y_aligned(tile) + v.y);

            // Drag-to-edge page flip: hold the finger inside a screen-edge zone to slide to
            // the neighbor page. The tile lives in strip coords, so after the flip it shifts
            // one screen-width to stay under the finger.
            lv_point_t p;
            lv_indev_get_point(ind, &p);
            const int dir = (p.x < kEdgeFlipPx) ? -1
                          : (p.x > LV_HOR_RES - kEdgeFlipPx) ? 1 : 0;
            if (dir && (dir > 0 ? s_page < s_pages - 1 : s_page > 0)) {
                if (!s_edge_since) {
                    s_edge_since = lv_tick_get();
                } else if (lv_tick_elaps(s_edge_since) > kEdgeFlipMs) {
                    s_edge_since = 0;
                    strip_goto(s_page + dir, true);
                    lv_obj_set_x(tile, lv_obj_get_x_aligned(tile) + dir * LV_HOR_RES);
                }
            } else {
                s_edge_since = 0;
            }

            // Merge beats reorder. Hovering a tile's centre arms a folder-merge instantly and
            // suppresses reorder; a plain reorder only fires once the finger has DWELLED over a
            // new slot (kReorderDwellMs). Without the dwell the target darts away to fill the
            // vacated slot the moment you approach it, so folders were nearly impossible to form.
            const int mt = merge_target(slot, tile);
            if (mt != s_merge_slot) {
                merge_mark(s_merge_slot, false);
                s_merge_slot = mt;
                merge_mark(mt, true);
            }
            if (mt >= 0) {                       // over a centre: merge armed, cancel pending reorder
                s_reorder_pending = -1;
                s_reorder_since   = 0;
                break;
            }
            const int t = nearest_slot(lv_obj_get_x_aligned(tile), lv_obj_get_y_aligned(tile));
            if (t == slot) {                     // back over its own slot: nothing pending
                s_reorder_pending = -1;
                s_reorder_since   = 0;
                break;
            }
            if (s_reorder_pending != t) {        // newly hovering slot t: start the dwell timer
                s_reorder_pending = t;
                s_reorder_since   = lv_tick_get();
                break;
            }
            if (lv_tick_elaps(s_reorder_since) >= kReorderDwellMs) {
                s_reorder_pending = -1;
                s_reorder_since   = 0;
                // Mark the tile's NEW slot first so relayout skips animating it (finger owns it),
                // then permute; shifted neighbours animate, the drag keeps following.
                s_drag_slot = t;
                commit_reorder(slot, t);
            }
            break;
        }

        case LV_EVENT_RELEASED:
        case LV_EVENT_PRESS_LOST: {  // treat a lost press like a release: settle into a slot
            if (s_drag_slot != slot) return;
            s_edge_since = 0;
            if (s_merge_slot >= 0) {                 // drop-on-tile: merge into a folder
                const int mt = s_merge_slot;
                merge_mark(mt, false);
                s_merge_slot = -1;
                s_drag_slot = -1;
                s_pending_merge_from = slot;
                s_pending_merge_to = mt;
                if (lv_async_call(merge_apply_async, nullptr) != LV_RESULT_OK) {
                    s_pending_merge_from = s_pending_merge_to = -1;
                    commit_reorder(slot, slot);      // settle in place instead
                    plate_all(false);                // drag aborted — clear the plates
                }
                break;
            }
            int t = nearest_slot(lv_obj_get_x_aligned(tile), lv_obj_get_y_aligned(tile));
            s_drag_slot = -1;         // clear first so the dropped tile animates into its slot
            commit_reorder(slot, t);  // t==slot after live-reorder -> just settles into place
            plate_all(false);         // drag over — icons back to transparent over the wallpaper
            break;  // stay in edit mode; exit via empty-tap / swipe-up / back
        }

        default: break;
    }
}

// -------------------------------------------------------------- launcher empty-space tap
void launcher_bg_clicked(lv_event_t *e) {
    lv_obj_t *t = lv_event_get_target_obj(e);
    if (s_launcher_edit && (t == s_launcher || t == s_strip)) exit_edit_mode();
}

// (go_home removed: swipe-up-to-home is gone by design — a bottom-up swipe must never close
//  an app. Home is reached via Back; edit-mode exit is launcher-local. See nv_gesture.h.)

// -------------------------------------------------------------- gestures (launcher-local)
// Home-screen only: any decisive swipe on the launcher exits edit mode. Attached to the
// launcher itself (which does NOT bubble further), never to the screen — per the nv_gesture
// standard there is no blanket screen-level gesture handler anymore, so nothing an app or
// widget does can reach one.
void launcher_gesture(lv_event_t *) {
    if (s_drag_slot >= 0) return;   // a tile is being dragged: RELEASED owns the outcome
    if (s_launcher_edit) { exit_edit_mode(); return; }
    if (press_cur().claimed) return;    // the pager is tracking this swipe and settles it on release
    // Horizontal swipe = page navigation; swipe DOWN anywhere on the launcher = search
    // (the TOP edge strip still owns the shade — a shade swipe must START on the bezel).
    lv_indev_t *ind = lv_indev_active();
    if (!ind) return;
    const lv_dir_t d = lv_indev_get_gesture_dir(ind);
    if (d == LV_DIR_LEFT)        strip_goto(s_page + 1, true);
    else if (d == LV_DIR_RIGHT)  strip_goto(s_page - 1, true);
    else if (d == LV_DIR_BOTTOM) search_open(nullptr);
}

// -------------------------------------------------------------- build
void build_status_bar(lv_obj_t *scr) {
    lv_obj_t *bar = lv_obj_create(scr);
    s_statusbar = bar;
    nv_focus_skip(bar);   // tap target only: the keyboard reaches its actions by shortcuts
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, LV_HOR_RES, kStatusH);
    lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_bg_color(bar, nv_theme_get()->surface, 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(bar, kSp3, 0);   // 12
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(bar, LV_OBJ_FLAG_CLICKABLE);  // receive the swipe-down gesture
    lv_obj_add_event_cb(bar, status_gesture, LV_EVENT_GESTURE, nullptr);

    const NvTheme *th = nv_theme_get();

    // Left cluster: time (focal) + localized date.
    lv_obj_t *left = lv_obj_create(bar);
    lv_obj_remove_style_all(left);
    lv_obj_set_size(left, LV_SIZE_CONTENT, lv_pct(100));
    lv_obj_align(left, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(left, kSp2, 0);   // 8
    lv_obj_clear_flag(left, LV_OBJ_FLAG_SCROLLABLE);

    s_clock = lv_label_create(left);
    lv_obj_set_style_text_color(s_clock, th->text, 0);

    s_date = lv_label_create(left);
    lv_obj_set_style_text_color(s_date, th->text_dim, 0);

    // Right cluster: SSID · Wi-Fi · SD · notification bell (no heap HUD, no fake battery — this
    // board has no fuel-gauge IC, so a battery glyph would be a lie).
    lv_obj_t *right = lv_obj_create(bar);
    lv_obj_remove_style_all(right);
    lv_obj_set_size(right, LV_SIZE_CONTENT, lv_pct(100));
    lv_obj_align(right, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_flex_flow(right, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(right, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(right, kSp3, 0);   // 12: airier than the old debug cluster
    lv_obj_clear_flag(right, LV_OBJ_FLAG_SCROLLABLE);

    s_wifi_ssid = lv_label_create(right);   // sits just left of the glyph; filled by status_tick
    lv_label_set_text(s_wifi_ssid, "");
    lv_obj_set_style_text_color(s_wifi_ssid, th->text_dim, 0);
    lv_obj_add_flag(s_wifi_ssid, LV_OBJ_FLAG_HIDDEN);

    s_wifi_ico = lv_label_create(right);
    lv_label_set_text(s_wifi_ico, LV_SYMBOL_WIFI);
    lv_obj_set_style_text_color(s_wifi_ico, th->text_dim, 0);

    s_sd_ico = lv_label_create(right);
    lv_label_set_text(s_sd_ico, LV_SYMBOL_SD_CARD);
    lv_obj_set_style_text_color(s_sd_ico, th->text_dim, 0);
    if (!nv_sd_is_mounted()) lv_obj_add_flag(s_sd_ico, LV_OBJ_FLAG_HIDDEN);

    s_usb_ico = lv_label_create(right);
    lv_label_set_text(s_usb_ico, LV_SYMBOL_USB);
    lv_obj_set_style_text_color(s_usb_ico, th->text_dim, 0);
    if (nv_usb_storage_mounted_count() == 0) lv_obj_add_flag(s_usb_ico, LV_OBJ_FLAG_HIDDEN);

    s_bell = lv_label_create(right);        // unread-notification badge, rightmost; accent tint
    lv_obj_set_style_text_color(s_bell, th->accent, 0);
    lv_obj_add_flag(s_bell, LV_OBJ_FLAG_HIDDEN);
    update_bell();                          // restore state across theme/lang rebuilds

    lv_timer_create(status_tick, 1000, nullptr);
    status_tick(nullptr);
}

// -------------------------------------------------------------- launcher search
// A full-screen search overlay (parented on the screen so the IME can dock over it, like the
// Wi-Fi password sheet). Live-filters the app registry by name; a result tap launches through the
// normal open_app path. The overlay delete is deferred (the tap fires on one of its descendants).
lv_obj_t *s_search = nullptr;
lv_obj_t *s_search_ta = nullptr;
lv_obj_t *s_search_list = nullptr;
lv_obj_t *s_search_empty = nullptr;
bool      s_search_pending = false;

void search_close_apply(void *) {
    s_search_pending = false;
    nv_gesture_set_edge_enabled(NV_GESTURE_EDGE_LEFT, false);   // restore home state (back strip off)
    if (s_search) { lv_obj_delete(s_search); s_search = nullptr; }
    s_search_ta = s_search_list = s_search_empty = nullptr;
}
void search_close_deferred(void) {
    if (s_search_pending || !s_search) return;
    nv_ime_hide();
    if (lv_async_call(search_close_apply, nullptr) == LV_RESULT_OK) s_search_pending = true;
}
bool search_is_open(void) { return s_search != nullptr; }
void search_launch_cb(lv_event_t *e) {
    const NvApp *a = static_cast<const NvApp *>(lv_event_get_user_data(e));
    search_close_deferred();     // drop the overlay off this event; the app draws over it meanwhile
    if (a) open_app(a);
}
void search_rebuild(void) {
    if (!s_search_list) return;
    lv_obj_clean(s_search_list);
    const NvTheme *th = nv_theme_get();
    char q[40] = "";
    if (s_search_ta) lv_snprintf(q, sizeof q, "%s", lv_textarea_get_text(s_search_ta));
    int shown = 0;
    for (int i = 0; i < nv_app_count(); i++) {
        const NvApp *a = nv_app_at(i);
        if (!a) continue;
        const char *name = app_label(a);
        if (!nv_kit_contains_ci(name, q) && !(a->keywords && nv_kit_contains_ci(a->keywords, q))) continue;
        lv_obj_t *row = lv_obj_create(s_search_list);   // icon + name, whole row tappable
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_style_min_height(row, 60, 0);
        lv_obj_set_style_radius(row, kRadSm, 0);
        lv_obj_set_style_bg_color(row, th->surface, 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(row, th->surface2, LV_STATE_PRESSED);
        lv_obj_set_style_pad_hor(row, kSp4, 0);
        lv_obj_set_style_pad_column(row, kSp4, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(row, search_launch_cb, LV_EVENT_CLICKED, (void *)a);
        lv_obj_t *ic = lv_image_create(row);
        img_set_icon_sized(ic, a, 50);   // pre-shrunk 80 -> 50 px (no per-frame transform)
        lv_obj_clear_flag(ic, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *l = lv_label_create(row);
        lv_label_set_text(l, name);
        lv_obj_set_style_text_color(l, th->text, 0);
        shown++;
    }
    if (s_search_empty) {
        if (shown) lv_obj_add_flag(s_search_empty, LV_OBJ_FLAG_HIDDEN);
        else       lv_obj_remove_flag(s_search_empty, LV_OBJ_FLAG_HIDDEN);
    }
}
// Each keystroke used to delete and recreate every result row (icon + label + flex row) inline;
// fast typing re-laid-out the whole list per key. Coalesce: rebuild once typing pauses briefly.
lv_timer_t *s_search_timer = nullptr;
void search_rebuild_cb(lv_timer_t *) {
    s_search_timer = nullptr;   // one-shot: LVGL deletes the timer after this returns
    search_rebuild();           // no-op once the overlay is gone (s_search_list == nullptr)
}
void search_text_cb(lv_event_t *) {
    if (s_search_timer) {
        lv_timer_reset(s_search_timer);
    } else if ((s_search_timer = lv_timer_create(search_rebuild_cb, 120, nullptr))) {
        lv_timer_set_repeat_count(s_search_timer, 1);
    }
}

void search_open(lv_event_t *) {
    if (s_search) return;
    s_search_pending = false;
    const NvTheme *th = nv_theme_get();
    s_search = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(s_search);
    lv_obj_set_size(s_search, lv_pct(100), lv_pct(100));
    apply_wallpaper(s_search);
    lv_obj_clear_flag(s_search, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(s_search, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(s_search, kSp4, 0);
    lv_obj_set_style_pad_row(s_search, kSp3, 0);

    // Field is a DIRECT child of the overlay (no header wrapper). This matters: when the keyboard
    // opens, the IME pads the field's PARENT by the keyboard height — so the parent must be the
    // overlay column, which shrinks the results list to sit above the keyboard. (With a wrapper
    // row as parent, the padding grew the header and shoved the list down behind the keyboard.)
    // No close button either: dismiss is the standard Back gesture (swipe-right from left edge).
    s_search_ta = nv_kit_textarea_ex(s_search, nv_tr(NV_STR_SEARCH), true, NV_IME_TEXT, NV_IME_RET_DEFAULT);
    lv_obj_set_width(s_search_ta, lv_pct(100));
    lv_obj_add_event_cb(s_search_ta, search_text_cb, LV_EVENT_VALUE_CHANGED, nullptr);

    s_search_list = nv_kit_scroll_column(s_search);
    lv_obj_set_flex_grow(s_search_list, 1);

    s_search_empty = lv_label_create(s_search);
    lv_label_set_text(s_search_empty, nv_tr(NV_STR_NO_RESULTS));
    lv_obj_set_style_text_color(s_search_empty, th->text_dim, 0);
    lv_obj_add_flag(s_search_empty, LV_OBJ_FLAG_HIDDEN);

    search_rebuild();   // list all apps until the user types

    // Back gesture: enable the left-edge strip (home leaves it off) and raise all strips above
    // this fresh overlay so the swipe-right lands on the strip, not the list.
    nv_gesture_set_edge_enabled(NV_GESTURE_EDGE_LEFT, true);
    nv_gesture_raise();

    // Pop the keyboard automatically — deferred one tick so the overlay layout is settled before
    // field_shift_apply() measures it. Same effect as tapping the field.
    lv_async_call([](void *) {
        if (s_search_ta) lv_obj_send_event(s_search_ta, LV_EVENT_FOCUSED, nullptr);
    }, nullptr);
}

// -------------------------------------------------------------- folder overlay
// Modal folder view (screen child, like the search overlay): rename field + member grid.
// Tap = launch, long-press = pull the member back onto the grid (a folder that drops to one
// member dissolves in place). Both act on close, which is deferred — the trigger event fires
// on a descendant of the overlay being deleted.
lv_obj_t *s_fold    = nullptr;   // scrim (overlay root)
lv_obj_t *s_fold_ta = nullptr;   // rename textarea
int       s_fold_id      = -1;
bool      s_fold_pending = false;
int       s_fold_launch  = -1;   // app registry index to open once the overlay is gone
int       s_fold_evict   = -1;   // member index to pull out once the overlay is gone

void folder_close_apply(void *) {
    s_fold_pending = false;
    const int f = s_fold_id;
    bool changed = false;   // only a rename or an eviction needs the save + launcher rebuild
    if (s_fold) {
        // Persist a rename typed in the overlay before the textarea dies.
        if (s_fold_ta && f >= 0 && s_folders[f].n) {
            char before[sizeof s_folders[f].name];
            lv_snprintf(before, sizeof before, "%s", s_folders[f].name);
            lv_snprintf(s_folders[f].name, sizeof s_folders[f].name, "%s",
                        lv_textarea_get_text(s_fold_ta));
            if (!s_folders[f].name[0])
                lv_snprintf(s_folders[f].name, sizeof s_folders[f].name, "%s",
                            nv_tr(NV_STR_FOLDER));
            changed = strcmp(before, s_folders[f].name) != 0;
        }
        lv_obj_delete(s_fold);
        s_fold = nullptr;
        s_fold_ta = nullptr;
    }
    s_fold_id = -1;

    if (f >= 0 && s_fold_evict >= 0) {           // long-press: pull one member out
        Folder *fo = &s_folders[f];
        const int m = s_fold_evict;
        s_fold_evict = -1;
        if (m < fo->n) {
            const int app = fo->mem[m];
            for (int i = m; i < fo->n - 1; i++) fo->mem[i] = fo->mem[i + 1];
            fo->n--;
            if (fo->n == 1) {                    // folders need >= 2: dissolve in place
                for (int i = 0; i < s_tile_n; i++)
                    if (s_order[i] == kEntFolder + f) { s_order[i] = fo->mem[0]; break; }
                fo->n = 0;
            }
            if (s_tile_n < kMaxEntries) s_order[s_tile_n++] = app;   // evicted app -> last slot
            changed = true;
        }
    }
    s_fold_evict = -1;

    // A plain open/launch/dismiss leaves the model untouched: skip the NVS pass and the full
    // launcher rebuild (both used to run on every folder close, right before the app launch).
    if (f >= 0 && changed) {
        order_save();          // rename and/or eviction
        rebuild_launcher();    // one code path for label, face and page-count updates
    }

    const int a = s_fold_launch;
    s_fold_launch = -1;
    if (a >= 0) open_app(nv_app_at(a));
}

void folder_close_deferred(void) {
    if (s_fold_pending || !s_fold) return;
    nv_ime_hide();
    if (lv_async_call(folder_close_apply, nullptr) == LV_RESULT_OK) s_fold_pending = true;
}

// Theme/lang/rotation refresh: drop the overlay with NO side effects (no rename persist, no
// launch) — the rebuild that follows recreates everything from the persisted model.
void folder_discard(void) {
    if (!s_fold) return;
    lv_obj_delete(s_fold);
    s_fold = nullptr;
    s_fold_ta = nullptr;
    s_fold_id = -1;
    s_fold_launch = -1;
    s_fold_evict = -1;
    s_fold_pending = false;
}

void fold_member_cb(lv_event_t *e) {
    const int m = (int)(intptr_t)lv_event_get_user_data(e);
    if (s_fold_id < 0 || m >= s_folders[s_fold_id].n) return;
    if (lv_event_get_code(e) == LV_EVENT_SHORT_CLICKED) {
        s_fold_launch = s_folders[s_fold_id].mem[m];
    } else {  // LV_EVENT_LONG_PRESSED
        s_fold_evict = m;
    }
    folder_close_deferred();
}

void fold_scrim_cb(lv_event_t *e) {
    if (lv_event_get_target_obj(e) == s_fold) folder_close_deferred();
}

void folder_open(int f) {
    if (s_fold || f < 0 || f >= kMaxFolders || !s_folders[f].n) return;
    s_fold_pending = false;
    s_fold_launch = -1;
    s_fold_evict = -1;
    s_fold_id = f;
    const Folder *fo = &s_folders[f];
    const NvTheme *th = nv_theme_get();

    s_fold = lv_obj_create(lv_screen_active());          // scrim: tap outside closes
    lv_obj_remove_style_all(s_fold);
    lv_obj_set_size(s_fold, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_bg_color(s_fold, th->scrim, 0);
    lv_obj_set_style_bg_opa(s_fold, LV_OPA_60, 0);
    lv_obj_add_flag(s_fold, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_fold, LV_OBJ_FLAG_SCROLLABLE);
    nv_gesture_isolate(s_fold);
    lv_obj_add_event_cb(s_fold, fold_scrim_cb, LV_EVENT_CLICKED, nullptr);

    // Panel: rename field on top (stays clear of the IME) + 3-wide member grid.
    lv_obj_t *panel = lv_obj_create(s_fold);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, 3 * (kTileW + kSp3) + 2 * kSp4, LV_SIZE_CONTENT);   // 476
    lv_obj_align(panel, LV_ALIGN_TOP_MID, 0, 60);
    lv_obj_set_style_bg_color(panel, th->surface, 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(panel, kRadMd, 0);
    lv_obj_set_style_border_width(panel, 1, 0);
    lv_obj_set_style_border_color(panel, th->surface3, 0);
    lv_obj_set_style_pad_all(panel, kSp4, 0);
    lv_obj_set_style_pad_row(panel, kSp3, 0);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);       // swallow taps: don't hit the scrim

    s_fold_ta = nv_kit_textarea(panel, nv_tr(NV_STR_FOLDER), true);
    lv_textarea_set_text(s_fold_ta, fo->name);
    lv_textarea_set_max_length(s_fold_ta, (uint32_t)(sizeof fo->name - 1));
    lv_obj_set_width(s_fold_ta, lv_pct(100));

    lv_obj_t *grid = lv_obj_create(panel);
    lv_obj_remove_style_all(grid);
    lv_obj_set_size(grid, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_gap(grid, kSp3, 0);
    lv_obj_set_flex_align(grid, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_remove_flag(grid, LV_OBJ_FLAG_SCROLLABLE);

    for (int m = 0; m < fo->n; m++) {
        const NvApp *a = nv_app_at(fo->mem[m]);
        if (!a) continue;
        lv_obj_t *tile = lv_obj_create(grid);
        lv_obj_remove_style_all(tile);
        lv_obj_set_size(tile, kTileW, kTileH);
        lv_obj_set_style_radius(tile, kRadMd, 0);
        lv_obj_set_style_bg_opa(tile, LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_color(tile, th->text_strong, LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(tile, LV_OPA_10, LV_STATE_PRESSED);
        lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(tile, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(tile, fold_member_cb, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)m);
        lv_obj_add_event_cb(tile, fold_member_cb, LV_EVENT_LONG_PRESSED,  (void *)(intptr_t)m);

        lv_obj_t *img = lv_image_create(tile);
        lv_image_set_src(img, app_icon(a));
        lv_obj_align(img, LV_ALIGN_TOP_MID, 0, kIconY);

        lv_obj_t *lbl = lv_label_create(tile);
        lv_label_set_text(lbl, app_label(a));
        lv_obj_set_width(lbl, kTileW);
        // DOTS needs a bounded height to actually ellipsize; without one (LV_SIZE_CONTENT
        // default) a 2-line name just wraps past the tile's bottom edge and gets hard-clipped
        // mid-glyph by the tile's own clipping instead of getting a clean "...".
        lv_obj_set_height(lbl, kTileH - kLabelY);
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(lbl, &nv_font_14, 0);
        lv_obj_set_style_text_color(lbl, th->text_strong, 0);
        lv_obj_align(lbl, LV_ALIGN_TOP_MID, 0, kLabelY);
    }
    nv_gesture_raise();   // strips stay top-most (overlay must not eat edge gestures)
}

// Folder tile face: rounded plate + up to 4 mini member icons. Image scale only — the sw
// renderer draws scaled images directly (no off-screen layer; same call the search list uses).
void tile_build_folder_face(lv_obj_t *tile, const Folder *fo) {
    const NvTheme *th = nv_theme_get();
    lv_obj_t *plate = lv_obj_create(tile);
    lv_obj_remove_style_all(plate);
    lv_obj_set_size(plate, 84, 84);
    lv_obj_align(plate, LV_ALIGN_TOP_MID, 0, -2);
    lv_obj_set_style_radius(plate, 20, 0);
    lv_obj_set_style_bg_color(plate, th->surface2, 0);
    lv_obj_set_style_bg_opa(plate, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(plate, 1, 0);
    lv_obj_set_style_border_color(plate, th->surface3, 0);
    lv_obj_remove_flag(plate, (lv_obj_flag_t)(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    for (int m = 0; m < fo->n && m < 4; m++) {
        const NvApp *a = nv_app_at(fo->mem[m]);
        if (!a) continue;
        lv_obj_t *mi = lv_image_create(plate);
        img_set_icon_sized(mi, a, 30);   // pre-shrunk 80 -> 30 px mini
        lv_obj_align(mi, LV_ALIGN_CENTER, (m % 2) ? 19 : -19, (m / 2) ? 19 : -19);
        lv_obj_remove_flag(mi, LV_OBJ_FLAG_CLICKABLE);
    }
}

void build_launcher(lv_obj_t *scr) {
    s_launcher = lv_obj_create(scr);
    lv_obj_remove_style_all(s_launcher);
    lv_obj_set_size(s_launcher, LV_HOR_RES, LV_VER_RES - kStatusH);
    lv_obj_align(s_launcher, LV_ALIGN_TOP_MID, 0, kStatusH);
    apply_wallpaper(s_launcher);   // themed gradient backdrop (was a flat fill)
    lv_obj_set_style_pad_all(s_launcher, 0, 0);                       // positions are absolute
    lv_obj_remove_flag(s_launcher, LV_OBJ_FLAG_SCROLLABLE);           // manual grid, not scrolled
    lv_obj_add_flag(s_launcher, LV_OBJ_FLAG_CLICKABLE);               // receive empty-space tap
    nv_gesture_isolate(s_launcher);                                   // handle swipes here, never bubble
    lv_obj_add_event_cb(s_launcher, launcher_bg_clicked, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(s_launcher, launcher_gesture, LV_EVENT_GESTURE, nullptr);
    pager_hook(s_launcher);

    grid_compute();   // orientation-dependent geometry (6x3 / 3x6)
    order_load();     // builds s_order[]/s_folders and s_tile_n; recounts s_pages

    wall_attach(s_launcher);   // SD wallpaper (decode-once PSRAM cache); gradient otherwise

    // Page strip: one screen-width per page, slides horizontally (x animation, layer-free).
    // Created BEFORE the search pill and dots so those stay on top of it in z-order.
    s_strip = lv_obj_create(s_launcher);
    lv_obj_remove_style_all(s_strip);
    lv_obj_set_size(s_strip, s_pages * LV_HOR_RES, LV_VER_RES - kStatusH);
    lv_obj_set_pos(s_strip, -s_page * LV_HOR_RES, 0);
    lv_obj_add_flag(s_strip, (lv_obj_flag_t)(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_GESTURE_BUBBLE));
    lv_obj_remove_flag(s_strip, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_strip, launcher_bg_clicked, LV_EVENT_CLICKED, nullptr);
    pager_hook(s_strip);

    // Search bar pill at the top (grid origin padT leaves room). Tap -> search overlay.
    {
        const NvTheme *th = nv_theme_get();
        lv_obj_t *sb = lv_obj_create(s_launcher);
        lv_obj_remove_style_all(sb);
        lv_obj_set_size(sb, 560, 44);                 // grid padT 64 leaves 10px below
        lv_obj_align(sb, LV_ALIGN_TOP_MID, 0, 10);
        lv_obj_set_style_radius(sb, 22, 0);
        lv_obj_set_style_bg_color(sb, th->surface, 0);
        lv_obj_set_style_bg_opa(sb, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(sb, th->surface2, LV_STATE_PRESSED);
        lv_obj_set_style_border_width(sb, 1, 0);
        lv_obj_set_style_border_color(sb, th->surface3, 0);
        lv_obj_set_style_pad_hor(sb, kSp4, 0);
        lv_obj_set_flex_flow(sb, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(sb, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_add_flag(sb, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_flag(sb, (lv_obj_flag_t)(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_GESTURE_BUBBLE));
        lv_obj_add_event_cb(sb, search_open, LV_EVENT_CLICKED, nullptr);
        lv_obj_t *sl = lv_label_create(sb);
        lv_label_set_text_fmt(sl, LV_SYMBOL_LIST "  %s", nv_tr(NV_STR_SEARCH));
        lv_obj_set_style_text_color(sl, th->text_dim, 0);
    }

    for (int slot = 0; slot < s_tile_n; slot++) {
        const int ent = s_order[slot];
        const Folder *fo = entry_folder(ent);
        const NvApp *a = fo ? nullptr : nv_app_at(ent);

        lv_obj_t *tile = lv_obj_create(s_strip);
        lv_obj_remove_style_all(tile);
        lv_obj_set_size(tile, kTileW, kTileH);                        // 136 x 122
        lv_obj_set_style_bg_opa(tile, LV_OPA_TRANSP, 0);
        lv_obj_set_style_radius(tile, kRadMd, 0);                     // rounded press highlight
        lv_obj_set_style_border_width(tile, 0, 0);
        lv_obj_set_style_shadow_width(tile, 0, 0);
        lv_obj_set_style_outline_width(tile, 0, 0);
        lv_obj_set_style_pad_all(tile, 0, 0);
        // Press feedback: a faint rounded highlight behind the icon+label (layer-free; a
        // transform_scale dip would force an off-screen draw layer that stalls the P4 renderer).
        lv_obj_set_style_bg_color(tile, nv_theme_get()->text_strong, LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(tile, LV_OPA_10, LV_STATE_PRESSED);
        lv_obj_set_align(tile, LV_ALIGN_TOP_LEFT);                    // manual positioning anchor
        lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);                 // click/long-press/gesture
        lv_obj_remove_flag(tile, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(tile, LV_OBJ_FLAG_GESTURE_BUBBLE);           // swipe-up bubbles to launcher

        if (fo) {
            tile_build_folder_face(tile, fo);
        } else {
            lv_obj_t *img = lv_image_create(tile);
            lv_image_set_src(img, app_icon(a));
            lv_obj_align(img, LV_ALIGN_TOP_MID, 0, kIconY);          // y=0
        }

        lv_obj_t *lbl = lv_label_create(tile);
        lv_label_set_text(lbl, fo ? fo->name : app_label(a));
        lv_obj_set_width(lbl, kTileW);                               // 136
        lv_obj_set_height(lbl, kTileH - kLabelY);   // bound height so DOTS can actually ellipsize
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_MODE_DOTS);  // canonical name in LVGL 9.2
        lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(lbl, &nv_font_14, 0);  // pinned: fixed 136x122 tile grid
        lv_obj_set_style_text_color(lbl, nv_theme_get()->text_strong, 0);  // legibility over bg
        lv_obj_align(lbl, LV_ALIGN_TOP_MID, 0, kLabelY);            // y=92

        lv_obj_set_user_data(tile, (void *)(intptr_t)slot);
        s_tiles[slot] = tile;
        // Keyboard focus on a tile of another page: page there (the strip moves by animation,
        // not by scrolling, so SCROLL_ON_FOCUS can't bring it in).
        lv_obj_add_event_cb(tile, [](lv_event_t *e) {
            const int sl = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_target_obj(e));
            if (s_g.cap > 0 && sl / s_g.cap != s_page) strip_goto(sl / s_g.cap, true);
        }, LV_EVENT_FOCUSED, nullptr);
        tile_apply_pos(slot, false);                                // set_pos to slot_xy, no anim

        // Single handler resolves the entry via s_order[slot] at event time (order is dynamic).
        lv_obj_add_event_cb(tile, tile_event_cb, LV_EVENT_SHORT_CLICKED, nullptr);
        lv_obj_add_event_cb(tile, tile_event_cb, LV_EVENT_LONG_PRESSED,  nullptr);
        lv_obj_add_event_cb(tile, tile_event_cb, LV_EVENT_PRESSING,      nullptr);
        lv_obj_add_event_cb(tile, tile_event_cb, LV_EVENT_RELEASED,      nullptr);
        lv_obj_add_event_cb(tile, tile_event_cb, LV_EVENT_PRESS_LOST,    nullptr);
        pager_hook(tile);                                           // swipe from an icon pages
    }

    // Page dots: centered just above the dock, one tappable dot per page. Hidden with one page.
    s_dots = lv_obj_create(s_launcher);
    lv_obj_remove_style_all(s_dots);
    lv_obj_set_size(s_dots, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_align(s_dots, LV_ALIGN_BOTTOM_MID, 0, -(kDockMarg + kDockH + 10));
    lv_obj_set_flex_flow(s_dots, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(s_dots, 12, 0);
    lv_obj_remove_flag(s_dots, LV_OBJ_FLAG_SCROLLABLE);
    if (s_pages < 2) lv_obj_add_flag(s_dots, LV_OBJ_FLAG_HIDDEN);
    for (int p = 0; p < s_pages; p++) {
        lv_obj_t *d = lv_obj_create(s_dots);
        lv_obj_remove_style_all(d);
        lv_obj_set_size(d, 10, 10);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_add_flag(d, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_ext_click_area(d, 10);   // keep the tap target near kTouchMin
        lv_obj_add_event_cb(d, dot_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)p);
    }
    dots_update();

    build_dock();   // usage-ranked favorites pill, above the dots' band
}

// Delete + rebuild the whole launcher subtree (used by folder edits and the theme/lang/
// rotation refresh). order_load() re-reads the persisted model, so positions are preserved;
// edit mode always ends (its tiles were deleted).
void rebuild_launcher(void) {
    const bool app_open = (s_app != nullptr);   // launcher stays hidden behind an open app
    // The new subtree takes the old one's place among the screen's children: created last, it
    // would cover whatever sits above the launcher (the shade, the search or a folder overlay).
    int32_t z = -1;
    if (s_launcher) {
        z = lv_obj_get_index(s_launcher);
        lv_obj_delete(s_launcher);
        s_launcher = nullptr;
    }
    s_strip = nullptr;
    s_dots = nullptr;
    s_dock = nullptr;
    for (int i = 0; i < kMaxEntries; i++) s_tiles[i] = nullptr;
    s_launcher_edit = false;
    s_drag_slot = -1;
    s_merge_slot = -1;
    s_pg_mode = PG_IDLE;
    s_edge_since = 0;
    build_launcher(lv_screen_active());
    if (z >= 0) lv_obj_move_to_index(s_launcher, z);
    if (app_open || s_classic) lv_obj_add_flag(s_launcher, LV_OBJ_FLAG_HIDDEN);
    nv_gesture_raise();   // strips must stay above the fresh subtree
}

// Boot registrations run before the launcher exists. A later one (a store install: the store worker
// registers the tile under the LVGL lock) rebuilds it from a timer, never from the caller, which may
// be inside a launcher event, and never under the user's hands: while a finger or the mouse is down,
// a tile is dragged or merged or the page strip still settles, the rebuild waits for the next tick.
// Edit mode at rest is invisible and saves the order on exit, so it is ended first.
lv_timer_t *s_apps_tmr = nullptr;

bool launcher_touched(void) {
    if (s_drag_slot >= 0 || s_pending_merge_from >= 0) return true;
    if (s_strip && lv_anim_get(s_strip, anim_set_x)) return true;
    for (lv_indev_t *i = lv_indev_get_next(nullptr); i; i = lv_indev_get_next(i))
        if (lv_indev_get_type(i) == LV_INDEV_TYPE_POINTER && lv_indev_get_state(i) == LV_INDEV_STATE_PRESSED)
            return true;
    return false;
}

void launcher_apps_flush(lv_timer_t *t) {
    if (s_launcher && launcher_touched()) return;
    lv_timer_delete(t);
    s_apps_tmr = nullptr;
    if (!s_launcher) return;
    // Keyboard focus on a tile follows its entry into the new subtree (registry indices only grow
    // here, so the entry value still names the same app or folder).
    int ent = -1;
    if (lv_obj_t *f = nv_focus_current())
        for (int s = 0; s < s_tile_n; s++)
            if (s_tiles[s] == f) { ent = s_order[s]; break; }
    exit_edit_mode();
    rebuild_launcher();
    for (int s = 0; ent >= 0 && s < s_tile_n; s++)
        if (s_order[s] == ent && s_tiles[s]) { nv_focus_set(s_tiles[s]); break; }
    NV_LOGI(TAG, "launcher: apps changed, %d tiles", s_tile_n);
}

void launcher_apps_changed(void) {
    if (s_launcher && !s_apps_tmr) s_apps_tmr = lv_timer_create(launcher_apps_flush, 250, nullptr);
}

// -------------------------------------------------------------- live UI re-render (lang + theme)
// One async rebuild serves BOTH a language change (build-code re-reads nv_tr) and a theme
// change (build-code re-reads nv_theme_get). It rebuilds every dynamic surface — launcher,
// shade, and the open app — plus re-applies the screen-level inherited bg + default font so a
// mode / accent / font-scale change takes effect on the root before children inherit from it.
// Runs from lv_async_call (next LVGL loop), NOT inline from the change event: that event can
// fire from inside a Settings row's click handler, whose object graph is about to be rebuilt
// here — doing it synchronously would free the object still unwinding on the stack (UAF).
bool s_refresh_pending = false;  // coalesce a lang+theme burst (or repeats) into one rebuild

void ui_refresh_async(void *) {
    s_refresh_pending = false;
    lv_obj_t *scr = lv_screen_active();

    // Hide + unbind the IME before rebuilding: the open app's content (which may hold the
    // bound textarea) is about to be cleaned, and the keyboard survives on the screen.
    nv_ime_hide();

    // Tear down the search + folder overlays if open: the rebuilt launcher/shade are appended
    // as newer screen children and would bury these still-live overlays (z-order inversion +
    // stale theme). Safe to delete directly here — this runs from lv_async, not from the
    // overlays' own events. folder_discard() drops pending launch/evict side effects too.
    if (s_search) search_close_apply(nullptr);
    folder_discard();
    nv_open_dismiss();   // an "Open with" sheet would end up buried under the rebuilt surfaces

    // Re-apply screen-level inherited styles first so a mode / font-scale change is live on the
    // root before children rebuild and inherit from it.
    const NvTheme *th = nv_theme_get();
    apply_wallpaper(scr);
    lv_obj_set_style_text_font(scr, th->font_default, 0);

    // Status bar: re-color + re-size in place (do NOT rebuild — its 1 Hz status_tick timer
    // must not duplicate). The width matters after a display rotation.
    if (s_statusbar) {
        lv_obj_set_width(s_statusbar, LV_HOR_RES);
        lv_obj_set_style_bg_color(s_statusbar, th->surface, 0);
        if (s_clock)    lv_obj_set_style_text_color(s_clock, th->text, 0);
        if (s_date)     lv_obj_set_style_text_color(s_date, th->text_dim, 0);
        if (s_bell)     lv_obj_set_style_text_color(s_bell, th->accent, 0);
        if (s_sd_ico)   lv_obj_set_style_text_color(s_sd_ico, th->text_dim, 0);
        if (s_usb_ico)  lv_obj_set_style_text_color(s_usb_ico, th->text_dim, 0);
        if (s_wifi_ico)  lv_obj_set_style_text_color(s_wifi_ico, th->text_dim, 0);  // tick re-tints
        if (s_wifi_ssid) lv_obj_set_style_text_color(s_wifi_ssid, th->text_dim, 0); // tick re-tints
    }

    // Launcher: delete + rebuild so tile labels/geometry pick up the new language/theme/
    // orientation. order_load() re-reads the persisted model, so positions are preserved.
    rebuild_launcher();   // keeps the launcher hidden itself while an app is open

    // Shade: delete + rebuild the whole subtree (panel is a child of the scrim, so deleting the
    // scrim takes the panel with it). Reset the open flag so a mid-open refresh can't leave a
    // stuck-open state; build_shade re-creates the scrim hidden == closed.
    if (s_shade_scrim) {
        lv_obj_delete(s_shade_scrim);
        s_shade_scrim = nullptr;
        s_shade = nullptr;
    }
    s_shade_open = false;
    build_shade(scr);

    // Open app: re-size the fixed chrome first (matters after a rotation; the alignments are
    // persistent, only explicit sizes go stale), then re-render the content in place.
    if (s_classic) nvclassic::rebuild();   // desktop + taskbar in the new theme / language / size
    if (s_app && !s_fullscreen) app_frame_apply();
    // s_app_cur may be NULL (home) or cleared if the app was closed between the event and
    // this async callback — guard and skip.
    if (s_app_cur && s_app_content) {
        if (s_app_cur->user != nullptr) {
            // WASM app (a running game): a rebuild would abort the module and restart it — the
            // shade's Dark/Rotate chips stay reachable over a fullscreen game via the top strip.
            // Only the chrome changed; the canvas re-sizes on its next frame.
            nv_ui_set_title(app_label(s_app_cur));
        } else {
            app_teardown(NV_APP_REBUILD);
            lv_obj_clean(s_app_content);      // fires sub-page LV_EVENT_DELETE cleanups
            nv_ui_set_back_handler(nullptr);
            nv_ui_set_title(app_label(s_app_cur));
            if (s_app_cur->build) app_build(s_app_cur, true);
        }
    }

    // IME: re-apply theme colors and the language-specific key map (it lives on the screen,
    // so it was not rebuilt above; it re-raises itself to the foreground on its next show).
    nv_ime_retheme();
    nv_ime_relayout();

    // Keep the edge strips top-most after all rebuilds (home or in-app), uniformly.
    // (The IME re-raises itself on its next show; strips and keyboard occupy disjoint regions.)
    nv_gesture_raise();
    NV_LOGI(TAG, "UI refreshed (async)");
}

void on_ui_invalidate(nv_event_t, const void *, void *) {
    // Defer + coalesce the rebuild; see ui_refresh_async(). One deferred rebuild covers a
    // lang+theme burst in the same loop. Passing NULL keeps no stale pointers.
    if (s_refresh_pending) return;
    // Only latch if scheduling succeeded, else a failed lv_async_call would wedge all future
    // refreshes (flag stuck true, callback never runs to clear it).
    if (lv_async_call(ui_refresh_async, nullptr) == LV_RESULT_OK) s_refresh_pending = true;
}

}  // namespace

// ================================================================= app-host API (public C)
void nv_ui_set_title(const char *text) {
    if (s_app_title) lv_label_set_text(s_app_title, text);
}
lv_obj_t *nv_ui_app_content(void) { return s_app_content; }

// Re-run the open app's build() in place: nv_open's "new intent for the foreground app". Same steps
// as the app half of ui_refresh_async (clean -> reset Back/title -> build). Callers are deferred
// (lv_async) so no widget of the app is on the stack while its content is cleaned.
void nv_ui_rebuild_app(void) {
    if (!s_app_cur || !s_app_content || s_tearing) return;
    nv_ime_hide();
    app_teardown(NV_APP_REBUILD);
    lv_obj_clean(s_app_content);      // fires sub-page LV_EVENT_DELETE cleanups
    s_app_back = nullptr;
    s_app_key = nullptr;
    nv_ui_set_shortcuts(nullptr, 0);
    nv_ui_set_title(app_label(s_app_cur));
    if (s_app_cur->build) app_build(s_app_cur, true);
    nv_gesture_raise();
}

// LVGL 9 declares this in src/misc/cache/instance/lv_image_cache.h, which lvgl.h does not pull in.
extern "C" void lv_image_cache_drop(const void *src);

// A new /sdcard/wallpaper.jpg (nv_wallpaper) or its removal: forget the decoded copies — LVGL's
// decoder cache keyed by the file path included — and rebuild the launcher, whose wall_attach()
// reloads from the SD. The old launcher (the only user of the buffers) is deleted by the rebuild
// before anything renders again.
void nv_ui_wallpaper_reload(void) {
    lv_image_cache_drop(&s_wall_dsc);
    lv_image_cache_drop(kWallLvPath);
    if (s_wall_land) { heap_caps_free(s_wall_land); s_wall_land = nullptr; }
    if (s_wall_port) { heap_caps_free(s_wall_port); s_wall_port = nullptr; }
    s_wall_failed = false;
    rebuild_launcher();
    if (s_classic) nvclassic::rebuild();   // the desktop shows it too
}
const NvApp *nv_ui_current_app(void) { return s_app_cur; }
bool nv_ui_app_rebuilding(void) { return s_rebuilding; }
nv_app_token_t nv_ui_app_token(void) { return s_app_token.load(std::memory_order_acquire); }
bool nv_ui_app_live(nv_app_token_t token) { return token == s_app_token.load(std::memory_order_acquire); }
bool nv_ui_shade_is_open(void) { return s_shade_open; }
bool nv_ui_chrome_over_app(void) {
    return s_classic && s_fullscreen && s_min;   // minimized: it must not paint the panel
}
int nv_ui_chrome_top(void) {
    return (s_classic && s_fullscreen && !s_min && nvclassic::fs_bar_visible()) ? nvclassic::kTitleH : 0;
}

// Enable/disable the notification-shade open gesture (top-edge + status-bar swipe-down). The video
// player turns it OFF while running so a swipe can't pull the shade down over the film.
void nv_ui_set_shade_gesture_enabled(bool on) {
    s_shade_gesture_on = on;
    if (!on && s_shade_open) close_shade();   // close it if already open when we disable
}

int nv_app_unregister(const char *id) {
    if (!id) return 0;
    int r = -1;
    for (int i = 0; i < g_app_n; i++)
        if (g_apps[i] && g_apps[i]->id && strcmp(g_apps[i]->id, id) == 0) { r = i; break; }
    if (r < 0) return 0;

    for (int i = r; i < g_app_n - 1; i++) g_apps[i] = g_apps[i + 1];
    g_app_n--;

    // recents hold registry indices — drop the removed one and shift the higher ones down.
    int w = 0;
    for (int i = 0; i < s_recents_n; i++) {
        int v = s_recents[i];
        if (v == r) continue;
        s_recents[w++] = v > r ? v - 1 : v;
    }
    s_recents_n = w;
    if (s_recents_open == r) s_recents_open = -1;   // a deferred Recents open, same remap
    else if (s_recents_open > r) s_recents_open--;

    // The launcher model in memory (order, folder members) holds registry indices too. Remap them
    // NOW, before order_save() turns them into ids: unshifted, every app after the removed one
    // would be saved under its successor's id, folders would hold different apps and the last
    // index would fall off (order [1,3,0,2] over [A,B,C,D], remove B -> [C,A,D]).
    for (int f = 0; f < kMaxFolders; f++) {
        Folder *fo = &s_folders[f];
        int m = 0;
        for (int i = 0; i < fo->n; i++) {
            const int v = fo->mem[i];
            if (v == r) continue;
            fo->mem[m++] = v > r ? v - 1 : v;
        }
        fo->n = m;
        if (fo->n < 2) fo->n = 0;   // decayed: dissolve (order_load appends the orphan member)
    }
    w = 0;
    for (int i = 0; i < s_tile_n; i++) {
        const int v = s_order[i];
        if (v >= kEntFolder) {
            if (s_folders[v - kEntFolder].n >= 2) s_order[w++] = v;
        } else if (v != r) {
            s_order[w++] = v > r ? v - 1 : v;
        }
    }
    s_tile_n = w;
    order_save();

    rebuild_launcher();   // live: tiles + smart dock re-derive from the registry (dock keys by id)
    return 1;
}

void nv_ui_open_app(const NvApp *app) {
    if (!app) return;
    // Contract (nv_app.h): safe to call from inside an app — tear the caller down first.
    // open_app() itself refuses while an app is foreground, so without this the Anima "launch X"
    // action (fired while Anima is the foreground app) was a silent no-op.
    if (s_app) { s_switching = true; close_app(); s_switching = false; }
    open_app(app);
}
const NvApp *nv_ui_find_app(const char *id) {
    if (!id) return nullptr;
    for (int i = 0; i < nv_app_count(); i++) {
        const NvApp *a = nv_app_at(i);
        if (a && a->id && strcmp(a->id, id) == 0) return a;
    }
    return nullptr;
}
int nv_ui_home_page(const char *id) {
    const int r = id && s_launcher ? app_index_of(id, strlen(id)) : -1;
    for (int s = 0; r >= 0 && s < s_tile_n; s++) {
        const int v = s_order[s];
        bool here = v == r;
        if (v >= kEntFolder)
            for (int m = 0; m < s_folders[v - kEntFolder].n; m++) here = here || s_folders[v - kEntFolder].mem[m] == r;
        if (here && s_tiles[s]) return s_g.cap > 0 ? s / s_g.cap : 0;
    }
    return -1;
}

// Legacy wrapper — toasts are a system service now (nv_notify). Existing callers keep working;
// new code should call nv_toast()/nv_notify_post() with an explicit severity.
void nv_ui_toast(const char *msg) { nv_toast(NV_NOTE_INFO, msg); }

// ================================================================= remote UI automation
// A synthetic pointer input device lets an off-device caller (the web server) drive the UI
// headlessly to capture screenshots of any app/state. Created lazily on first use (LVGL thread).
// The read_cb reports our injected point/state; a tap sets pressed then a one-shot timer releases
// it, so LVGL resolves a real press->release->CLICKED without the caller blocking.
namespace {
lv_indev_t *s_auto_indev = nullptr;
lv_point_t  s_auto_pt = {0, 0};
bool        s_auto_pressed = false;

void auto_read_cb(lv_indev_t *, lv_indev_data_t *data) {
    data->point = s_auto_pt;
    data->state = s_auto_pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}
lv_timer_t *s_auto_release = nullptr;   // the one pending tap release (a new tap restarts it)
void auto_release_cb(lv_timer_t *t) { s_auto_pressed = false; s_auto_release = nullptr; lv_timer_delete(t); }
void auto_ensure(void) {
    if (s_auto_indev) return;
    s_auto_indev = lv_indev_create();
    lv_indev_set_type(s_auto_indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(s_auto_indev, auto_read_cb);
    tap_guard_scan();   // synthetic presses obey the same tap-vs-swipe rule as real ones
}
}  // namespace

NV_PSRAM_BSS static char s_page_app[24], s_deep_page[24];
bool nv_ui_open_app_page(const char *id, const char *page) {
    snprintf(s_page_app, sizeof s_page_app, "%s", id ? id : "");
    snprintf(s_deep_page, sizeof s_deep_page, "%s", page ? page : "");
    const bool ok = nv_ui_open_app_id(id);
    s_page_app[0] = '\0';                         // unused if the app did not ask
    return ok;
}
const char *nv_ui_take_page(const char *id) {
    if (!id || !s_page_app[0] || strcmp(id, s_page_app)) return nullptr;
    s_page_app[0] = '\0';
    return s_deep_page;
}

bool nv_ui_open_app_id(const char *id) {
    const NvApp *a = nv_ui_find_app(id);
    if (!a) return false;
    if (s_app) { s_switching = true; close_app(); s_switching = false; }     // solo-mode: leave any current app before opening the next
    open_app(a);
    return s_app_cur == a;
}

// Async open for callers NOT on the LVGL thread (the web /api/ui/open handler). The teardown+relaunch
// of a WASM app must run ON the UI thread — exactly like a real icon tap — not on a foreign task that
// holds lvgl_port_lock across it. Doing it under a held lock deadlocks: the app's terminate/frame
// handshake needs the LVGL thread, which is blocked waiting for the very lock the caller holds, so
// UI + httpd freeze until the watchdog reboots. lv_async_call runs the open in the next
// lv_timer_handler; we hold the port lock only for the (microsecond) enqueue. `id` is duplicated so a
// second request can't clobber it before the callback fires.
namespace {
void async_open_cb(void *p) {
    char *id = static_cast<char *>(p);
    nv_ui_open_app_id(id);
    free(id);
}
}  // namespace
bool nv_ui_open_app_id_async(const char *id) {
    if (!id || !id[0]) return false;
    char *dup = strdup(id);
    if (!dup) return false;
    // A live Second Screen session has LVGL stopped: the posted open would never run (the app stayed
    // up and /api/ui/open timed out). Pause the session first; the request is an explicit switch.
    nv_ss_yield_panel();
    if (!lvgl_port_lock(1000)) { free(dup); return false; }
    lv_result_t r = lv_async_call(async_open_cb, dup);
    lvgl_port_unlock();
    if (r != LV_RESULT_OK) { free(dup); return false; }
    return true;
}

// Same rule for the CLOSE half: tearing an app down (a WASM game's abort/terminate handshake, the
// Recents thumbnail grab, SD writes) must run on the LVGL thread, never on the httpd task under a
// foreign-held port lock. /api/ui/home used to call nv_ui_go_home() synchronously.
namespace {
void async_home_cb(void *) { nv_ui_go_home(); }
}  // namespace
bool nv_ui_go_home_async(void) {
    nv_ss_yield_panel();   // see nv_ui_open_app_id_async: LVGL must be running for the post to land
    if (!lvgl_port_lock(1000)) return false;
    const lv_result_t r = lv_async_call(async_home_cb, nullptr);
    lvgl_port_unlock();
    return r == LV_RESULT_OK;
}

void nv_ui_go_home(void) {
    if (search_is_open()) search_close_deferred();
    if (s_shade_open) close_shade();
    recents_close();
    if (s_app) { s_switching = true; close_app(); s_switching = false; }
}

void nv_ui_tap(int x, int y) {
    auto_ensure();
    s_auto_pt.x = (lv_coord_t)x;
    s_auto_pt.y = (lv_coord_t)y;
    s_auto_pressed = true;
    if (s_auto_release) lv_timer_reset(s_auto_release);   // ~80 ms press window -> resolves to a click
    else s_auto_release = lv_timer_create(auto_release_cb, 80, nullptr);
}

// Synthetic drag: the pointer moves linearly from (x0,y0) to (x1,y1) over `ms`, is held one more
// tick at the end, then released — so remote tests exercise swipes (pager, gestures, tap guard).
namespace {
struct AutoSwipe { int x0, y0, x1, y1; uint32_t t0, ms; bool at_end; };
AutoSwipe s_swipe;
lv_timer_t *s_swipe_timer = nullptr;
void auto_swipe_cb(lv_timer_t *t) {
    if (s_swipe.at_end) {
        s_auto_pressed = false;
        s_swipe_timer = nullptr;
        lv_timer_delete(t);
        return;
    }
    uint32_t el = lv_tick_elaps(s_swipe.t0);
    if (el >= s_swipe.ms) { el = s_swipe.ms; s_swipe.at_end = true; }
    s_auto_pt.x = (lv_coord_t)(s_swipe.x0 + (s_swipe.x1 - s_swipe.x0) * (int32_t)el / (int32_t)s_swipe.ms);
    s_auto_pt.y = (lv_coord_t)(s_swipe.y0 + (s_swipe.y1 - s_swipe.y0) * (int32_t)el / (int32_t)s_swipe.ms);
}
}  // namespace

void nv_ui_swipe(int x0, int y0, int x1, int y1, int ms) {
    auto_ensure();
    if (s_swipe_timer) return;                 // one synthetic drag at a time
    if (ms < 30) ms = 30;
    if (ms > 3000) ms = 3000;
    s_swipe = {x0, y0, x1, y1, lv_tick_get(), (uint32_t)ms, false};
    s_auto_pt.x = (lv_coord_t)x0;
    s_auto_pt.y = (lv_coord_t)y0;
    s_auto_pressed = true;
    s_swipe_timer = lv_timer_create(auto_swipe_cb, 10, nullptr);
}

const char *nv_ui_current_app_id(void) {
    return (s_app_cur && s_app_cur->id) ? s_app_cur->id : "";
}

// ================================================================= entry
// ================================================================= screen sleep (idle blank)
// Battery/panel saver: after "scr_timeout" seconds with no touch, blank the backlight and park a
// full-screen catcher on the top layer. The first tap turns the light back on AND is swallowed by
// the catcher, so waking never activates whatever happened to be under the finger. 0 = never.
// The timeout is cached (NVS read only on change) — the 1s tick stays allocation- and IO-free.
namespace {
int       s_sleep_s   = 0;         // cached "scr_timeout" (seconds; 0 = never)
bool      s_asleep    = false;
bool ui_asleep(void) { return s_asleep; }
lv_obj_t *s_wake_catch = nullptr;  // top-layer full-screen tap catcher while asleep

// ================================================================= lock screen + PIN
// Lock/PIN overlay lives on lv_layer_top (above apps, shade, IME — the same layer the wake
// catcher uses). A 4-digit PIN when set, else a plain Unlock button. Deleting the lock or the
// set-PIN modal from a handler that fired on one of their own descendants is deferred via
// lv_async_call (delete-ancestor-mid-event is illegal in LVGL).
void lock_hide_deferred(void);       // fwd
void pinmodal_close_deferred(void);  // fwd

// ---- reusable numeric PIN pad ----
struct PinPad {
    char      entry[6];
    int       len;
    int       mode;        // 0 = verify (unlock), 1 = set
    int       stage;       // set-mode: 0 = first entry, 1 = confirm re-entry
    char      first[6];    // set-mode: the first entry, held until confirmed
    lv_obj_t *dots[4];
    lv_obj_t *msg;
};

void pin_dots_refresh(PinPad *p) {
    const NvTheme *th = nv_theme_get();
    for (int i = 0; i < 4; i++) {
        const bool filled = i < p->len;
        // Filled = solid accent disc; empty = a hollow ring — the modern PIN look.
        lv_obj_set_style_bg_opa(p->dots[i], filled ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_color(p->dots[i], th->accent, 0);
        lv_obj_set_style_border_width(p->dots[i], filled ? 0 : 2, 0);
        lv_obj_set_style_border_color(p->dots[i], th->text_dim, 0);
    }
}
// Neutral prompt for the current mode/stage, in the dim color (clears any stale WRONG_PIN red).
void pin_prompt(PinPad *p) {
    if (!p->msg) return;
    nv_str_id_t id = (p->mode == 1) ? (p->stage == 0 ? NV_STR_SET_PIN : NV_STR_CONFIRM_PIN)
                                    : NV_STR_ENTER_PIN;
    lv_label_set_text(p->msg, nv_tr(id));
    lv_obj_set_style_text_color(p->msg, nv_theme_get()->text_dim, 0);
}
void pin_error(PinPad *p) {
    const NvTheme *th = nv_theme_get();
    if (p->msg) {
        lv_label_set_text(p->msg, nv_tr(NV_STR_WRONG_PIN));
        lv_obj_set_style_text_color(p->msg, th->danger, 0);
    }
    for (int i = 0; i < 4; i++)   // flash the empty rings red (cleared on the next digit)
        lv_obj_set_style_border_color(p->dots[i], th->danger, 0);
    nv_audio_alert();             // low error tone (silent when muted)
}
// Wrong-PIN throttle (verify mode). A 4-digit PIN is 10,000 guesses: after kFreeTries wrong ones,
// every further miss pauses the pad for 30 s, doubling up to 15 min. The miss count is kept in
// nv_config ("lock_fails", encrypted NVS), so a reboot neither resets it nor skips the wait: the
// wait restarts from boot. A correct PIN clears it.
constexpr int     kFreeTries   = 5;
constexpr int64_t kLockBaseUs  = 30LL * 1000 * 1000;
constexpr int64_t kLockMaxUs   = 15LL * 60 * 1000 * 1000;
int     s_pin_fails = -1;          // -1 = not loaded from nv_config yet
int64_t s_pin_wait_until = 0;      // esp_timer time before which the pad refuses input

int64_t pin_wait_for(int fails) {
    if (fails < kFreeTries) return 0;
    int64_t w = kLockBaseUs;
    for (int i = kFreeTries; i < fails && w < kLockMaxUs; i++) w *= 2;
    return w < kLockMaxUs ? w : kLockMaxUs;
}
void pin_fails_load(void) {
    if (s_pin_fails >= 0) return;
    s_pin_fails = nv_config_get_int("lock_fails", 0);
    if (s_pin_fails < 0) s_pin_fails = 0;
    s_pin_wait_until = esp_timer_get_time() + pin_wait_for(s_pin_fails);
}
// Seconds still to wait, 0 when the pad accepts a PIN.
int pin_wait_left(void) {
    pin_fails_load();
    const int64_t left = s_pin_wait_until - esp_timer_get_time();
    return left > 0 ? (int)((left + 999999) / 1000000) : 0;
}
void pin_show_wait(PinPad *p, int secs) {
    if (!p->msg) return;
    lv_label_set_text_fmt(p->msg, nv_tr(NV_STR_PIN_WAIT), secs);
    lv_obj_set_style_text_color(p->msg, nv_theme_get()->danger, 0);
}
void pin_verify_failed(PinPad *p) {
    pin_fails_load();
    s_pin_fails++;
    nv_config_set_int("lock_fails", s_pin_fails);
    const int64_t w = pin_wait_for(s_pin_fails);
    s_pin_wait_until = esp_timer_get_time() + w;
    if (w) {
        char d[24];
        snprintf(d, sizeof d, "%d wrong PINs", s_pin_fails);
        nv_seclog_add(NV_SEC_UNLOCK_LOCKED, d);
        pin_error(p);
        pin_show_wait(p, (int)(w / 1000000));
    } else {
        pin_error(p);
    }
}

PinPad *s_pin_kbd = nullptr;   // the pad a physical keyboard types into (last one built)

void pin_free_cb(lv_event_t *e) {
    PinPad *p = static_cast<PinPad *>(lv_obj_get_user_data(lv_event_get_target_obj(e)));
    if (p == s_pin_kbd) s_pin_kbd = nullptr;
    if (p) lv_free(p);
}
void pin_commit(PinPad *p) {
    if (p->mode == 1) {                            // set: require a matching re-entry
        if (p->stage == 0) {                       // stash the first entry, ask for confirmation
            lv_strcpy(p->first, p->entry);
            p->stage = 1; p->len = 0; p->entry[0] = '\0';
            pin_dots_refresh(p);
            pin_prompt(p);                         // -> "Confirm PIN"
            return;
        }
        if (strcmp(p->first, p->entry) == 0) {     // confirmed: persist + arm the lock
            nv_config_set_str("lockpin", p->entry);
            nv_config_set_bool("lock_en", true);
            nv_toast(NV_NOTE_OK, nv_tr(NV_STR_PIN_SAVED));
            pinmodal_close_deferred();
        } else {                                   // mismatch: start over, no partial state stored
            p->stage = 0; p->first[0] = '\0'; p->len = 0; p->entry[0] = '\0';
            pin_dots_refresh(p);
            pin_error(p);
        }
        return;
    }
    char stored[6];                                // verify against the saved PIN
    nv_config_get_str("lockpin", "", stored, sizeof stored);
    if (strcmp(stored, p->entry) == 0) {
        pin_fails_load();
        if (s_pin_fails) { s_pin_fails = 0; nv_config_set_int("lock_fails", 0); }
        lock_hide_deferred();
    } else {
        p->len = 0; p->entry[0] = '\0';
        pin_dots_refresh(p);
        pin_verify_failed(p);
    }
}
// One key on a pad: '0'..'9' or '<' (backspace). From a tap or a physical keyboard.
void pin_press(PinPad *p, char k) {
    nv_audio_click();   // tactile feedback (honors the key-click pref; silent when off/muted)
    if (p->mode == 0) {                            // unlock pad: honour the wrong-PIN pause
        const int wait = pin_wait_left();
        if (wait) { pin_show_wait(p, wait); return; }
    }
    if (k == '<') { if (p->len > 0) { p->entry[--p->len] = '\0'; pin_dots_refresh(p); } return; }
    if (p->len >= 4) return;
    if (p->len == 0) pin_prompt(p);   // first digit of a fresh entry clears any stale error
    p->entry[p->len++] = k; p->entry[p->len] = '\0';
    pin_dots_refresh(p);
    if (p->len == 4) pin_commit(p);
}
void pin_key_cb(lv_event_t *e) {
    lv_obj_t *btn = lv_event_get_target_obj(e);
    // btn -> grid -> pad; the pad carries the PinPad* (one active pad per subtree, no shared state)
    PinPad *p = static_cast<PinPad *>(lv_obj_get_user_data(lv_obj_get_parent(lv_obj_get_parent(btn))));
    if (p) pin_press(p, (char)(intptr_t)lv_event_get_user_data(e));
}

// Modern circular PIN pad: 4 ring/fill dots, a prompt line, and a 3x4 grid of round keys with
// large glyphs. Fully self-contained (heap PinPad* freed on delete); reused by the lock screen
// (verify) and the Settings set-PIN modal (set + confirm).
constexpr int kPinKey = 74;    // circular key diameter
constexpr int kPinGap = 18;    // gap between keys

lv_obj_t *build_pin_pad(lv_obj_t *parent, int mode) {
    const NvTheme *th = nv_theme_get();
    PinPad *p = static_cast<PinPad *>(lv_malloc(sizeof(PinPad)));
    if (!p) return nullptr;
    p->len = 0; p->entry[0] = '\0'; p->mode = mode; p->msg = nullptr;
    p->stage = 0; p->first[0] = '\0';

    lv_obj_t *pad = lv_obj_create(parent);
    lv_obj_remove_style_all(pad);
    lv_obj_set_size(pad, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(pad, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(pad, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(pad, kSp4, 0);
    lv_obj_clear_flag(pad, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_user_data(pad, p);
    lv_obj_add_event_cb(pad, pin_free_cb, LV_EVENT_DELETE, nullptr);
    s_pin_kbd = p;

    p->msg = lv_label_create(pad);   // prompt above the dots ("Enter PIN" / "Confirm PIN")
    pin_prompt(p);

    lv_obj_t *dots = lv_obj_create(pad);        // 4 entry dots (ring when empty, disc when filled)
    lv_obj_remove_style_all(dots);
    lv_obj_set_size(dots, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(dots, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(dots, kSp4, 0);
    lv_obj_clear_flag(dots, LV_OBJ_FLAG_SCROLLABLE);
    for (int i = 0; i < 4; i++) {
        lv_obj_t *d = lv_obj_create(dots);
        lv_obj_remove_style_all(d);
        lv_obj_set_size(d, 16, 16);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_clear_flag(d, LV_OBJ_FLAG_CLICKABLE);
        p->dots[i] = d;
    }

    lv_obj_t *grid = lv_obj_create(pad);        // 3-column round keypad via row-wrap
    lv_obj_remove_style_all(grid);
    lv_obj_set_size(grid, 3 * kPinKey + 2 * kPinGap, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_gap(grid, kPinGap, 0);
    lv_obj_set_flex_align(grid, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(grid, LV_OBJ_FLAG_SCROLLABLE);
    struct Key { const char *lbl; char k; };
    static const Key keys[12] = {
        {"1",'1'},{"2",'2'},{"3",'3'},
        {"4",'4'},{"5",'5'},{"6",'6'},
        {"7",'7'},{"8",'8'},{"9",'9'},
        {"", 0}, {"0",'0'}, {LV_SYMBOL_BACKSPACE,'<'},
    };
    for (int i = 0; i < 12; i++) {
        if (keys[i].k == 0) {                   // blank spacer keeps 0 centered on the last row
            lv_obj_t *sp = lv_obj_create(grid);
            lv_obj_remove_style_all(sp);
            lv_obj_set_size(sp, kPinKey, kPinKey);
            lv_obj_clear_flag(sp, (lv_obj_flag_t)(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
            continue;
        }
        const bool is_back = (keys[i].k == '<');
        lv_obj_t *b = lv_button_create(grid);
        lv_obj_set_size(b, kPinKey, kPinKey);
        lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
        // Digits: translucent surface disc. Backspace: borderless (reads as a plain glyph).
        lv_obj_set_style_bg_color(b, th->surface2, 0);
        lv_obj_set_style_bg_opa(b, is_back ? LV_OPA_TRANSP : LV_OPA_50, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_set_style_bg_color(b, th->accent, LV_STATE_PRESSED);
        lv_obj_set_style_text_color(b, th->text_strong, 0);
        lv_obj_set_style_text_color(b, th->on_primary, LV_STATE_PRESSED);
        if (!is_back) lv_obj_set_style_text_font(b, &lv_font_montserrat_28, 0);  // big ASCII digit
        lv_obj_add_event_cb(b, pin_key_cb, LV_EVENT_CLICKED, (void *)(intptr_t)keys[i].k);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, keys[i].lbl);
        lv_obj_center(l);
    }
    pin_dots_refresh(p);
    return pad;
}

// ---- lock screen ----
lv_obj_t  *s_lock = nullptr;
lv_obj_t  *s_lock_clock = nullptr;
lv_obj_t  *s_lock_date  = nullptr;
lv_obj_t  *s_lock_notif = nullptr;   // unread-notification count line (hidden at 0)
lv_timer_t *s_lock_timer = nullptr;
bool       s_lock_close_pending = false;

void lock_tick(lv_timer_t *) {
    if (!s_lock_clock || s_asleep) return;   // no point formatting while the panel is blanked
    char b[40];
    nv_time_format(b, sizeof b, nv_time_is_24h() ? "%H:%M" : "%I:%M %p");
    nv_kit_label_set(s_lock_clock, b);   // 48 px clock in a flex column: only on a real change
    if (s_lock_date) {
        struct tm t; nv_time_now(&t);
        lv_snprintf(b, sizeof b, "%s %d %s", nv_i18n_wday_short(t.tm_wday), t.tm_mday,
                    nv_i18n_month_short(t.tm_mon));
        nv_kit_label_set(s_lock_date, b);
    }
    if (s_lock_notif) {   // live unread badge under the date
        const int u = nv_notify_unread();
        if (u > 0) {
            lv_snprintf(b, sizeof b, LV_SYMBOL_BELL "  %d", u);
            nv_kit_label_set(s_lock_notif, b);
            lv_obj_remove_flag(s_lock_notif, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_lock_notif, LV_OBJ_FLAG_HIDDEN);
        }
    }
}
void lock_apply_close(void *) {
    s_lock_close_pending = false;
    if (s_lock_timer) { lv_timer_delete(s_lock_timer); s_lock_timer = nullptr; }
    if (s_lock) { lv_obj_delete(s_lock); s_lock = nullptr; }
    s_lock_clock = s_lock_date = s_lock_notif = nullptr;
}
void lock_hide_deferred(void) {
    if (s_lock_close_pending || !s_lock) return;
    if (lv_async_call(lock_apply_close, nullptr) == LV_RESULT_OK) s_lock_close_pending = true;
}
void lock_unlock_cb(lv_event_t *) { lock_hide_deferred(); }

void lock_show(void) {
    if (s_lock) return;
    s_lock_close_pending = false;
    nv_ime_hide();   // drop any on-screen keyboard so it can't linger under/around the lock
    const NvTheme *th = nv_theme_get();
    s_lock = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_lock);
    lv_obj_set_size(s_lock, lv_pct(100), lv_pct(100));
    apply_wallpaper(s_lock);
    lv_obj_add_flag(s_lock, LV_OBJ_FLAG_CLICKABLE);        // swallow taps to whatever is beneath
    lv_obj_clear_flag(s_lock, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(s_lock, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_lock, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_lock, 24, 0);   // airy gap between the clock hero and the keypad

    // Hero: big clock + date, tight together at the top third.
    lv_obj_t *hero = lv_obj_create(s_lock);
    lv_obj_remove_style_all(hero);
    lv_obj_set_size(hero, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(hero, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(hero, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(hero, kSp2, 0);
    lv_obj_clear_flag(hero, LV_OBJ_FLAG_SCROLLABLE);
    s_lock_clock = lv_label_create(hero);
    lv_obj_set_style_text_font(s_lock_clock, &lv_font_montserrat_48, 0);   // large hero clock
    lv_obj_set_style_text_color(s_lock_clock, th->text_strong, 0);
    s_lock_date = lv_label_create(hero);
    lv_obj_set_style_text_font(s_lock_date, &nv_font_20, 0);
    lv_obj_set_style_text_color(s_lock_date, th->text_dim, 0);
    s_lock_notif = lv_label_create(hero);   // unread badge (filled by lock_tick; hidden at 0)
    lv_obj_set_style_text_color(s_lock_notif, th->accent, 0);
    lv_obj_add_flag(s_lock_notif, LV_OBJ_FLAG_HIDDEN);

    char pin[6];
    nv_config_get_str("lockpin", "", pin, sizeof pin);
    if (pin[0]) {
        build_pin_pad(s_lock, 0);
    } else {
        // No PIN: a hint + a clear pill button (deliberate unlock, not a stray tap).
        lv_obj_t *hint = lv_label_create(s_lock);
        lv_label_set_text_fmt(hint, LV_SYMBOL_UP "  %s", nv_tr(NV_STR_UNLOCK));
        lv_obj_set_style_text_color(hint, th->text_dim, 0);
        lv_obj_t *btn = nv_kit_button(s_lock, nv_tr(NV_STR_UNLOCK), true);
        lv_obj_set_width(btn, 220);
        lv_obj_add_event_cb(btn, lock_unlock_cb, LV_EVENT_CLICKED, nullptr);
    }
    lock_tick(nullptr);
    s_lock_timer = lv_timer_create(lock_tick, 1000, nullptr);
}

// ---- set-PIN modal (Settings) ----
lv_obj_t *s_pinmodal = nullptr;
bool      s_pinmodal_pending = false;

void pinmodal_apply_close(void *) {
    s_pinmodal_pending = false;
    if (s_pinmodal) { lv_obj_delete(s_pinmodal); s_pinmodal = nullptr; }
}
void pinmodal_close_deferred(void) {
    if (s_pinmodal_pending || !s_pinmodal) return;
    if (lv_async_call(pinmodal_apply_close, nullptr) == LV_RESULT_OK) s_pinmodal_pending = true;
}
void pin_set_show(void) {
    if (s_pinmodal) return;
    s_pinmodal_pending = false;
    const NvTheme *th = nv_theme_get();
    s_pinmodal = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_pinmodal);
    lv_obj_set_size(s_pinmodal, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(s_pinmodal, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_pinmodal, LV_OPA_50, 0);
    lv_obj_add_flag(s_pinmodal, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(s_pinmodal, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_pinmodal, [](lv_event_t *e) {   // tap the scrim (outside the card) cancels
        if (lv_event_get_target_obj(e) == lv_event_get_current_target_obj(e)) pinmodal_close_deferred();
    }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *card = lv_obj_create(s_pinmodal);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, th->surface, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, kRadMd, 0);
    lv_obj_set_style_pad_all(card, kSp4, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    build_pin_pad(card, 1);
}

void screen_wake(lv_event_t *) {
    if (!s_asleep) return;
    s_asleep = false;
    nv_hal_touch_set_sleep(false);
    nv_hal_backlight_set(nv_config_get_int("brightness", 90));
    lv_display_trigger_activity(nullptr);           // restart the idle clock
    if (s_wake_catch) { lv_obj_delete(s_wake_catch); s_wake_catch = nullptr; }
}

void screen_sleep_now(void) {
    if (s_asleep) return;
    s_asleep = true;
    nv_hal_touch_set_sleep(true);
    if (nv_config_get_bool("lock_en", false)) lock_show();   // arm the lock UNDER the wake catch,
                                                             // so the wake tap reveals the lock
    s_wake_catch = lv_obj_create(lv_layer_top());   // above screen children (apps, shade, IME)
    lv_obj_remove_style_all(s_wake_catch);
    lv_obj_set_size(s_wake_catch, lv_pct(100), lv_pct(100));
    lv_obj_add_flag(s_wake_catch, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_wake_catch, screen_wake, LV_EVENT_PRESSED, nullptr);
    nv_hal_backlight_set(0);
}

// Physical keyboard (USB / Bluetooth), every key on the LVGL thread before the IME. Keys count as
// user activity (else the panel sleeps mid-typing); a key wakes a sleeping panel and is eaten; the
// lock screen takes the PIN digits and never lets a key reach the fields underneath.
bool ui_kbd_nav(uint8_t u, uint8_t mods, bool pressed, bool repeat);   // fwd: shortcuts + focus

bool ui_kbd_hook(uint8_t u, uint8_t mods, bool pressed, bool repeat) {
    lv_display_trigger_activity(nullptr);
    if (s_asleep) {
        if (pressed && !repeat) screen_wake(nullptr);
        return true;
    }
    if (!s_lock && !s_pinmodal) return ui_kbd_nav(u, mods, pressed, repeat);
    if (!pressed) return true;
    char k = 0;
    if (u >= 0x1E && u <= 0x26) k = (char)('1' + (u - 0x1E));        // number row 1..9
    else if (u == 0x27 || u == 0x62) k = '0';                          // 0, keypad 0
    else if (u >= 0x59 && u <= 0x61) k = (char)('1' + (u - 0x59));    // keypad 1..9
    else if (u == 0x2A) k = '<';                                       // backspace
    const bool enter = u == 0x28 || u == 0x58;
    if (s_pinmodal && !s_lock) {                                       // Settings: set-PIN modal
        if (u == 0x29 && !repeat) pinmodal_close_deferred();
        else if (k && s_pin_kbd) pin_press(s_pin_kbd, k);
        return true;
    }
    if (s_pin_kbd) { if (k) pin_press(s_pin_kbd, k); }                 // lock with a PIN
    else if (enter && !repeat) lock_hide_deferred();                   // lock without a PIN
    return true;
}

// ---- keyboard shortcuts + navigation (key map in nv_ui_focus.h)
constexpr uint8_t kUsTab = 0x2B, kUsEnter = 0x28, kUsKpEnter = 0x58, kUsEsc = 0x29, kUsSpace = 0x2C,
                  kUsBksp = 0x2A, kUsDel = 0x4C, kUsHome = 0x4A, kUsEnd = 0x4D, kUsF4 = 0x3D,
                  kUsPrtSc = 0x46, kUsRight = 0x4F, kUsLeft = 0x50, kUsDown = 0x51, kUsUp = 0x52,
                  kUsPgUp = 0x4B, kUsPgDn = 0x4E, kUsF10 = 0x43, kUsMenu = 0x65,
                  kUsLAlt = 0xE2, kUsLWin = 0xE3, kUsRWin = 0xE7, kUsF1 = 0x3A;
bool s_win_solo = false;   // Win went down with nothing else pressed since
bool s_alt_tab  = false;   // Recents opened by Alt+Tab: letting go of Alt opens the pick

// A fullscreen WASM app reads the raw keyboard itself (Doom, ScummVM...): hands off.
bool kbd_owned_by_game(void) { return s_fullscreen && s_app_cur && s_app_cur->user; }

bool pair_prompt_escape(void);   // fwd: web-pairing prompt on the top layer

// Esc: the innermost thing that can go back does.
void kbd_escape(void) {
    if (nv_capture_escape()) return;      // the screenshot overlay is the topmost modal
    if (nv_ui_shortcuts_sheet_open()) { nv_ui_shortcuts_sheet_close(); return; }
    if (pair_prompt_escape()) return;
    if (s_classic && nvclassic::escape()) return;
    if (nv_focus_escape())    return;   // open dropdown, in-app scrim (password sheet, pickers...)
    if (s_shade_open)     { close_shade(); return; }
    if (s_recents_ov)     { recents_close(); return; }
    if (search_is_open()) { search_close_deferred(); return; }
    if (s_fold)           { folder_close_deferred(); return; }
    if (s_launcher_edit)  { exit_edit_mode(); return; }
    if (s_app && !s_min) {
        // Esc goes back INSIDE the app (an "Open with" sheet, a sub-page, a modal, stopping work: the
        // app's back handler) but never closes it by surprise: leaving is the title bar's X, Alt+F4 or
        // the edge gestures. A full-screen app has no title bar, so there Esc still closes it.
        if (nv_open_on_back(false)) return;
        if (s_app_back) { s_app_back(); return; }
        if (s_fullscreen) back_clicked(nullptr);
    }
    else if (!s_app)      nv_open_on_back(false);   // "Open with" sheet over the launcher
}

uint32_t usage_to_lv_key(uint8_t u, bool shift) {
    switch (u) {
        case kUsTab:   return shift ? LV_KEY_PREV : LV_KEY_NEXT;
        case kUsRight: return LV_KEY_RIGHT;
        case kUsLeft:  return LV_KEY_LEFT;
        case kUsDown:  return LV_KEY_DOWN;
        case kUsUp:    return LV_KEY_UP;
        case kUsEnter: case kUsKpEnter: return LV_KEY_ENTER;
        case kUsEsc:   return LV_KEY_ESC;
        case kUsBksp:  return LV_KEY_BACKSPACE;
        case kUsDel:   return LV_KEY_DEL;
        case kUsHome:  return LV_KEY_HOME;
        case kUsEnd:   return LV_KEY_END;
        case kUsPgUp:  return NV_FOCUS_KEY_PGUP;
        case kUsPgDn:  return NV_FOCUS_KEY_PGDN;
        default:       return 0;
    }
}

// First code point of a UTF-8 string (layout text for app key handlers).
uint32_t utf8_first(const char *t) {
    if (!t || !t[0]) return 0;
    const unsigned char *p = (const unsigned char *)t;
    if (p[0] < 0x80) return p[0];
    if ((p[0] & 0xE0) == 0xC0) return ((p[0] & 0x1Fu) << 6) | (p[1] & 0x3Fu);
    if ((p[0] & 0xF0) == 0xE0) return ((p[0] & 0x0Fu) << 12) | ((p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu);
    return 0;
}

// Volume Up / Down (auto-repeat while held: live, saved once on release), Mute, Play/Pause.
bool media_key(uint8_t u, bool pressed, bool repeat) {
    static int vol = -1;                               // live level while a volume key is held
    const bool it = nv_i18n_get_lang() == NV_LANG_IT;
    char b[48];
    switch (u) {
        case NV_HID_US_VOL_UP: case NV_HID_US_VOL_DOWN:
            if (!pressed) {                            // let go: persist (one NVS write, not one per step)
                if (vol >= 0) nv_config_set_int("volume", vol);
                vol = -1;
                return true;
            }
            if (vol < 0) vol = nv_config_get_int("volume", 60);
            vol += u == NV_HID_US_VOL_UP ? 5 : -5;
            vol = vol < 0 ? 0 : vol > 100 ? 100 : vol;
            if (nv_config_get_bool("mute", false)) { nv_audio_set_mute(false); nv_config_set_bool("mute", false); }
            nv_audio_set_volume(vol);
            snprintf(b, sizeof b, "Volume %d%%", vol);
            nv_toast(NV_NOTE_INFO, b);
            return true;
        case NV_HID_US_MUTE: {
            if (!pressed || repeat) return true;
            const bool m = !nv_config_get_bool("mute", false);
            nv_audio_set_mute(m);
            nv_config_set_bool("mute", m);
            nv_toast(NV_NOTE_INFO, m ? (it ? "Audio disattivato" : "Muted") : (it ? "Audio attivato" : "Unmuted"));
            return true;
        }
        case NV_HID_US_PLAY_PAUSE: {
            if (!pressed || repeat) return true;
            const nv_media_state_t st = nv_media_state();
            if (st == NV_MEDIA_PLAYING) nv_media_pause(true);
            else if (st == NV_MEDIA_PAUSED) nv_media_pause(false);
            else nv_toast(NV_NOTE_INFO, it ? "Nessuna riproduzione in corso" : "Nothing is playing");
            return true;
        }
        case NV_HID_US_STOP:
            if (pressed && !repeat) nv_media_stop();
            return true;
        case NV_HID_US_NEXT: case NV_HID_US_PREV:
            return true;                               // no playlist control yet: swallowed, never typed
        default:
            return false;
    }
}

bool ui_kbd_nav(uint8_t u, uint8_t mods, bool pressed, bool repeat) {
    const bool shift = mods & 0x22, ctrl = mods & 0x11, alt = mods & 0x04, win = mods & 0x88;
    const bool is_mod = u >= 0xE0 && u <= 0xE7;

    // Media keys (keyboards, remotes, headsets: Bluetooth or USB) work everywhere, games included.
    if (media_key(u, pressed, repeat)) return true;

    if (pressed && !is_mod) nv_ime_physical_key();   // typing on a real keyboard: the on-screen one steps aside

    // The screenshot overlay is modal: it takes every key while it is up.
    if (nv_capture_active()) return (pressed && !is_mod) ? nv_capture_key(u, mods) : true;

    // Win alone = home; Alt let go after Alt+Tab = open the picked task.
    if (u == kUsLWin || u == kUsRWin) {
        if (pressed) s_win_solo = true;
        else if (s_win_solo) {
            s_win_solo = false;
            if (!(s_classic && nvclassic::start_toggle()) && !leave_blocked()) nv_ui_go_home();
        }
        return true;
    }
    if (pressed && !is_mod) s_win_solo = false;
    if (u == kUsLAlt && !pressed && s_alt_tab) {
        s_alt_tab = false;
        if (s_recents_ov) nv_focus_handle(LV_KEY_ENTER);
        return true;
    }
    if (!pressed || is_mod) return false;

    // System shortcuts: work everywhere, games included (always a way out).
    if (!repeat) {
        if (alt && u == kUsF4)          { if (s_app && !leave_blocked()) close_app(); return true; }
        // Ctrl+W closes the app too (desktop convention), except while typing: in a field (the
        // Terminal) it deletes the previous word.
        if (ctrl && !alt && u == 0x1A && s_app && !nv_ime_bound()) { if (!leave_blocked()) close_app(); return true; }
        if (u == kUsF1 || (ctrl && u == 0x38)) { nv_ui_shortcuts_sheet(); return true; }   // F1 / Ctrl+/
        if (ctrl && !alt && u == kUsEsc) {          // Ctrl+Esc: Start, as the Win key
            if (!(s_classic && nvclassic::start_toggle()) && !leave_blocked()) nv_ui_go_home();
            return true;
        }
        if (ctrl && alt && u == kUsDel) { nv_ui_open_app_id("sysmon"); return true; }
        // PrtSc / Win+Shift+S: pick a region (Lightshot); Alt+PrtSc: the whole screen to the clipboard.
        if (u == kUsPrtSc)              { nv_capture_start(alt ? NV_CAPTURE_FULL : NV_CAPTURE_REGION, 0); return true; }
        if (win && shift && u == 0x16)  { nv_capture_start(NV_CAPTURE_REGION, 0); return true; }
        if (win) {
            switch (u) {
                case 0x08: nv_ui_open_app_id("files"); return true;      // Win+E
                case 0x0C: nv_ui_open_app_id("settings"); return true;   // Win+I
                case 0x0F: lock_show(); return true;                     // Win+L
                case 0x1E: case 0x1F: case 0x20: case 0x21: case 0x22:   // Win+1..9: n-th task
                case 0x23: case 0x24: case 0x25: case 0x26:
                    if (s_classic) nvclassic::task_activate(u - 0x1E);
                    return true;
                case 0x04: open_shade(); return true;                    // Win+A: quick settings
                case 0x2B: if (!leave_blocked()) open_recents(); return true;   // Win+Tab: recent apps
                case 0x16:                                               // Win+S: search
                    if (shift) break;                                    // (Win+Shift+S is the screenshot)
                    if (!(s_classic && nvclassic::start_toggle())) search_open(nullptr);
                    return true;
                case 0x19:                                               // Win+V: clipboard history
                    if (s_classic) nvclassic::clipboard_history();
                    return true;
                case 0x07:                                               // Win+D: the desktop
                    if (leave_blocked()) return true;
                    if (s_classic) nvui::minimize(); else nv_ui_go_home();
                    return true;
                default: break;
            }
        }
    }
    if (kbd_owned_by_game()) return false;
    if (win) return true;                           // unassigned Win chords: never text

    if (alt && u == kUsTab) {                       // Alt+Tab: task switcher
        if (!s_recents_ov) {
            if (leave_blocked()) return true;
            if (s_app) { s_switching = true; close_app(); s_switching = false; }   // Recents at home
            open_recents();
            s_alt_tab = s_recents_ov != nullptr;
        }
        if (s_recents_ov) nv_focus_handle(shift ? LV_KEY_PREV : LV_KEY_NEXT);
        return true;
    }

    // Start open (desktop): typing searches, arrows walk the results, Enter / Esc act — before the
    // search field's IME would swallow them.
    if (s_classic && nvclassic::start_key(u, mods, pressed, repeat)) return true;

    // A text field keeps its keys (typing, cursor, Enter, Esc); Tab moves on to the next field,
    // or out of the fields into the rest of the screen.
    if (nv_ime_bound()) {
        // Desktop editing the IME's plain keys can't express: Ctrl+arrows / Ctrl+Backspace word
        // moves, Shift (+Ctrl) selection, Ctrl+Z / Ctrl+Y (also reachable as control characters).
        if (ctrl || shift) {
            int op = 0;
            if (u == kUsLeft)  op = ctrl ? NV_IME_KEY_WORD_LEFT : NV_IME_KEY_LEFT;
            else if (u == kUsRight) op = ctrl ? NV_IME_KEY_WORD_RIGHT : NV_IME_KEY_RIGHT;
            else if (u == kUsHome) op = NV_IME_KEY_HOME;
            else if (u == kUsEnd)  op = NV_IME_KEY_END;
            else if (ctrl && u == kUsBksp) op = NV_IME_KEY_WORD_DEL;
            if (op && (ctrl || op <= NV_IME_KEY_END) && nv_ime_edit_key(op, shift)) return true;
        }
        // App commands while typing (Ctrl+S in an editor, Ctrl+N / Ctrl+F in a search box): Ctrl+letter
        // chords reach the app's handler, except the editing ones the field itself owns.
        if (ctrl && !alt && !repeat && s_app_key && s_app && u >= 0x04 && u <= 0x1D &&
            u != 0x06 && u != 0x19 && u != 0x1B && u != 0x04 && u != 0x1D && u != 0x1C &&
            s_app_key(utf8_first(nv_hid_host_key_text(u, mods)), u, mods)) return true;
        if (u != kUsTab) return false;
        // Tab: the next field. Shift+Tab, or Tab past the last field: out to the other controls, and
        // the field lets go of the IME — bound, it kept the keys: Enter on the focused button went to
        // the field left behind (its return action) and the button never ran. The focus moves first
        // (it steps from the field), then the IME is released unless the focus landed on another
        // field, which bound it (LV_EVENT_FOCUSED).
        if (shift || !nv_ime_inject_key(NV_IME_RK_TAB)) {
            lv_obj_t *kb = nv_ime_keyboard_obj();
            lv_obj_t *left = kb ? lv_keyboard_get_textarea(kb) : nullptr;
            nv_focus_handle(shift ? LV_KEY_PREV : LV_KEY_NEXT);
            if (left && lv_keyboard_get_textarea(kb) == left) nv_ime_hide();
        }
        return true;
    }

    const uint32_t lk = usage_to_lv_key(u, shift);
    // A held Space must not toggle play/pause over and over: only arrows / editing keys auto-repeat
    // into the app.
    if (s_app_key && s_app && !s_shade_open && !s_recents_ov && !(repeat && (u == kUsSpace || ctrl))) {
        const uint32_t key = lk ? lk : utf8_first(nv_hid_host_key_text(u, mods));
        if (s_app_key(key, u, mods)) return true;
    }
    if (u == kUsEsc) { if (!repeat) kbd_escape(); return true; }
    if (u == kUsSpace) return repeat || nv_focus_handle(LV_KEY_ENTER);
    // Menu key / Shift+F10: the long-press (context) action of the focused control.
    if (u == kUsMenu || (shift && u == kUsF10)) {
        if (repeat) return true;
        if (lv_obj_t *f = nv_focus_current()) {        // its context menu, under the control
            lv_area_t a;
            lv_obj_get_coords(f, &a);
            if (nv_sel_context_at(f, {(a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2})) return true;
        }
        return nv_focus_long_press();
    }
    switch (lk) {
        case LV_KEY_ENTER:
            return repeat || nv_focus_handle(lk);   // a held Enter clicks once
        case LV_KEY_NEXT: case LV_KEY_PREV: case LV_KEY_UP: case LV_KEY_DOWN:
        case LV_KEY_LEFT: case LV_KEY_RIGHT: case LV_KEY_HOME: case LV_KEY_END:
        case NV_FOCUS_KEY_PGUP: case NV_FOCUS_KEY_PGDN:
            return nv_focus_handle(lk);
        default:
            return false;
    }
}

// ---- USB display (Second Screen) system integration ------------------------------
// nv_usb publishes NV_EV_USB_DISPLAY from its USB tasks; the subscriber only flips these
// flags and the 1s housekeeping timer below does the UI work on the LVGL thread.
volatile bool s_usb_conn_evt = false;    // mount edge -> wake the screen + toast
volatile bool s_usb_stream_req = false;  // PC streams with no consumer -> auto-open the app
volatile bool s_usb_stream_net = false;  // ...and the request came from a network sender

void on_usb_display(nv_event_t, const void *d, void *) {
    auto *e = static_cast<const nv_usb_display_ev_t *>(d);
    if (!e->mounted) { s_usb_conn_evt = false; s_usb_stream_req = false; return; }
    if (e->streaming_unclaimed) { s_usb_stream_req = true; s_usb_stream_net = e->network; }
    else                        s_usb_conn_evt = true;
}

// USB drives / card-reader cards: the storage worker publishes, we only latch bits here and
// notify from the LVGL thread (usb_storage_tick).
std::atomic<uint32_t> s_usb_mounted_bits{0};   // slots that just became readable
std::atomic<bool>     s_usb_removed{false};    // a device with a mounted volume was unplugged

void on_usb_storage(nv_event_t, const void *d, void *) {
    auto *e = static_cast<const nv_usb_stor_ev_t *>(d);
    if (e->state == NV_USB_STOR_MOUNTED && e->prev != NV_USB_STOR_MOUNTED)
        s_usb_mounted_bits.fetch_or(1u << e->slot);
    else if (e->detached && e->prev == NV_USB_STOR_MOUNTED)
        s_usb_removed = true;
}

void usb_storage_tick(void) {
    const uint32_t bits = s_usb_mounted_bits.exchange(0);
    for (int i = 0; i < NV_USB_STOR_SLOTS; i++) {
        if (!(bits & (1u << i))) continue;
        nv_usb_stor_info_t v;
        if (!nv_usb_storage_get(i, &v) || v.state != NV_USB_STOR_MOUNTED) continue;
        if (s_asleep) screen_wake(nullptr);   // plugging a card/stick wakes the panel
        lv_display_trigger_activity(nullptr);
        char name[40], msg[96];
        lv_snprintf(name, sizeof name, "%s", v.label[0] ? v.label : v.product[0] ? v.product : nv_tr(NV_STR_USB_DRIVE));
        lv_snprintf(msg, sizeof msg, nv_tr(NV_STR_USB_READY_FMT), name);
        nv_notify_post(NV_NOTE_OK, "USB", msg);
    }
    if (s_usb_removed.exchange(false)) nv_toast(NV_NOTE_INFO, nv_tr(NV_STR_USB_REMOVED));
}

void usb_display_tick(void) {
    if (s_usb_conn_evt) {
        s_usb_conn_evt = false;
        if (s_asleep) screen_wake(nullptr);   // plugging a monitor cable wakes the panel
        lv_display_trigger_activity(nullptr);
        nv_toast(NV_NOTE_OK, nv_tr(NV_STR_SS_PC_CONNECTED));
    }
    if (s_usb_stream_req) {
        s_usb_stream_req = false;
        // Auto-open Second Screen when the PC starts extending its desktop here — unless
        // disabled, locked, asleep, or something else is in the foreground.
        if (nv_config_get_bool("ss_auto", true) &&
            !s_app && !s_lock && !s_asleep && !s_shade_open) {
            for (int i = 0; i < nv_app_count(); i++) {
                const NvApp *a = nv_app_at(i);
                if (a && a->id && strcmp(a->id, "secondscreen") == 0) { open_app(a); break; }
            }
        } else {
            if (s_usb_stream_net) nv_notify_post(NV_NOTE_INFO, nv_tr(NV_STR_APP_SCREEN), nv_tr(NV_STR_SS_NET_REQUEST));
            else nv_notify_post(NV_NOTE_INFO, "USB", nv_tr(NV_STR_SS_PC_CONNECTED));
        }
    }
}

// ---- Web pairing prompt ------------------------------------------------------------------------
// nv_auth puts out a 6-digit code when an unpaired browser or tool asks to pair; show it until it is
// used, expires or the owner cancels. Never over the lock screen: a code shown there would let anyone
// holding the device pair a remote session past the lock PIN. It appears once unlocked.
lv_obj_t *s_pair = nullptr;        // scrim + card on the top layer
lv_obj_t *s_pair_left = nullptr;   // "Expires in m:ss"
char      s_pair_code[8] = "";
bool      s_pair_closing = false;  // a deferred cancel is queued

void pair_close(void) {
    if (!s_pair) return;
    lv_obj_delete(s_pair);
    s_pair = nullptr;
    s_pair_left = nullptr;
    s_pair_code[0] = '\0';
}

void pair_deny_async(void *) {
    s_pair_closing = false;
    nv_auth_pair_deny();
    pair_close();
}

// Esc on the web-pairing prompt = Deny (same deferred path as its button).
bool pair_prompt_escape(void) {
    if (!s_pair) return false;
    if (!s_pair_closing && lv_async_call(pair_deny_async, nullptr) == LV_RESULT_OK) s_pair_closing = true;
    return true;
}

void pair_show(const char *code, const char *who) {
    const NvTheme *th = nv_theme_get();
    s_pair = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_pair);
    lv_obj_set_size(s_pair, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(s_pair, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_pair, LV_OPA_50, 0);
    lv_obj_add_flag(s_pair, LV_OBJ_FLAG_CLICKABLE);   // swallow taps; only Cancel dismisses
    lv_obj_clear_flag(s_pair, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *card = lv_obj_create(s_pair);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, th->surface, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, kRadMd, 0);
    lv_obj_set_style_pad_all(card, kSp4 * 2, 0);
    lv_obj_set_style_pad_row(card, kSp4 / 2, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(card);
    lv_label_set_text(title, nv_tr(NV_STR_WEB_PAIR_TITLE));
    lv_obj_set_style_text_color(title, th->text, 0);
    lv_obj_t *hint = lv_label_create(card);
    lv_label_set_text(hint, nv_tr(NV_STR_WEB_PAIR_HINT));
    lv_obj_set_style_text_color(hint, th->text_dim, 0);

    char spaced[8];   // "123 456"
    snprintf(spaced, sizeof spaced, "%.3s %.3s", code, code + 3);
    lv_obj_t *digits = lv_label_create(card);
    lv_label_set_text(digits, spaced);
    lv_obj_set_style_text_font(digits, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_letter_space(digits, 6, 0);
    lv_obj_set_style_text_color(digits, th->accent, 0);

    lv_obj_t *from = lv_label_create(card);
    lv_label_set_text_fmt(from, nv_tr(NV_STR_WEB_PAIR_FROM_FMT), who);
    lv_obj_set_style_text_color(from, th->text_dim, 0);
    s_pair_left = lv_label_create(card);
    lv_obj_set_style_text_color(s_pair_left, th->text_dim, 0);

    lv_obj_t *cancel = nv_kit_button(card, nv_tr(NV_STR_CANCEL), false);
    lv_obj_add_event_cb(cancel, [](lv_event_t *) {   // the card is the button's parent: defer
        if (!s_pair_closing && lv_async_call(pair_deny_async, nullptr) == LV_RESULT_OK) s_pair_closing = true;
    }, LV_EVENT_CLICKED, nullptr);
    snprintf(s_pair_code, sizeof s_pair_code, "%s", code);
}

void pair_prompt_tick(void) {
    char code[8], who[NV_AUTH_WHO_MAX];
    uint32_t left = 0;
    if (s_pair_closing) return;
    if (!nv_auth_pair_pending(code, who, &left) || s_lock) { pair_close(); return; }
    if (!s_pair || strcmp(code, s_pair_code) != 0) {
        pair_close();
        if (s_asleep) screen_wake(nullptr);
        lv_display_trigger_activity(nullptr);
        pair_show(code, who);
    }
    lv_label_set_text_fmt(s_pair_left, nv_tr(NV_STR_WEB_PAIR_LEFT_FMT), (int)(left / 60), (int)(left % 60));
}

// Icon/palette writes need a UI repaint. on_sleep_cfg runs on the PUBLISHER's task, so it only
// records the request (bit 1 icon_pack, bit 2 cls_pal); this posts it from the LVGL thread / under
// the port lock — immediately when the lock is free, otherwise from sleep_tick within a second.
std::atomic<uint32_t> s_cfg_redraw{0};
void cfg_redraw_post(void) {   // LVGL lock held
    const uint32_t r = s_cfg_redraw.exchange(0);
    if ((r & 1) || ((r & 2) && s_icon_mode)) {
        // Icons recoloured: rebuild every surface that shows them (launcher, desktop, Start...).
        lv_async_call([](void *) { icons_reset(); ui_refresh_async(nullptr); icons_prewarm(500); }, nullptr);
    } else if ((r & 2) && s_classic) {   // desktop colours: repaint the shell
        lv_async_call([](void *) { nvclassic::rebuild(); if (s_app && !s_fullscreen) app_frame_apply(); }, nullptr);
    }
}

void sleep_tick(lv_timer_t *) {
    cfg_redraw_post();
    usb_display_tick();
    usb_storage_tick();
    pair_prompt_tick();
    tap_guard_scan();   // cover pointer indevs created after boot (USB mouse)
    if (s_sleep_s <= 0 || s_asleep) return;
    if (lv_display_get_inactive_time(nullptr) > (uint32_t)s_sleep_s * 1000u)
        screen_sleep_now();
}

// Re-cache on the settings writes we follow (cheap int store; safe from any publisher thread).
// Runs synchronously on the publisher's task (nv_event_publish), data = the key written.
void shell_cfg_read(void);   // fwd: classic desktop switches (below)

void on_sleep_cfg(nv_event_t, const void *data, void *) {
    const char *key = (const char *)data;
    if (!key) return;
    if (!strcmp(key, "scr_timeout")) {
        s_sleep_s = nv_config_get_int("scr_timeout", 0);
    } else if (!strcmp(key, "ui_classic") || !strcmp(key, "ui_cls_auto")) {
        shell_cfg_read();         // Settings > Display: classic desktop / automatic
    } else if (!strcmp(key, "icon_pack") || !strcmp(key, "cls_pal")) {
        s_cfg_redraw.fetch_or(key[0] == 'i' ? 1u : 2u);
        // lv_async_call needs the LVGL lock. It is recursive (the usual publisher, Settings, already
        // holds it); a foreign task only tries it (1 ms, never 0 = forever) so it can never deadlock
        // against the LVGL thread — on a miss sleep_tick posts the repaint instead.
        if (lvgl_port_lock(1)) { cfg_redraw_post(); lvgl_port_unlock(); }
    }
}

// Flat buttons, OS-wide. LVGL's default theme runs in light mode here (nv_theme owns the real
// dark/light palette), and light mode gives every lv_button a blurred drop shadow. With
// CONFIG_LV_DRAW_SW_SHADOW_CACHE_SIZE=0 that blur is recomputed on every redraw — the six shade
// chips re-blurred on each frame of the shade slide, and so did nv_kit_button (50+ call sites) and
// every raw button in the apps. A child theme strips it for all of them; elevation in this design
// system is a border, never a shadow. (Its press "grow" is off via CONFIG_LV_THEME_DEFAULT_GROW=n.)
lv_theme_t s_theme_flat;
lv_style_t s_style_flat_btn;

// Slider knob inset, OS-wide. LVGL centres the knob on the end of the indicator, so at 0 % / 100 %
// half the knob hangs outside the slider object and the parent clips it — the knob looked cut off
// at the right edge in the shade, Settings, Music and Video. Padding the MAIN part by one knob
// radius pulls the indicator (and the knob riding its end) inside the object, and LVGL maps the
// finger to a value over exactly that padded span, so the knob stays under the finger. The padded
// lead-in on the start side would show bare track before the indicator; a start-side border in the
// indicator colour fills it, so the filled part still reads from the edge. Nothing here changes
// the slider's layout size (an outer margin did — LVGL's flex-grow ignores margins and the slider
// overflowed its row) or its touch area. The knob size is only known once the call site has set
// the track height and knob padding, so this re-runs on every size/style change; unchanged values
// are never re-set (no event loop).
void slider_set_if(lv_obj_t *s, lv_style_prop_t prop, int32_t v) {
    if (lv_obj_get_style_prop(s, LV_PART_MAIN, prop).num == v) return;
    lv_style_value_t sv;
    sv.num = v;
    lv_obj_set_local_style_prop(s, prop, sv, LV_PART_MAIN);
}
void slider_inset_cb(lv_event_t *e) {
    lv_obj_t *s = lv_event_get_current_target_obj(e);
    const int32_t w = lv_obj_get_width(s), h = lv_obj_get_height(s);
    if (w <= 0 || h <= 0) return;                        // not laid out yet
    const bool hor = w >= h;
    const int32_t knob = (hor ? h : w) +
        (hor ? lv_obj_get_style_pad_left(s, LV_PART_KNOB) + lv_obj_get_style_pad_right(s, LV_PART_KNOB)
             : lv_obj_get_style_pad_top(s, LV_PART_KNOB) + lv_obj_get_style_pad_bottom(s, LV_PART_KNOB));
    const int32_t inset = knob / 2 + 2;                  // +2: the knob never kisses the edge
    if (hor) {
        slider_set_if(s, LV_STYLE_PAD_LEFT, inset);
        slider_set_if(s, LV_STYLE_PAD_RIGHT, inset);
        slider_set_if(s, LV_STYLE_BORDER_SIDE, LV_BORDER_SIDE_LEFT);     // value grows rightward
    } else {
        slider_set_if(s, LV_STYLE_PAD_TOP, inset);
        slider_set_if(s, LV_STYLE_PAD_BOTTOM, inset);
        slider_set_if(s, LV_STYLE_BORDER_SIDE, LV_BORDER_SIDE_BOTTOM);   // value grows upward
    }
    // Reach half a track-thickness past the lead-in, under the indicator's rounded start: ending
    // exactly at the lead-in left dark notches above/below the joint (a "lollipop" cap). At 0 %
    // the knob still covers the whole cap.
    slider_set_if(s, LV_STYLE_BORDER_WIDTH, inset + (hor ? h : w) / 2);
    const lv_color_t ic = lv_obj_get_style_bg_color(s, LV_PART_INDICATOR);
    if (!lv_color_eq(lv_obj_get_style_border_color(s, LV_PART_MAIN), ic))
        lv_obj_set_style_border_color(s, ic, 0);
    if (lv_obj_get_style_border_opa(s, LV_PART_MAIN) != LV_OPA_COVER)
        lv_obj_set_style_border_opa(s, LV_OPA_COVER, 0);
}

void theme_flat_apply(lv_theme_t *, lv_obj_t *obj) {
    if (lv_obj_check_type(obj, &lv_button_class)) lv_obj_add_style(obj, &s_style_flat_btn, 0);
    if (lv_obj_check_type(obj, &lv_slider_class)) {
        lv_obj_add_event_cb(obj, slider_inset_cb, LV_EVENT_SIZE_CHANGED, nullptr);
        lv_obj_add_event_cb(obj, slider_inset_cb, LV_EVENT_STYLE_CHANGED, nullptr);
    }
}
void theme_flat_install(void) {
    lv_display_t *d = lv_display_get_default();
    lv_theme_t *base = d ? lv_display_get_theme(d) : nullptr;
    if (!base || base == &s_theme_flat) return;
    lv_style_init(&s_style_flat_btn);
    lv_style_set_shadow_width(&s_style_flat_btn, 0);
    lv_style_set_shadow_offset_y(&s_style_flat_btn, 0);
    s_theme_flat = *base;
    lv_theme_set_parent(&s_theme_flat, base);
    lv_theme_set_apply_cb(&s_theme_flat, theme_flat_apply);
    lv_display_set_theme(d, &s_theme_flat);
}
}  // namespace

// Public lock API (thin wrappers over the anonymous-namespace implementation above).
void nv_ui_lock(void)        { lock_show(); }
bool nv_ui_is_locked(void)   { return s_lock != nullptr; }
void nv_ui_set_pin_flow(void){ pin_set_show(); }

// Public screen-power API (Home Assistant light entity via nv_mqtt).
void nv_ui_screen_sleep(void)    { screen_sleep_now(); }
void nv_ui_screen_wake(void)     { screen_wake(nullptr); }
bool nv_ui_screen_is_asleep(void){ return s_asleep; }

namespace {

// ---- shell switching: tablet launcher <-> classic desktop
void shell_apply(bool on) {
    if (on == s_classic) return;
    // Drop anything that belongs to the shell being left.
    if (s_search) search_close_apply(nullptr);
    folder_discard();
    if (s_recents_ov) recents_close();
    if (s_shade_open) close_shade();
    exit_edit_mode();
    if (s_min && s_app) { lv_obj_clear_flag(s_app, LV_OBJ_FLAG_HIDDEN); s_min = false; }
    s_classic = on;
    if (on) {
        if (s_launcher)  lv_obj_add_flag(s_launcher, LV_OBJ_FLAG_HIDDEN);
        if (s_statusbar) lv_obj_add_flag(s_statusbar, LV_OBJ_FLAG_HIDDEN);
        nv_gesture_set_edge_enabled(NV_GESTURE_EDGE_TOP, false);    // taskbar tray opens the shade
        nv_gesture_set_edge_enabled(NV_GESTURE_EDGE_BOTTOM, false);
        nv_gesture_set_edge_enabled(NV_GESTURE_EDGE_LEFT, false);
        nvclassic::enable(true);
        nvnotify::set_desktop(true);   // posts pop up over the taskbar
        if (s_fullscreen) nvclassic::set_fullscreen(true);
    } else {
        nvnotify::set_desktop(false);
        nvclassic::enable(false);
        if (s_launcher && !s_app) lv_obj_clear_flag(s_launcher, LV_OBJ_FLAG_HIDDEN);
        if (s_statusbar && !s_fullscreen) lv_obj_clear_flag(s_statusbar, LV_OBJ_FLAG_HIDDEN);
        nv_gesture_set_edge_enabled(NV_GESTURE_EDGE_TOP, s_shade_gesture_on);
        nv_gesture_set_edge_enabled(NV_GESTURE_EDGE_BOTTOM, true);
        nv_gesture_set_edge_enabled(NV_GESTURE_EDGE_LEFT, s_app != nullptr);
    }
    if (s_app && !s_fullscreen) app_frame_apply();
    nv_gesture_raise();
    NV_LOGI(TAG, "shell: %s", on ? "classic desktop" : "tablet");
}

// Settings decide; "automatic" follows the devices with some patience, so a replug or a Bluetooth
// hiccup never flips the screen: 3 s with mouse AND keyboard to switch on, 5 s without to go back.
void shell_tick(lv_timer_t *) {
    // A game holding the mouse gives it back while the system is over it (minimized, shade, lock,
    // pop-down title bar): the pointer must never be stuck on the desktop.
    nv_hid_host_mouse_shell_hold(!s_app || s_min || s_shade_open || s_lock ||
                                 (s_classic && nvclassic::fs_bar_visible()));
    static uint32_t since = 0;
    static bool last = false;
    const bool devices = nv_hid_host_keyboard_present() && nv_hid_host_mouse_present();
    const bool want = s_cfg_classic || (s_cfg_auto && devices);
    if (want == s_classic) { since = 0; return; }
    if (s_fullscreen) return;                     // never under a running game / video
    const uint32_t now = lv_tick_get();
    if (want != last || !since) { since = now; last = want; }
    // A Settings switch applies at once; the automatic mode waits for the devices to settle.
    const bool manual = s_cfg_classic == want && !(s_cfg_auto && !s_cfg_classic);
    const uint32_t wait = manual ? 0 : (want ? 3000 : 5000);
    if (now - since < wait) return;
    since = 0;
    shell_apply(want);
}

void shell_cfg_read(void) {
    s_cfg_classic = nv_config_get_bool("ui_classic", false);
    s_cfg_auto = nv_config_get_bool("ui_cls_auto", false);
}

bool has_long_press_handler(lv_obj_t *o) {
    const uint32_t n = lv_obj_get_event_count(o);
    for (uint32_t i = 0; i < n; i++) {
        lv_event_dsc_t *d = lv_obj_get_event_dsc(o, i);
        if (d && (d->filter & ~(uint32_t)LV_EVENT_PREPROCESS) == LV_EVENT_LONG_PRESSED) return true;
    }
    return false;
}

// Mouse wheel: scroll what is under the pointer, no click needed — the nearest container that
// can still move that way (a list inside a page scrolls before the page).
void ui_wheel(int x, int y, int lines) {
    if (s_asleep) return;
    lv_display_trigger_activity(nullptr);
    lv_point_t p = {x, y};
    lv_obj_t *o = lv_indev_search_obj(lv_layer_top(), &p);
    if (!o) o = lv_indev_search_obj(lv_screen_active(), &p);
    const int32_t dy = lines * 40;                  // px; wheel up shows what is above
    for (; o; o = lv_obj_get_parent(o)) {
        if (!lv_obj_has_flag(o, LV_OBJ_FLAG_SCROLLABLE)) continue;
        const lv_dir_t dir = lv_obj_get_scroll_dir(o);
        if ((dir & LV_DIR_VER) && (dy > 0 ? lv_obj_get_scroll_top(o) > 0 : lv_obj_get_scroll_bottom(o) > 0)) {
            lv_obj_scroll_by_bounded(o, 0, dy, LV_ANIM_ON);
            return;
        }
        if (dir == LV_DIR_HOR && (dy > 0 ? lv_obj_get_scroll_left(o) > 0 : lv_obj_get_scroll_right(o) > 0)) {
            lv_obj_scroll_by_bounded(o, dy, 0, LV_ANIM_ON);
            return;
        }
    }
}

// Mouse right button: the classic desktop's context menus, else the long-press action of what is
// under the pointer (same as holding a finger on it).
void ui_rclick(int x, int y) {
    if (s_asleep || s_lock) return;
    lv_display_trigger_activity(nullptr);
    lv_point_t p = {x, y};
    // A text field under the pointer: the edit menu (Cut / Copy / Paste / Select all), any shell.
    lv_obj_t *hit = lv_indev_search_obj(lv_layer_top(), &p);
    if (!hit) hit = lv_indev_search_obj(lv_screen_active(), &p);
    for (lv_obj_t *t = hit; t; t = lv_obj_get_parent(t))
        if (lv_obj_check_type(t, &lv_textarea_class)) { nvclassic::edit_menu(p, t); return; }
    if (s_classic && nvclassic::context_at(p)) return;
    if (nv_sel_context_at(hit, p)) return;            // an app's own context menu
    lv_obj_t *o = lv_indev_search_obj(lv_layer_top(), &p);
    if (!o) o = lv_indev_search_obj(lv_screen_active(), &p);
    for (; o; o = lv_obj_get_parent(o)) {
        if (!has_long_press_handler(o)) continue;
        lv_obj_send_event(o, LV_EVENT_LONG_PRESSED, nullptr);
        if (lv_obj_is_valid(o)) lv_obj_send_event(o, LV_EVENT_RELEASED, nullptr);
        return;
    }
}

}  // namespace

// ---- services for the classic desktop (nv_ui_internal.h)
namespace nvui {
const lv_image_dsc_t *icon(const NvApp *a, int px) { return icon_scaled(a, px); }
const char *label(const NvApp *a) { return app_label(a); }
int recents(const NvApp **out, int max) {
    int n = 0;
    for (int i = 0; i < s_recents_n && n < max; i++)
        if (const NvApp *a = nv_app_at(s_recents[i])) out[n++] = a;
    return n;
}
int most_used(const NvApp **out, int max) {
    uint32_t best[16];
    if (max > 16) max = 16;
    int n = 0;
    for (int i = 0; i < nv_app_count(); i++) {
        const NvApp *a = nv_app_at(i);
        const uint32_t c = usage_get(a);
        if (!c) continue;
        int pos = n;
        while (pos > 0 && c > best[pos - 1]) pos--;
        if (pos >= max) continue;
        for (int j = (n < max ? n : max - 1); j > pos; j--) { best[j] = best[j - 1]; out[j] = out[j - 1]; }
        best[pos] = c;
        out[pos] = a;
        if (n < max) n++;
    }
    return n;
}
void back(void)        { if (s_app && !s_min) back_clicked(nullptr); }
void open_shade(void)  { ::open_shade(); }
void close_shade(void) { ::close_shade(); }
bool fullscreen(void)  { return s_fullscreen && s_app && !s_min; }
void sleep_now(void)   { screen_sleep_now(); }
void lock(void)        { lock_show(); }
bool asleep(void)      { return s_asleep; }
void wallpaper(lv_obj_t *o) {
    apply_wallpaper(o);
    wall_attach(o);
    // wall_attach aligns for the tablet launcher (under the status bar): the desktop starts at 0.
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++) {
        lv_obj_t *c = lv_obj_get_child(o, (int32_t)i);
        if (lv_obj_check_type(c, &lv_image_class)) { lv_obj_align(c, LV_ALIGN_TOP_MID, 0, 0); break; }
    }
}
bool minimized(void) { return s_min; }
const lv_image_dsc_t *thumb(const NvApp *a) {
    NV_PSRAM_BSS static lv_image_dsc_t d;
    const uint8_t *px = a && a->id ? thumb_get(a->id) : nullptr;
    if (!px) return nullptr;
    d = {};
    d.header.magic = LV_IMAGE_HEADER_MAGIC;
    d.header.cf = LV_COLOR_FORMAT_RGB565;
    d.header.w = kThumbW;
    d.header.h = kThumbH;
    d.header.stride = kThumbW * 2;
    d.data_size = (uint32_t)kThumbW * kThumbH * 2;
    d.data = px;
    return &d;
}
void minimize(void) {
    if (!s_app || s_min) return;   // fullscreen too: the app pauses drawing (nv_ui_chrome_over_app)
    nv_ime_hide();
    nv_focus_clear();
    thumb_capture(s_app_cur);                  // the window as it is now: the preview to come back to
    lv_obj_add_flag(s_app, LV_OBJ_FLAG_HIDDEN);
    s_min = true;
    nvclassic::on_app_changed();
}
void restore(void) {
    if (!s_app || !s_min) return;
    lv_obj_clear_flag(s_app, LV_OBJ_FLAG_HIDDEN);
    s_min = false;
    nvclassic::on_app_changed();
}
void clock_text(char *buf, size_t n) {
    // Real wall clock (NTP-synced once online; build-time seed before that).
    nv_time_format(buf, n, nv_time_is_24h() ? "%H:%M" : "%I:%M %p");
}
nv_wifi_state_t wifi_state(void) {
    return nv_wifi_is_enabled() ? nv_wifi_get_state() : NV_WIFI_DISABLED;
}
lv_color_t wifi_color(const NvTheme *th, nv_wifi_state_t st) {
    // "Online" = associated with an IP AND the internet was actually reached (SNTP synced).
    switch (st) {
        case NV_WIFI_CONNECTED:  return nv_time_is_synced() ? th->success_solid : th->accent;
        case NV_WIFI_FAILED:     return th->danger;
        case NV_WIFI_SCANNING:
        case NV_WIFI_CONNECTING: return th->accent;
        default:                 return th->text_dim;
    }
}
void storage_icons(lv_obj_t *sd, lv_obj_t *usb) {
    // A card the monitor judged unreliable (nv_sd_health): one warning, tap = Settings > Storage.
    // Both shells call this every second; the generation makes it fire once per verdict.
    static uint32_t sd_alert_seen = 0;
    const uint32_t ag = nv_sd_alert_generation();
    if (ag != sd_alert_seen) {
        sd_alert_seen = ag;
        nv_note_opts_t o = {};
        o.tag = "sd-health";
        o.app = "settings";
        o.page = "storage";
        nv_notify_post_ex(NV_NOTE_WARN, nv_tr(NV_STR_STORAGE_SD), nv_tr(NV_STR_SD_UNRELIABLE), &o);
    }
    if (sd) {   // the SD glyph only while a card is actually mounted
        if (nv_sd_is_mounted()) lv_obj_remove_flag(sd, LV_OBJ_FLAG_HIDDEN);
        else                    lv_obj_add_flag(sd, LV_OBJ_FLAG_HIDDEN);
    }
    if (usb) {
        if (nv_usb_storage_mounted_count() > 0) lv_obj_remove_flag(usb, LV_OBJ_FLAG_HIDDEN);
        else                                    lv_obj_add_flag(usb, LV_OBJ_FLAG_HIDDEN);
    }
}
}  // namespace nvui

void nv_ui_start(void) {
    if (!lvgl_port_lock(2000)) {
        NV_LOGE(TAG, "could not lock LVGL to build SystemUI");
        return;
    }
    // Restore the persisted orientation FIRST — everything below measures LV_HOR_RES/
    // LV_VER_RES (grid, status bar, shade, gesture strips).
    if (nv_config_get_int("rotation", 0) == 90)
        lv_display_set_rotation(lv_display_get_default(), LV_DISPLAY_ROTATION_90);

    theme_flat_install();   // before any widget exists: every lv_button gets the flat style
    thumb_init();           // Recents preview slab: at boot, low in PSRAM, never freed

    lv_obj_t *scr = lv_screen_active();
    const NvTheme *th = nv_theme_get();
    apply_wallpaper(scr);
    lv_obj_set_style_text_font(scr, th->font_default, 0);  // inherited default: accents + font-scale
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    // NO screen-level gesture handler — per the nv_gesture standard, system gestures live
    // exclusively on the bezel edge strips below; content swipes can never trigger them.

    build_launcher(scr);
    build_status_bar(scr);
    build_shade(scr);

    // Centralized gesture standard: TOP edge = shade open/close; LEFT edge = in-app back
    // (starts hidden — home has no back). BOTTOM/RIGHT stay unassigned: no strip exists, so a
    // bottom-up swipe is always plain content interaction and can never close an app.
    nv_gesture_init(scr);
    nv_gesture_set_edge(NV_GESTURE_EDGE_TOP,    top_edge_cb,    nullptr);
    nv_gesture_set_edge(NV_GESTURE_EDGE_LEFT,   left_edge_cb,   nullptr);
    nv_gesture_set_edge(NV_GESTURE_EDGE_BOTTOM, bottom_edge_cb, nullptr);   // swipe up = home
    nv_gesture_set_edge_enabled(NV_GESTURE_EDGE_LEFT, false);
    // BOTTOM strip stays enabled everywhere: at home it opens Recents, in an app it goes home.
    nv_gesture_set_edge_enabled(NV_GESTURE_EDGE_BOTTOM, true);

    // IME last, so the shared keyboard sits above the launcher/shade/app plane (top-most).
    nv_ime_init(scr);
    // Re-raise the strips above the keyboard so the edge gestures survive (they occupy
    // disjoint screen regions, but keep the invariant "strips are top-most" uniform).
    nv_gesture_raise();

    // A swipe that starts on a button must never act as a tap on it (see tap_guard_cb).
    tap_guard_scan();
    nv_focus_init();
    nv_hid_host_set_kbd_hook(ui_kbd_hook);
    nv_hid_host_set_rclick_cb(ui_rclick);   // mouse right button: context menus
    nv_hid_host_set_wheel_cb(ui_wheel);     // mouse wheel: scroll under the pointer
    shell_cfg_read();
    s_icon_mode = nv_config_get_int("icon_pack", 0);
    lv_timer_create(shell_tick, 250, nullptr);   // classic desktop on/off (Settings + devices)   // wake / activity / lock PIN from a physical keyboard

    // Live re-render on language OR theme change (handler defers to lv_async_call — see
    // ui_refresh_async). Both topics share one coalesced rebuild.
    nv_event_subscribe(NV_EV_LANG_CHANGED,  on_ui_invalidate, nullptr);
    nv_event_subscribe(NV_EV_THEME_CHANGED, on_ui_invalidate, nullptr);

    // Notification service -> SystemUI: badge + live shade list on every post/clear.
    nv_notify_set_listener(on_notify_changed);

    // Post-update notice: first boot on a new firmware posts a system notification, so the
    // user sees the OTA landed (and with which version) without opening Settings.
    const esp_app_desc_t *ad = esp_app_get_description();
    char lastv[36] = "";
    nv_config_get_str("last_ver", "", lastv, sizeof lastv);
    if (strcmp(lastv, ad->version) != 0) {
        nv_config_set_str("last_ver", ad->version);
        if (lastv[0]) {  // skip the very first boot ever (nothing was "updated")
            char m[64];
            lv_snprintf(m, sizeof m, nv_tr(NV_STR_UPDATED_TO), ad->version);
            nv_notify_post(NV_NOTE_OK, "NucleoOS", m);
        }
    }
    // Pre-update notice: nv_ota's watch (or a manual check) found a newer firmware.
    lv_timer_create(ota_notice_tick, 5000, nullptr);

    // Screen sleep: cached timeout + 1s idle watcher (see the screen-sleep section above).
    s_sleep_s = nv_config_get_int("scr_timeout", 0);
    nv_event_subscribe(NV_EV_SETTINGS_CHANGED, on_sleep_cfg, nullptr);
    lv_timer_create(sleep_tick, 1000, nullptr);

    // USB display link (Second Screen): wake + toast on connect, auto-open on demand.
    nv_event_subscribe(NV_EV_USB_DISPLAY, on_usb_display, nullptr);
    nv_event_subscribe(NV_EV_USB_STORAGE, on_usb_storage, nullptr);

    // Lock on startup: raise the lock immediately when enabled AND a PIN exists (a boot lock with
    // no PIN would be a pointless swipe-away, so require the PIN).
    if (nv_config_get_bool("lock_boot", false) && nv_config_get_bool("lock_en", false)) {
        char pin[6];
        nv_config_get_str("lockpin", "", pin, sizeof pin);
        if (pin[0]) lock_show();
    }

    // An app chosen to open at power-on ("boot_app": the DMD app's "Start at power-on", a cabinet or
    // kiosk display). Not over the lock screen nor the first-boot wizard; a second after the shell is
    // up, so the app finds Wi-Fi and the launcher settled.
    NV_PSRAM_BSS static char s_boot_app[24];
    nv_config_get_str("boot_app", "", s_boot_app, sizeof s_boot_app);
    if (s_boot_app[0] && !s_lock)
        lv_timer_set_repeat_count(lv_timer_create([](lv_timer_t *) {
            if (!s_lock && !s_exit_locked && !s_app_cur) nv_ui_open_app_id(s_boot_app);
        }, 1000, nullptr), 1);

    icons_prewarm(4000);                       // after boot settles: the first Start / launcher view is instant
    lvgl_port_unlock();
    NV_LOGI(TAG, "SystemUI up: %d apps + shade + gestures", nv_app_count());
}

// ================================================================= input diagnostics
// GET /api/ui/input (nv_web): a text dump of the UI's input state — the LVGL internals of every
// pointer indev (pressed object, scroll object, wait-until-release, ...), the gesture/tap-guard
// flags, the open overlays, the raw touch cache and the recent indev event trace. Used to find why
// the real touch indev stopped acting while the synthetic one still works. LVGL thread (lock held).
namespace {
const char *dbg_name(const lv_obj_t *o) {
    if (!o) return "-";
    const struct { const lv_obj_t *p; const char *n; } k[] = {
        {s_notif_clear, "notif_clear"}, {s_notif_list, "notif_list"}, {s_shade, "shade"},
        {s_shade_scrim, "scrim"}, {s_launcher, "launcher"}, {s_strip, "strip"}, {s_dock, "dock"},
        {s_statusbar, "statusbar"}, {s_app, "app"}, {s_app_content, "app_content"},
        {s_recents_ov, "recents"}, {s_search, "search"}, {s_fold, "folder"}, {s_lock, "lock"},
        {s_wake_catch, "wake_catch"}, {lv_layer_top(), "layer_top"}, {lv_layer_sys(), "layer_sys"},
        {lv_screen_active(), "screen"},
    };
    for (const auto &e : k) if (e.p && o == e.p) return e.n;
    for (int i = 0; i < s_tile_n && i < kMaxEntries; i++) if (o == s_tiles[i]) return "tile";
    return nullptr;
}
const char *dbg_cls(const lv_obj_class_t *c) {
    if (!c) return "?";
    if (c == &lv_button_class) return "btn";
    if (c == &lv_label_class) return "label";
    if (c == &lv_image_class) return "img";
    if (c == &lv_slider_class) return "slider";
    if (c == &lv_textarea_class) return "ta";
    if (c == &lv_buttonmatrix_class || c == &lv_keyboard_class) return "kbd";
    if (c == &lv_canvas_class) return "canvas";
    if (c == &lv_obj_class) return "obj";
    return "other";
}
// Describe a LIVE object (validated before any dereference).
void dbg_live(char *b, size_t n, lv_obj_t *o) {
    if (!o) { lv_snprintf(b, n, "-"); return; }
    if (!lv_obj_is_valid(o)) { lv_snprintf(b, n, "%p(INVALID)", (void *)o); return; }
    const char *nm = dbg_name(o);
    lv_obj_t *p = lv_obj_get_parent(o);
    const char *pn = p ? dbg_name(p) : nullptr;
    lv_snprintf(b, n, "%s%s%s<%s", nm ? nm : dbg_cls(lv_obj_get_class(o)),
                lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) ? "[HIDDEN]" : "",
                lv_obj_has_flag(o, LV_OBJ_FLAG_CLICKABLE) ? "" : "[noclick]",
                pn ? pn : (p ? dbg_cls(lv_obj_get_class(p)) : "-"));
}
const char *dbg_code(uint16_t c) {
    switch (c) {
        case LV_EVENT_PRESSED: return "PRESSED";
        case LV_EVENT_RELEASED: return "RELEASED";
        case LV_EVENT_CLICKED: return "CLICKED";
        case LV_EVENT_SHORT_CLICKED: return "SHORT_CLICKED";
        case LV_EVENT_LONG_PRESSED: return "LONG_PRESSED";
        case LV_EVENT_LONG_PRESSED_REPEAT: return "LONG_REPEAT";
        case LV_EVENT_GESTURE: return "GESTURE";
        case LV_EVENT_HOVER_OVER: return "HOVER_OVER";
        case LV_EVENT_HOVER_LEAVE: return "HOVER_LEAVE";
        default: return nullptr;
    }
}
}  // namespace

size_t nv_ui_input_debug(char *out, size_t n) {
    size_t w = 0;
    auto put = [&](const char *fmt, auto... a) {
        if (w < n) w += (size_t)lv_snprintf(out + w, n - w, fmt, a...);
    };
    put("flags claimed=%d press=(%d,%d) pg=%d shade_open=%d shade_y=%d sd=%d notif_dirty=%d app=%s "
        "edit=%d drag=%d recents=%d search=%d folder=%d lock=%d asleep=%d wake_catch=%d tick=%u\n",
        (int)s_press[0].claimed, (int)s_press[0].pt.x, (int)s_press[0].pt.y, (int)s_pg_mode, (int)s_shade_open,
        s_shade ? (int)lv_obj_get_y(s_shade) : -1, (int)s_sd_mode, (int)s_notif_dirty,
        nv_ui_current_app_id(), (int)s_launcher_edit, s_drag_slot, s_recents_ov != nullptr,
        s_search != nullptr, s_fold != nullptr, s_lock != nullptr, (int)s_asleep,
        s_wake_catch != nullptr, (unsigned)lv_tick_get());
    char a[96], sc[96], lp[96], hv[96];
    for (lv_indev_t *i = lv_indev_get_next(nullptr); i; i = lv_indev_get_next(i)) {
        if (lv_indev_get_type(i) != LV_INDEV_TYPE_POINTER) continue;
        dbg_live(a, sizeof a, i->pointer.act_obj);
        dbg_live(sc, sizeof sc, i->pointer.scroll_obj);
        dbg_live(lp, sizeof lp, i->pointer.last_pressed);
        dbg_live(hv, sizeof hv, i->pointer.last_hovered);
        put("indev %s %p en=%d st=%d prev=%d wait_rel=%d reset_q=%d stop_q=%d long_pr=%d mode=%d "
            "pt=(%d,%d) gdir=%d timer_paused=%d\n  act=%s\n  scroll=%s\n  last_pressed=%s\n  hovered=%s\n",
            i == s_auto_indev ? "AUTO" : "REAL", (void *)i, (int)i->enabled, (int)i->state,
            (int)i->prev_state, (int)i->wait_until_release, (int)i->reset_query,
            (int)i->stop_processing_query, (int)i->long_pr_sent, (int)i->mode,
            (int)i->pointer.act_point.x, (int)i->pointer.act_point.y, (int)i->pointer.gesture_dir,
            i->read_timer ? (int)lv_timer_get_paused(i->read_timer) : -1, a, sc, lp, hv);
    }
    const uint32_t tn = lv_obj_get_child_count(lv_layer_top());
    put("layer_top children=%u:", (unsigned)tn);
    for (uint32_t k = 0; k < tn && k < 8; k++) { dbg_live(a, sizeof a, lv_obj_get_child(lv_layer_top(), (int32_t)k)); put(" %s", a); }
    const uint32_t sn = lv_obj_get_child_count(lv_screen_active());
    put("\nscreen children=%u (topmost last):", (unsigned)sn);
    for (uint32_t k = 0; k < sn && k < 16; k++) { dbg_live(a, sizeof a, lv_obj_get_child(lv_screen_active(), (int32_t)k)); put(" %s", a); }
    int16_t tx[NV_TOUCH_MAX], ty[NV_TOUCH_MAX];
    const int tc = nv_hal_touch_points(tx, ty, NV_TOUCH_MAX);
    put("\ntouch cache n=%d", tc);
    for (int k = 0; k < tc; k++) put(" (%d,%d)", (int)tx[k], (int)ty[k]);
    put("\ntrace (oldest first, ms before now):\n");
    const uint32_t now = lv_tick_get();
    const int cnt = s_intrace_w < kInTraceN ? s_intrace_w : kInTraceN;
    for (int k = 0; k < cnt; k++) {
        const InTrace &t = s_intrace[(s_intrace_w - cnt + k) % kInTraceN];
        const char *cn = dbg_code(t.code);
        const char *on = dbg_name(t.obj), *pn = dbg_name(t.par), *gn = dbg_name(t.gpar);
        char cbuf[12];
        if (!cn) { lv_snprintf(cbuf, sizeof cbuf, "ev%u", (unsigned)t.code); cn = cbuf; }
        put(" -%6u %s %-13s%s (%4d,%3d) %s<%s<%s\n", (unsigned)(now - t.tick),
            t.ind == s_auto_indev ? "A" : "R", cn, t.stopped ? " STOP" : "", (int)t.x, (int)t.y,
            on ? on : dbg_cls(t.cls), pn ? pn : (t.par ? "?" : "-"), gn ? gn : (t.gpar ? "?" : "-"));
    }
    return w < n ? w : n;
}
