// nv_wasm — WAMR bring-up, host-import ABI v1, manifest v2, async runner. See nv_wasm.h.
#include "nv_wasm.h"
#include "nv_log.h"
#include "nv_config.h"     // developer mode ("store_unsigned"): an unsigned app.aot may run
#include "nv_seclog.h"     // a refused app.aot is a security event
#include "nv_sd.h"
#include "nv_i18n.h"
#include "nv_audio.h"
#include "nv_tts.h"
#include "nv_memory_broker.h"
#include "nv_mem_attr.h"
#include "nv_wasm_snd.h"     // ABI v15 game sound mixer   // NV_PSRAM_BSS: host-side caches/scratch out of internal SRAM
#include "nv_wasm_wasi.h" // WASI preview1 guests (wasi-sdk): stdio, sandboxed data folder, sleep
#include "nv_hid_host.h"   // ABI v9 nv.gfx_pad: USB keyboard for games
#include "nv_pad.h"        // ABI v9/v11: game controllers (USB HID, XInput, Bluetooth LE)
#include "voxel_nv.h"     // ABI v20 VoxelSpaceNG terrain engine (nv.vs_*, nv_wasm_vs.cpp)
#include "vertice.h"      // ABI v9 Vertice 3D engine (nv.vx_*)
#include "nv_wasm_w4.h"   // WASM-4 carts: env drawing/sound imports, touch gamepad, frame loop helpers
#include "nv_wasm_net.h"  // ABI v12 network imports (http_req, ws_*, mqtt_*, ha_*)

#include "wasm_export.h"
#include "cJSON.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_heap_caps.h"
#include "esp_pthread.h"
#include "esp_netif.h"                 // ABI v5 net.ip (our STA IPv4)
#include "lwip/sockets.h"              // ABI v5 UDP net imports (LAN multiplayer)
#include "esp_http_client.h"           // HTTP client
#include "esp_crt_bundle.h"            // HTTPS root cert bundle
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <ctime>
#include <cerrno>
#include <fcntl.h>
#include <pthread.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

extern "C" uint8_t *os_thread_get_stack_boundary(void);   // WAMR platform layer (esp-idf)

#ifndef NV_WASI_ARGS_CAP
#define NV_WASI_ARGS_CAP 256   // nv_wasm_wasi.h (WASI disabled): console args are unused then
#endif

static const char *TAG = "wasm";

namespace {

bool s_ready = false;

constexpr size_t   kMaxModuleSize   = 6 * 1024 * 1024;   // app.wasm cap (PSRAM-backed)
constexpr size_t   kMaxAotSize      = 20 * 1024 * 1024;   // app.aot: native code is bigger (== store cap)
constexpr uint32_t kMinHeap         = 64 * 1024;
constexpr uint32_t kMaxHeap         = 16 * 1024 * 1024;
constexpr uint32_t kMinStackKb      = 4,    kMaxStackKb   = 256,     kDefStackKb   = 16;
constexpr uint32_t kMinTimeoutMs    = 1000, kMaxTimeoutMs = 120000,  kDefTimeoutMs = 10000;
constexpr size_t   kWorkerNativeStk = 48 * 1024;          // pthread stack for the interp loop
// Console runs (Terminal): interpreters like Lua/QuickJS recurse deeply, run AOT code on the native
// stack and nest nv.try_call host frames, so they get a bigger stack (PSRAM) and a native-stack
// limit that keeps kConsoleStackGuard bytes free for the host code a WASI call runs (FATFS, VFS).
constexpr size_t   kConsoleNativeStk = 256 * 1024;
constexpr size_t   kConsoleStackGuard = 24 * 1024;
constexpr size_t   kOutCap          = 4096;               // per-run nv.print buffer
constexpr int      kInstrBudget     = 200'000'000;        // hard per-run opcode ceiling (anti-wedge)

struct Exec;   // fwd

// One WASM invocation, carried to the worker pthread (WAMR pthread_self requires a pthread) and
// set as exec-env user-data so host imports can find their run's permissions + output sinks.
struct RunReq {
    const uint8_t *mod;
    uint32_t       mod_size;
    const char    *fn;
    uint32_t       argv[4];
    uint32_t       argc;
    uint32_t       perms;        // granted capabilities (OR of nv_wperm_t)
    uint32_t       heap_size;    // module instance heap
    uint32_t       stack_size;   // WASM operand stack
    bool           game;         // ABI v2 game run: no opcode cap (present() is the liveness point)
    bool           w4;           // WASM-4 cart: the host drives start()/update() (w4_loop)
    bool           console;      // Terminal run: stdin pipe, argv, no opcode cap, output backpressure
    bool           realtime;     // manifest "net_realtime" with "net": Bluetooth background reconnect rare
    const char    *args;         // console command line after the program name (Exec-owned)
    const char    *fallback;     // app.wasm to load instead when `mod` is an app.aot WAMR rejects
    void          *code_blk;     // app.aot: block placed for its native code (os_mmap_set_exec_handoff)
    size_t         code_size;
    void          *mem_blk;      // interpreter run: block placed for its linear memory (os_mmap_set_handoff)
    char           tag[44];      // log tag ("wasmapp" or "app:<id>")
    Exec          *ex;           // async sink; NULL on the synchronous demo paths
    char          *out;          // sync fallback sink (demo paths)
    size_t         out_n;
    size_t         out_len;
    bool           ok;
    char           err[128];
};

// The running app's manifest (~1.8 KB): task context only, so PSRAM rather than internal RAM.
NV_PSRAM_BSS nv_wasm_app_t s_exec_app;

// The single async run (solo-mode: one app at a time). UI side polls under `lock`; the worker
// and host imports write under the same lock. Nothing here touches LVGL.
struct Exec {
    pthread_mutex_t     lock = PTHREAD_MUTEX_INITIALIZER;
    nv_wrun_state_t     state = NV_WRUN_IDLE;
    nv_wrun_id_t        run_id = NV_WRUN_NONE;   // the claimed run (RUNNING/DONE); NONE while idle
    nv_wrun_id_t        next_id = 1;             // ids are never reused (0 = NV_WRUN_NONE is skipped)
    // A run collected by someone other than its owner (a start, the broker or an uninstall
    // discarding a finished run) leaves its result here, so the owner's collect_run still gets it.
    struct { nv_wrun_id_t id; bool ok; uint32_t ms; char err[128]; } orphan{};
    pthread_t           thread{};
    bool                thread_valid = false;
    nv_wasm_app_t      &app = s_exec_app;
    uint8_t            *bytes = nullptr;      // loaded app.wasm (freed on collect)
    wasm_module_inst_t  inst = nullptr;       // valid only while the worker runs (for terminate)
    bool                abort_req = false;
    int                 term_pending = 0;     // in-flight wasm_runtime_terminate() tasks (see abort);
                                              // collect() waits for this to hit 0 before freeing inst
    char               *outbuf = nullptr;     // linear per-run buffer (PSRAM), reset each start
    size_t              out_w = 0, out_r = 0;
    bool                out_trunc = false, out_trunc_told = false;
    struct { int kind; char msg[64]; } toasts[4];
    int                 toast_n = 0;
    int64_t             t_start_us = 0;
    uint32_t            elapsed_ms = 0;
    char                args[NV_WASI_ARGS_CAP] = "";   // console command line (RunReq::args)
    // ABI v5 UDP socket (LAN multiplayer). One per run, opened by nv.net_open, closed on collect.
    int                 net_fd = -1;
    uint32_t            net_from_ip = 0;    // sender of the last net_recv (opaque network-order token)
    uint16_t            net_from_port = 0;
    RunReq              req{};
};
Exec s_exec;

// ABI v7 launch-file grant (the one file a run may read via nv.open_*). `pending` is set by
// nv_wasm_exec_set_launch_file and moved into `path` when exec_start claims the engine; all fields
// are guarded by s_exec.lock. `path` only changes while no worker exists (claim before the spawn,
// clear on collect/unclaim), so a run can never see another run's file. Task-context only: PSRAM.
constexpr size_t kGrantPathMax = 256;   // == NV_OPEN_PATH_MAX (nv_ui), NUL included
struct Grant {
    char         pending[kGrantPathMax];
    TaskHandle_t pending_owner;          // task that set `pending`: only its own start consumes it
    char         path[kGrantPathMax];    // the running app's grant ("" = none)
    uint32_t     sd_gen;                 // nv_sd_generation() at start: a remounted card voids it
};
NV_PSRAM_BSS Grant s_grant;

// Console request (Terminal): parked by nv_wasm_exec_set_console for the same task's next start,
// exactly like the launch-file grant. Guarded by s_exec.lock.
struct ConsoleReq {
    bool         pending;
    TaskHandle_t owner;
    char         args[NV_WASI_ARGS_CAP];
    char         cwd[NV_WASI_PATH_CAP];         // the Terminal's folder (PWD of the next console runs)
    int          cols, rows;                    // the Terminal's grid ("tty" apps: COLUMNS / LINES)
};
NV_PSRAM_BSS ConsoleReq s_console;

// ---- ABI v2 game surface -----------------------------------------------------------------------
// A double-buffered RGB565 canvas shared between the guest (worker thread, via the nv.gfx_* draw
// imports) and the UI (LVGL thread, which shows finished frames). The guest draws into buf[draw_idx]
// and calls gfx_present(): the frame is published (ready_idx) and the worker blocks until the UI
// has consumed it (frame pacing). draw_idx then flips, so the UI can keep rendering the shown
// buffer while the guest fills the other one — two buffers, no tearing, no per-pixel locking.
// Shared flags (frame_ready / ready_idx / want_stop / input) are guarded by s_exec.lock; the draw
// commands touch only buf[draw_idx], which the UI never writes, so they run lock-free.
struct Gfx {
    bool      open      = false;
    int       w         = 0, h = 0;
    int       rot       = 0;      // ABI v19: quarter turns the UI shows the canvas with (w x h = upright)
    uint16_t *buf[2]    = {nullptr, nullptr};
    int       cap_px    = 0;
    int       draw_idx  = 0;      // worker draws here (worker-only)
    int       ready_idx = 0;      // UI shows here (guarded)
    bool      dirty     = true;   // worker-only: any draw since last present (skip republish when clean)
    bool      frame_ready = false;
    bool      want_stop   = false;
    int       in_x = 0, in_y = 0, in_state = 0;
    int       back_req    = 0;      // OS back-gesture requests, consumed by nv_gfx_back()
    // ABI v6 dirty-rect engine: in persist mode the guest keeps ONE buffer across frames (no swap,
    // no auto-clear) and every draw unions its bbox into (dx0,dy0)-(dx1,dy1); present republishes and
    // the UI re-blits ONLY that region (LVGL flush is PPA-accelerated) — the console-style path that
    // turns a full-screen 1024x600 repaint (bandwidth-bound, ~2 fps) into a few small blits.
    bool      persist     = false;
    int       dx0 = 1, dy0 = 1, dx1 = 0, dy1 = 0;   // dirty bbox being accumulated; empty when dx1<=dx0
    int       pdx0 = 0, pdy0 = 0, pdx1 = 0, pdy1 = 0;// dirty bbox of the PUBLISHED frame (for the UI)
    uint16_t *bg = nullptr; int bg_cap = 0;         // background cache for cheap sprite-erase (bg_restore)
    int       bl_pending  = -1;     // ABI v4: backlight % the guest asked for (-1 = none). The WORKER
                                    // only records it here; the UI thread applies it via LEDC (single-
                                    // threaded peripheral access) and restores brightness on teardown.
    volatile uint32_t present_seq = 0;   // liveness heartbeat: bumped on every present (see nv_wasm.h)
    // Multi-touch snapshot (canvas coords), pushed each frame by the UI via nv_wasm_gfx_set_multi.
    // Parallel to in_x/in_y (finger 0): games that want >1 finger read gfx_touch_count/_point.
    int       mt_x[5] = {}, mt_y[5] = {}, mt_cnt = 0;
    // Asynchronous present (scaled canvases, whose frames the UI blits by the PPA inside its poll):
    // present() publishes and returns at once; the worker only waits, before drawing over a buffer,
    // until the UI has finished blitting the frame that buffer held. The game renders frame N+1 while
    // the UI shows frame N instead of idling until the UI's next poll picks N up. Guarded.
    bool      async_ok  = false;   // set by the UI (nv_wasm_gfx_set_async) for its PPA-blit path
    uint32_t  pub_seq   = 0;       // frames published
    uint32_t  taken_seq = 0;       // the frame the UI took last
    uint32_t  done_seq  = 0;       // the last frame whose buffer the UI is done reading
};
Gfx s_gfx;

inline uint16_t *gfx_dst(void) { s_gfx.dirty = true; return s_gfx.buf[s_gfx.draw_idx]; }
inline void gfx_px(int x, int y, uint16_t c) {
    if ((unsigned)x < (unsigned)s_gfx.w && (unsigned)y < (unsigned)s_gfx.h)
        s_gfx.buf[s_gfx.draw_idx][y * s_gfx.w + x] = c;
}

// ABI v6: union a draw's bbox into the frame's dirty region (only meaningful in persist mode; harmless
// otherwise). Clamped to the canvas. present() re-blits exactly this rect.
inline void mark_dirty(int64_t x64, int64_t y64, int64_t w, int64_t h) {
    if (!s_gfx.persist) return;
    // 64-bit: guest coordinates near INT_MAX must not wrap x + w round to the canvas.
    const int64_t ex = x64 + w, ey = y64 + h;
    if (x64 < 0) x64 = 0; if (y64 < 0) y64 = 0;
    const int x1 = (int)(ex > s_gfx.w ? s_gfx.w : ex), y1 = (int)(ey > s_gfx.h ? s_gfx.h : ey);
    if (x64 >= x1 || y64 >= y1) return;
    const int x = (int)x64, y = (int)y64;
    if (s_gfx.dx1 <= s_gfx.dx0) { s_gfx.dx0 = x; s_gfx.dy0 = y; s_gfx.dx1 = x1; s_gfx.dy1 = y1; }
    else { if (x < s_gfx.dx0) s_gfx.dx0 = x; if (y < s_gfx.dy0) s_gfx.dy0 = y;
           if (x1 > s_gfx.dx1) s_gfx.dx1 = x1; if (y1 > s_gfx.dy1) s_gfx.dy1 = y1; }
}

// Allocate (or reuse) the two canvas buffers for a game of w×h. UI thread, before the worker runs.
bool gfx_open(int w, int h) {
    if (w < 16) w = 16;
    if (w > 1024) w = 1024;
    if (h < 16) h = 16;
    if (h > 600) h = 600;
    const int px = w * h;
    if (!s_gfx.buf[0] || !s_gfx.buf[1] || s_gfx.cap_px < px) {
        for (int i = 0; i < 2; i++) { if (s_gfx.buf[i]) heap_caps_free(s_gfx.buf[i]); s_gfx.buf[i] = nullptr; }
        for (int i = 0; i < 2; i++) {
            s_gfx.buf[i] = (uint16_t *)heap_caps_aligned_calloc(64, 1, (size_t)px * 2,
                                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!s_gfx.buf[i]) {
                for (int j = 0; j < 2; j++) { if (s_gfx.buf[j]) heap_caps_free(s_gfx.buf[j]); s_gfx.buf[j] = nullptr; }
                s_gfx.cap_px = 0;
                return false;
            }
        }
        s_gfx.cap_px = px;
    } else {
        memset(s_gfx.buf[0], 0, (size_t)px * 2);
        memset(s_gfx.buf[1], 0, (size_t)px * 2);
    }
    s_gfx.w = w; s_gfx.h = h; s_gfx.rot = 0;
    s_gfx.draw_idx = 0; s_gfx.ready_idx = 0;
    s_gfx.frame_ready = false; s_gfx.want_stop = false;
    s_gfx.pub_seq = s_gfx.taken_seq = s_gfx.done_seq = 0;
    s_gfx.dirty = true;
    s_gfx.in_x = s_gfx.in_y = s_gfx.in_state = 0;
    s_gfx.back_req = 0;
    s_gfx.open = true;
    return true;
}

// ---- host imports (the "syscalls" a WASM app may call) -----------------------------------------
// WAMR signature '$' delivers a validated, NUL-terminated native char* into app memory and '*~'
// a validated (ptr,len) buffer — an out-of-bounds pointer traps the module, never the OS. The
// worker is NOT the LVGL thread, so imports never touch UI: prints/toasts are queued under the
// exec lock and drained by the UI from an LVGL timer.

RunReq *req_of(wasm_exec_env_t env) {
    return static_cast<RunReq *>(wasm_runtime_get_user_data(env));
}

bool perm_ok(RunReq *r, uint32_t bit, const char *what) {
    if (r && (r->perms & bit)) return true;
    NV_LOGW(r ? r->tag : TAG, "%s denied (missing permission)", what);
    return false;
}

void emit_out(RunReq *r, const char *s) {
    if (!r || !s) return;
    const size_t len = strlen(s);
    if (r->ex) {
        Exec *ex = r->ex;
        pthread_mutex_lock(&ex->lock);
        if (ex->outbuf) {
            size_t room = kOutCap - ex->out_w;
            size_t k = len + 1 <= room ? len : (room ? room - 1 : 0);   // keep room for '\n'
            if (k < len) ex->out_trunc = true;
            memcpy(ex->outbuf + ex->out_w, s, k);
            ex->out_w += k;
            if (ex->out_w < kOutCap) ex->outbuf[ex->out_w++] = '\n';
        }
        pthread_mutex_unlock(&ex->lock);
    } else if (r->out && r->out_len < r->out_n) {
        int k = snprintf(r->out + r->out_len, r->out_n - r->out_len, "%s\n", s);
        if (k > 0) r->out_len += (size_t)k;
    }
}

#if CONFIG_WAMR_ENABLE_LIBC_WASI
// WASI stdout/stderr land in the same buffer as nv.print, but as raw bytes: the guest's libc does
// its own line buffering, so no newline is added per write. Runs on the worker.
//
// A console run never loses output: when the buffer is full the guest waits for the Terminal to
// drain it (an abort releases the wait). Other runs keep the old behaviour (truncate, report once).
void wasi_sink(void *ctx, int stream, const char *data, size_t len) {
    (void)stream;
    RunReq *r = static_cast<RunReq *>(ctx);
    if (!r || !data || !len) return;
    if (r->ex) {
        Exec *ex = r->ex;
        while (len) {
            pthread_mutex_lock(&ex->lock);
            if (!ex->outbuf) { pthread_mutex_unlock(&ex->lock); return; }
            if (ex->out_r && ex->out_w == kOutCap) {   // reclaim what the UI already read
                memmove(ex->outbuf, ex->outbuf + ex->out_r, ex->out_w - ex->out_r);
                ex->out_w -= ex->out_r;
                ex->out_r = 0;
            }
            const size_t room = kOutCap - ex->out_w;
            const size_t k = len <= room ? len : room;
            memcpy(ex->outbuf + ex->out_w, data, k);
            ex->out_w += k;
            data += k;
            len -= k;
            const bool wait = len && r->console && !ex->abort_req;
            if (len && !wait) ex->out_trunc = true;
            pthread_mutex_unlock(&ex->lock);
            if (!wait) return;
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    } else if (r->out && r->out_len + 1 < r->out_n) {
        size_t k = r->out_n - 1 - r->out_len;
        if (k > len) k = len;
        memcpy(r->out + r->out_len, data, k);
        r->out_len += k;
        r->out[r->out_len] = '\0';
    }
}
#endif

// legacy slice-1 import (kept so already-installed apps keep running)
void host_log(wasm_exec_env_t env, int32_t v) {
    RunReq *r = req_of(env);
    if (!perm_ok(r, NV_WPERM_LOG, "env.host_log")) return;
    NV_LOGI(r->tag, "host_log(%d)", (int)v);
    char line[32];
    snprintf(line, sizeof line, "host_log(%d)", (int)v);
    emit_out(r, line);
}

void nvi_print(wasm_exec_env_t env, const char *msg) {
    RunReq *r = req_of(env);
    if (!perm_ok(r, NV_WPERM_LOG, "nv.print")) return;
    emit_out(r, msg ? msg : "");
}

void nvi_log(wasm_exec_env_t env, int32_t level, const char *msg) {
    RunReq *r = req_of(env);
    if (!perm_ok(r, NV_WPERM_LOG, "nv.log")) return;
    if (!msg) msg = "";
    switch (level) {
        case 0:  NV_LOGE(r->tag, "%s", msg); break;
        case 1:  NV_LOGW(r->tag, "%s", msg); break;
        case 3:  NV_LOGD(r->tag, "%s", msg); break;
        default: NV_LOGI(r->tag, "%s", msg); break;
    }
}

void nvi_toast(wasm_exec_env_t env, int32_t kind, const char *msg) {
    RunReq *r = req_of(env);
    if (!perm_ok(r, NV_WPERM_UI, "nv.toast")) return;
    if (!msg || !msg[0]) return;
    if (!r->ex) { NV_LOGI(r->tag, "toast(%d): %s", (int)kind, msg); return; }
    Exec *ex = r->ex;
    pthread_mutex_lock(&ex->lock);
    if (ex->toast_n < (int)(sizeof(ex->toasts) / sizeof(ex->toasts[0]))) {
        auto &t = ex->toasts[ex->toast_n++];
        t.kind = kind < 0 ? 0 : (kind > 3 ? 3 : kind);
        snprintf(t.msg, sizeof t.msg, "%s", msg);
    } else {
        NV_LOGW(r->tag, "toast queue full, dropped: %s", msg);
    }
    pthread_mutex_unlock(&ex->lock);
}

int32_t nvi_millis(wasm_exec_env_t) {
    return (int32_t)(esp_timer_get_time() / 1000);
}

int64_t nvi_time_unix(wasm_exec_env_t) {
    return (int64_t)time(nullptr);
}

int32_t nvi_lang(wasm_exec_env_t, char *buf, uint32_t len) {
    static const char *codes[NV_LANG_COUNT] = {"en", "it", "es", "fr", "de"};
    const nv_lang_t l = nv_i18n_get_lang();
    const char *code = (l >= 0 && l < NV_LANG_COUNT) ? codes[l] : "en";
    if (!buf || len == 0) return 0;
    const int k = snprintf(buf, len, "%s", code);
    return k < 0 ? 0 : (k >= (int)len ? (int32_t)len - 1 : k);
}

int32_t nvi_rand(wasm_exec_env_t) {
    return (int32_t)esp_random();
}

void nvi_sleep_ms(wasm_exec_env_t env, int32_t ms) {
    if (ms <= 0) return;
    // Honor abort/timeout. A guest that sleeps between opcodes (while(1){ nv_sleep_ms(); }) never
    // burns enough opcodes to hit the instruction cap, so it would ignore Stop / the manifest
    // watchdog forever. When abort_req is set, return immediately: the loop then spins freely and
    // trips the instruction limit within seconds, the worker reaches DONE, and the engine frees up.
    RunReq *r = req_of(env);
    if (r && r->ex) {
        pthread_mutex_lock(&r->ex->lock);
        const bool ab = r->ex->abort_req;
        pthread_mutex_unlock(&r->ex->lock);
        if (ab) return;
    }
    if (ms > 1000) ms = 1000;   // keep runs responsive; the manifest timeout is the real bound
    vTaskDelay(pdMS_TO_TICKS(ms));
}

// 5x7 row-major font (bit4 = leftmost) for gfx_text — space, 0-9, A-Z, and HUD symbols.
static const uint8_t FONT5x7[][7] = {
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  // ' '
    { 0x0e, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0e },  // '0'
    { 0x04, 0x0c, 0x04, 0x04, 0x04, 0x04, 0x0e },  // '1'
    { 0x0e, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1f },  // '2'
    { 0x1f, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0e },  // '3'
    { 0x02, 0x06, 0x0a, 0x12, 0x1f, 0x02, 0x02 },  // '4'
    { 0x1f, 0x10, 0x1e, 0x01, 0x01, 0x11, 0x0e },  // '5'
    { 0x06, 0x08, 0x10, 0x1e, 0x11, 0x11, 0x0e },  // '6'
    { 0x1f, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 },  // '7'
    { 0x0e, 0x11, 0x11, 0x0e, 0x11, 0x11, 0x0e },  // '8'
    { 0x0e, 0x11, 0x11, 0x0f, 0x01, 0x02, 0x0c },  // '9'
    { 0x0e, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11 },  // 'A'
    { 0x1e, 0x11, 0x11, 0x1e, 0x11, 0x11, 0x1e },  // 'B'
    { 0x0e, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0e },  // 'C'
    { 0x1c, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1c },  // 'D'
    { 0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x1f },  // 'E'
    { 0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x10 },  // 'F'
    { 0x0e, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0f },  // 'G'
    { 0x11, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11 },  // 'H'
    { 0x0e, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0e },  // 'I'
    { 0x07, 0x02, 0x02, 0x02, 0x12, 0x12, 0x0c },  // 'J'
    { 0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11 },  // 'K'
    { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1f },  // 'L'
    { 0x11, 0x1b, 0x15, 0x11, 0x11, 0x11, 0x11 },  // 'M'
    { 0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11 },  // 'N'
    { 0x0e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e },  // 'O'
    { 0x1e, 0x11, 0x11, 0x1e, 0x10, 0x10, 0x10 },  // 'P'
    { 0x0e, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0d },  // 'Q'
    { 0x1e, 0x11, 0x11, 0x1e, 0x14, 0x12, 0x11 },  // 'R'
    { 0x0f, 0x10, 0x10, 0x0e, 0x01, 0x01, 0x1e },  // 'S'
    { 0x1f, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 },  // 'T'
    { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e },  // 'U'
    { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0a, 0x04 },  // 'V'
    { 0x11, 0x11, 0x11, 0x15, 0x15, 0x1b, 0x11 },  // 'W'
    { 0x11, 0x11, 0x0a, 0x04, 0x0a, 0x11, 0x11 },  // 'X'
    { 0x11, 0x11, 0x0a, 0x04, 0x04, 0x04, 0x04 },  // 'Y'
    { 0x1f, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1f },  // 'Z'
    { 0x00, 0x00, 0x00, 0x1f, 0x00, 0x00, 0x00 },  // '-'
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x06 },  // '.'
    { 0x00, 0x06, 0x06, 0x00, 0x06, 0x06, 0x00 },  // ':'
    { 0x19, 0x19, 0x02, 0x04, 0x08, 0x13, 0x13 },  // '%'
    { 0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x10 },  // '/'
    { 0x10, 0x08, 0x04, 0x02, 0x04, 0x08, 0x10 },  // '>'
    { 0x01, 0x02, 0x04, 0x08, 0x04, 0x02, 0x01 },  // '<'
    { 0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04 },  // '!'
    { 0x00, 0x04, 0x04, 0x1f, 0x04, 0x04, 0x00 },  // '+'
    { 0x00, 0x00, 0x11, 0x0a, 0x04, 0x0a, 0x11 },  // 'x'
    { 0x04, 0x04, 0x08, 0x00, 0x00, 0x00, 0x00 },  // apostrophe
    { 0x00, 0x00, 0x00, 0x00, 0x0c, 0x04, 0x08 },  // ','
    { 0x00, 0x00, 0x1f, 0x00, 0x1f, 0x00, 0x00 },  // '='
    { 0x0e, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04 },  // '?'
    { 0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02 },  // '('
    { 0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08 },  // ')'
    { 0x0a, 0x0a, 0x1f, 0x0a, 0x1f, 0x0a, 0x0a },  // '#'
    { 0x00, 0x04, 0x15, 0x0e, 0x15, 0x04, 0x00 },  // '*'
};
int font_glyph(char c) {
    if (c >= 'a' && c <= 'z') c -= 32;
    if (c == ' ') return 0;
    if (c >= '0' && c <= '9') return 1 + (c - '0');
    if (c >= 'A' && c <= 'Z') return 11 + (c - 'A');
    switch (c) {
        case '-': return 37; case '.': return 38; case ':': return 39; case '%': return 40;
        case '/': return 41; case '>': return 42; case '<': return 43; case '!': return 44;
        case '+': return 45; case 'x': return 46;
        case '\'': return 47; case ',': return 48; case '=': return 49; case '?': return 50;
        case '(': return 51; case ')': return 52; case '#': return 53; case '*': return 54;
        default:  return 0;
    }
}

// ---- ABI v2 game-surface imports (permission "gfx"). Draw ops run on the worker and touch only
// buf[draw_idx]; coordinates are clamped so a wild guest value can never write out of the buffer.
bool gfx_perm(wasm_exec_env_t env) {
    RunReq *r = req_of(env);
    return r && (r->perms & NV_WPERM_GFX) && s_gfx.open;
}

int32_t nvi_gfx_width(wasm_exec_env_t env)  { return gfx_perm(env) ? s_gfx.w : 0; }
int32_t nvi_gfx_height(wasm_exec_env_t env) { return gfx_perm(env) ? s_gfx.h : 0; }

void nvi_gfx_clear(wasm_exec_env_t env, int32_t color) {
    if (!gfx_perm(env)) return;
    mark_dirty(0, 0, s_gfx.w, s_gfx.h);
    uint16_t c = (uint16_t)color;
    uint16_t *b = gfx_dst();
    const int n = s_gfx.w * s_gfx.h;
    for (int i = 0; i < n; i++) b[i] = c;
}
void nvi_gfx_rect(wasm_exec_env_t env, int32_t x, int32_t y, int32_t w, int32_t h, int32_t color) {
    if (!gfx_perm(env)) return;
    s_gfx.dirty = true;
    mark_dirty(x, y, w, h);
    uint16_t c = (uint16_t)color;
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w, y1 = y + h;
    if (x1 > s_gfx.w) x1 = s_gfx.w;
    if (y1 > s_gfx.h) y1 = s_gfx.h;
    for (int yy = y0; yy < y1; yy++) {
        uint16_t *row = &s_gfx.buf[s_gfx.draw_idx][yy * s_gfx.w];
        for (int xx = x0; xx < x1; xx++) row[xx] = c;
    }
}
void nvi_gfx_circle(wasm_exec_env_t env, int32_t cx, int32_t cy, int32_t r, int32_t color) {
    if (!gfx_perm(env) || r <= 0) return;
    s_gfx.dirty = true;
    int rmax = s_gfx.w + s_gfx.h;
    if (r > rmax) r = rmax;   // cap hostile r: keeps r*r in int range, bounds the loop (off-screen anyway)
    mark_dirty(cx - r, cy - r, 2 * r + 1, 2 * r + 1);
    uint16_t c = (uint16_t)color;
    for (int dy = -r; dy <= r; dy++) {
        int yy = cy + dy;
        if ((unsigned)yy >= (unsigned)s_gfx.h) continue;
        int dx = (int)sqrtf((float)(r * r - dy * dy));
        int x0 = cx - dx, x1 = cx + dx;
        if (x0 < 0) x0 = 0;
        if (x1 >= s_gfx.w) x1 = s_gfx.w - 1;
        uint16_t *row = &s_gfx.buf[s_gfx.draw_idx][yy * s_gfx.w];
        for (int xx = x0; xx <= x1; xx++) row[xx] = c;
    }
}
void nvi_gfx_line(wasm_exec_env_t env, int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t color) {
    if (!gfx_perm(env)) return;
    // Clamp guest ints to a sane range BEFORE Bresenham: abs(INT_MIN) is UB and with dx=dy=INT_MIN
    // the error term never lets y advance -> a native loop the wedge watchdog cannot interrupt
    // (native code sits outside the opcode meter and the terminate flag). Anything beyond +-4096
    // is off a 1024x600 canvas anyway.
    auto cl = [](int32_t v) { return v < -4096 ? -4096 : (v > 4096 ? 4096 : v); };
    x0 = cl(x0); y0 = cl(y0); x1 = cl(x1); y1 = cl(y1);
    s_gfx.dirty = true;
    mark_dirty(x0 < x1 ? x0 : x1, y0 < y1 ? y0 : y1, abs(x1 - x0) + 2, abs(y1 - y0) + 1);
    uint16_t c = (uint16_t)color;
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        gfx_px(x0, y0, c); gfx_px(x0 + 1, y0, c);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}
// Filled triangle, scanline rasterized natively — one host call instead of the guest issuing dozens
// of gfx_rect rows, which crushed WASM->native call overhead for icon/starfield art.
static inline void tri_edge_native(int ax, int ay, int bx, int by, int y, int *lo, int *hi) {
    if (ay == by) return;
    if (ay > by) { int t = ax; ax = bx; bx = t; t = ay; ay = by; by = t; }
    if (y < ay || y > by) return;
    int x = ax + (bx - ax) * (y - ay) / (by - ay);
    if (x < *lo) *lo = x;
    if (x > *hi) *hi = x;
}
void nvi_gfx_tri(wasm_exec_env_t env, int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                 int32_t x2, int32_t y2, int32_t color) {
    if (!gfx_perm(env)) return;
    s_gfx.dirty = true;
    { int lox = x0 < x1 ? x0 : x1; if (x2 < lox) lox = x2; int loy = y0 < y1 ? y0 : y1; if (y2 < loy) loy = y2;
      int hix = x0 > x1 ? x0 : x1; if (x2 > hix) hix = x2; int hiy = y0 > y1 ? y0 : y1; if (y2 > hiy) hiy = y2;
      mark_dirty(lox, loy, hix - lox + 1, hiy - loy + 1); }
    uint16_t c = (uint16_t)color;
    int miny = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
    int maxy = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);
    if (miny < 0) miny = 0;
    if (maxy >= s_gfx.h) maxy = s_gfx.h - 1;
    for (int y = miny; y <= maxy; y++) {
        int lo = 0x7fffffff, hi = -0x7fffffff;
        tri_edge_native(x0, y0, x1, y1, y, &lo, &hi);
        tri_edge_native(x1, y1, x2, y2, y, &lo, &hi);
        tri_edge_native(x2, y2, x0, y0, y, &lo, &hi);
        if (hi < lo) continue;
        if (lo < 0) lo = 0;
        if (hi >= s_gfx.w) hi = s_gfx.w - 1;
        uint16_t *row = &s_gfx.buf[s_gfx.draw_idx][y * s_gfx.w];
        for (int x = lo; x <= hi; x++) row[x] = c;
    }
}
// gfx_image: blit a named RGB565 asset from the running app's own SD folder, scaled to w×h with a
// magenta (0xF81F) color-key for transparency. Assets live at /sdcard/apps/<id>/img/<name>.565
// (u16 w, u16 h header + pixels; see tools/build_abc_assets.py). Loaded once into a small PSRAM
// cache reused across runs — the guest can't read the SD itself (no fs permission), so real image
// art goes through here instead of dozens of primitive draw calls.
struct ImgCache { char name[24]; uint16_t *px; int w, h; };
NV_PSRAM_BSS static int s_colmap[1024];   // source column per destination column (gfx_image, gfx_sprite)
// Clip a guest span [pos, pos + len) to [0, lim) in 64-bit: x = INT_MIN made `-x` overflow, and
// x near INT_MAX wrapped `x + w` below the canvas edge, so the loops ran over offsets far outside
// the canvas (and s_colmap). The on-canvas part as offsets [*a, *b) of the span; false when none.
inline bool clip_span(int64_t pos, int64_t len, int lim, int *a, int *b) {
    const int64_t lo = pos < 0 ? -pos : 0, hi = pos + len > lim ? lim - pos : len;
    if (lo >= hi) return false;
    *a = (int)lo; *b = (int)hi;
    return true;
}
// 128, not 48: abc123 alone shows >100 distinct icons; a smaller cache round-robin-evicts and
// re-reads from SD mid-frame (blocking the render loop). ~128 KB PSRAM worst case — cheap.
#define IMG_CAP 128
NV_PSRAM_BSS static ImgCache s_img[IMG_CAP];   // 4.6 KB table: worker/LVGL context only
static int      s_img_n = 0;
static int      s_img_next = 0;   // round-robin eviction cursor
// Byte budget on top of the entry cap: entries are up to 512x512x2 = 512 KB each, so 128 of them
// could pin 64 MB of PSRAM (the "~128 KB worst case" note was off by ~500x). Over budget -> flush.
static size_t   s_img_bytes = 0;
constexpr size_t kImgBudget = 5u * 1024 * 1024;   // a game's menus + HUD fonts + its 3D textures (1.2.70: 2 MB thrashed)

// Drop every cached asset. Called on collect (the cache is keyed by name only, so entries MUST NOT
// outlive the app that loaded them — two apps shipping the same asset name would bleed pixels into
// each other) and by the broker reclaim below. Caller holds s_exec.lock or the worker is quiesced.
static size_t img_cache_flush(void) {
    size_t freed = 0;
    for (int i = 0; i < s_img_n; i++) {
        if (!s_img[i].px) continue;
        freed += (size_t)s_img[i].w * s_img[i].h * 2;
        heap_caps_free(s_img[i].px);
        s_img[i].px = nullptr;
        s_img[i].name[0] = 0;
    }
    s_img_n = 0;
    s_img_next = 0;
    s_img_bytes = 0;
    return freed;
}

static bool leaf_ok(const char *n);   // below
bool id_valid(const char *id);            // manifest section

// Where a named asset lives. "name" is in the running app's own folder; "lib:name" in the folder of
// a package the app declares in its manifest "requires" (a shared kit of textures, models, sounds)
// — any other package is off limits. Both parts are validated, so a guest string can never walk
// out of /sdcard/apps/<id>/<sub>/. False when the name is not acceptable.
static bool asset_path(const char *name, const char *sub, const char *ext, char *out, size_t n) {
    if (!name) return false;
    char owner[32];
    const char *leaf = name, *colon = strchr(name, ':');
    if (colon) {
        const size_t len = (size_t)(colon - name);
        if (len == 0 || len >= sizeof owner) return false;
        memcpy(owner, name, len);
        owner[len] = '\0';
        if (!id_valid(owner)) return false;
        bool declared = false;
        for (int i = 0; i < s_exec.app.n_deps && !declared; i++)
            declared = !strcmp(s_exec.app.deps[i].id, owner);
        if (!declared) return false;
        leaf = colon + 1;
    } else {
        snprintf(owner, sizeof owner, "%s", s_exec.app.id);
    }
    if (!leaf_ok(leaf)) return false;
    return snprintf(out, n, "/sdcard/apps/%s/%s/%s.%s", owner, sub, leaf, ext) < (int)n;
}

static ImgCache *img_get(const char *name) {
    for (int i = 0; i < s_img_n; i++) if (!strcmp(s_img[i].name, name)) return &s_img[i];
    char path[160];
    if (!asset_path(name, "img", "565", path, sizeof path)) return nullptr;
    FILE *f = fopen(path, "rb");
    if (!f) return nullptr;
    uint16_t hdr[2];
    if (fread(hdr, 2, 2, f) != 2) { fclose(f); return nullptr; }
    int w = hdr[0], h = hdr[1];
    if (w <= 0 || h <= 0 || w > 512 || h > 512) { fclose(f); return nullptr; }
    size_t n = (size_t)w * h;
    if (s_img_bytes + n * 2 > kImgBudget) img_cache_flush();   // over budget: start over (entries are per-app anyway)
    uint16_t *px = (uint16_t *)heap_caps_malloc(n * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!px) { fclose(f); return nullptr; }
    if (fread(px, 2, n, f) != n) { heap_caps_free(px); fclose(f); return nullptr; }
    fclose(f);
    ImgCache *c;
    if (s_img_n < IMG_CAP) {
        c = &s_img[s_img_n++];
    } else {                                    // full: evict round-robin so any object count works
        c = &s_img[s_img_next];
        s_img_next = (s_img_next + 1) % IMG_CAP;
        if (c->px) { s_img_bytes -= (size_t)c->w * c->h * 2; heap_caps_free(c->px); }
    }
    snprintf(c->name, sizeof c->name, "%s", name);
    c->px = px; c->w = w; c->h = h;
    s_img_bytes += n * 2;
    return c;
}
void nvi_gfx_image(wasm_exec_env_t env, const char *name, int32_t x, int32_t y, int32_t w, int32_t h) {
    if (!gfx_perm(env) || !name || w <= 0 || h <= 0) return;
    ImgCache *c = img_get(name);
    if (!c) return;
    s_gfx.dirty = true;
    mark_dirty(x, y, w, h);
    const uint16_t KEY = 0xF81F;
    if (w > 1024) w = 1024;
    if (h > 4096) h = 4096;   // guest ints bound the loops below: h=INT_MAX was 2^31 native iterations
    // Only the part that lands on the canvas: O(canvas) whatever x/y/w/h the guest passes.
    int dx0, dx1, dy0, dy1;
    if (!clip_span(x, w, s_gfx.w, &dx0, &dx1) || !clip_span(y, h, s_gfx.h, &dy0, &dy1)) return;
    uint16_t *const dst = s_gfx.buf[s_gfx.draw_idx];
    if (w == c->w && h == c->h) {                 // 1:1 (the common case): no column map
        for (int dy = dy0; dy < dy1; dy++) {
            const uint16_t *srow = &c->px[dy * c->w];
            uint16_t *drow = &dst[(y + dy) * s_gfx.w];
            for (int dx = dx0; dx < dx1; dx++) { const uint16_t p = srow[dx]; if (p != KEY) drow[x + dx] = p; }
        }
        return;
    }
    // Precompute the source column for every destination column once (was a divide per pixel).
    int *const sxmap = s_colmap;
    for (int dx = dx0; dx < dx1; dx++) sxmap[dx] = (dx * c->w) / w;
    for (int dy = dy0; dy < dy1; dy++) {
        const uint16_t *srow = &c->px[((dy * c->h) / h) * c->w];
        uint16_t *drow = &dst[(y + dy) * s_gfx.w];
        for (int dx = dx0; dx < dx1; dx++) {
            const uint16_t p = srow[sxmap[dx]];
            if (p != KEY) drow[x + dx] = p;
        }
    }
}
// ABI v15: one cell of an asset image — a sprite sheet, a bitmap-font atlas, a 9-slice panel — drawn
// scaled to w×h at (x,y), magenta-keyed like gfx_image. One asset (one cache entry, one SD read)
// carries a whole set of glyphs or icons, and a glyph costs one call. Source rect clipped to the image.
// tint (RGB565) multiplies every texel channel by channel: 0xFFFF draws the art as it is, a white
// font atlas with a black outline comes out in any colour with its outline intact.
void nvi_gfx_sprite(wasm_exec_env_t env, const char *name, int32_t sx, int32_t sy, int32_t sw, int32_t sh,
                    int32_t x, int32_t y, int32_t w, int32_t h, int32_t tint) {
    if (!gfx_perm(env) || !name || w <= 0 || h <= 0 || sw <= 0 || sh <= 0) return;
    ImgCache *c = img_get(name);
    if (!c) return;
    if (sx < 0 || sy < 0 || sx >= c->w || sy >= c->h) return;
    if (sw > c->w - sx) sw = c->w - sx;
    if (sh > c->h - sy) sh = c->h - sy;
    if (w > 1024) w = 1024;
    if (h > 1024) h = 1024;
    s_gfx.dirty = true;
    mark_dirty(x, y, w, h);
    const uint16_t KEY = 0xF81F;
    int *const smap = s_colmap;                         // shared with gfx_image (same thread)
    int dx0, dx1, dy0, dy1;
    if (!clip_span(x, w, s_gfx.w, &dx0, &dx1) || !clip_span(y, h, s_gfx.h, &dy0, &dy1)) return;
    for (int dx = dx0; dx < dx1; dx++) smap[dx] = sx + dx * sw / w;
    uint16_t *dst = s_gfx.buf[s_gfx.draw_idx];
    const uint32_t t = (uint32_t)tint & 0xFFFF;
    const uint32_t tr = (t >> 11) + 1, tg = ((t >> 5) & 63) + 1, tb = (t & 31) + 1;   // x/32, x/64, x/32
    for (int dy = dy0; dy < dy1; dy++) {
        const uint16_t *srow = &c->px[(sy + dy * sh / h) * c->w];
        uint16_t *drow = &dst[(y + dy) * s_gfx.w];
        if (t == 0xFFFF) {
            for (int dx = dx0; dx < dx1; dx++) { const uint16_t p = srow[smap[dx]]; if (p != KEY) drow[x + dx] = p; }
        } else {
            for (int dx = dx0; dx < dx1; dx++) {
                const uint16_t p = srow[smap[dx]];
                if (p == KEY) continue;
                drow[x + dx] = (uint16_t)(((((p >> 11) * tr) >> 5) << 11) | (((((p >> 5) & 63) * tg) >> 6) << 5) | (((p & 31) * tb) >> 5));
            }
        }
    }
}

// ABI v15: a filled rectangle with rounded corners (radius r, 0 = square), a vertical gradient from
// c_top to c_bottom, and opacity alpha (255 opaque .. 0 invisible): the panels, buttons, bars and
// translucent HUD plates a game UI is made of, in one call instead of dozens of rects.
void nvi_gfx_panel(wasm_exec_env_t env, int32_t x, int32_t y, int32_t w, int32_t h, int32_t r,
                   int32_t c_top, int32_t c_bottom, int32_t alpha) {
    if (!gfx_perm(env) || w <= 0 || h <= 0 || alpha <= 0) return;
    if (w > 4096) w = 4096;
    if (h > 4096) h = 4096;
    if (r < 0) r = 0;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (alpha > 255) alpha = 255;
    s_gfx.dirty = true;
    mark_dirty(x, y, w, h);
    const uint32_t a5 = (uint32_t)(alpha + 4) >> 3;   // 0..32
    const uint32_t t32 = ((uint32_t)(c_top & 0xFFFF) | ((uint32_t)(c_top & 0xFFFF) << 16)) & 0x07E0F81Fu;
    const uint32_t b32 = ((uint32_t)(c_bottom & 0xFFFF) | ((uint32_t)(c_bottom & 0xFFFF) << 16)) & 0x07E0F81Fu;
    uint16_t *buf = s_gfx.buf[s_gfx.draw_idx];
    for (int j = 0; j < h; j++) {
        const int yy = y + j;
        if ((unsigned)yy >= (unsigned)s_gfx.h) continue;
        int inset = 0;                                  // corner: the row starts further in
        if (r > 0 && (j < r || j >= h - r)) {
            const float dy = (j < r ? (float)(r - j) : (float)(j - (h - 1 - r))) - 0.5f;
            const float d = (float)r * r - dy * dy;
            inset = r - (int)(d > 0 ? sqrtf(d) + 0.5f : 0);
        }
        const uint32_t k5 = h > 1 ? (uint32_t)(j * 32 / (h - 1)) : 0;
        const uint32_t c32 = ((t32 * (32 - k5) + b32 * k5) >> 5) & 0x07E0F81Fu;
        const uint16_t c = (uint16_t)(c32 | (c32 >> 16));
        int xa = x + inset, xb = x + w - inset;
        if (xa < 0) xa = 0;
        if (xb > s_gfx.w) xb = s_gfx.w;
        uint16_t *row = buf + yy * s_gfx.w;
        if (a5 >= 32) {
            for (int xx = xa; xx < xb; xx++) row[xx] = c;
        } else {
            const uint32_t ca = c32 * a5;
            for (int xx = xa; xx < xb; xx++) {
                const uint32_t d = (row[xx] | ((uint32_t)row[xx] << 16)) & 0x07E0F81Fu;
                const uint32_t o = ((d * (32 - a5) + ca) >> 5) & 0x07E0F81Fu;
                row[xx] = (uint16_t)(o | (o >> 16));
            }
        }
    }
}

// Copy an RGB565 image (guest memory, WAMR-validated ptr+len) onto the canvas at (x,y), clipped.
void nvi_gfx_blit(wasm_exec_env_t env, void *ptr, uint32_t len, int32_t x, int32_t y,
                  int32_t w, int32_t h) {
    if (!gfx_perm(env) || !ptr || w <= 0 || h <= 0) return;
    mark_dirty(x, y, w, h);
    // Validate in 64-bit: `w*h*2` in signed int overflows (w=h=40000 wraps negative -> passes the
    // old check) and the blit then reads far past the WAMR-validated `len` bytes (OOB read / escape).
    if ((int64_t)w * h * 2 > (int64_t)len) return;   // guest lied about the size -> refuse
    s_gfx.dirty = true;
    const uint16_t *src = (const uint16_t *)ptr;
    // Clip to the canvas in 64-bit up front (x/y are hostile too — INT_MIN would break `-y`). Source
    // stride stays = w, so only the on-screen sub-rectangle is copied. Every index below is provably
    // in range: rows land in [0,s_gfx.h), cols in [0,s_gfx.w), src offset < w*h <= len/2.
    int64_t W = w, H = h, X = x, Y = y, GW = s_gfx.w, GH = s_gfx.h;
    int64_t r0 = Y < 0 ? -Y : 0, r1 = (Y + H > GH) ? GH - Y : H;
    int64_t c0 = X < 0 ? -X : 0, c1 = (X + W > GW) ? GW - X : W;
    // One memcpy per row: the per-pixel loop moved ~30 MB/s (38 ms for a 1024x540 band), the
    // whole frame budget of an app that scrolls a full-width page.
    if (c1 <= c0) return;
    for (int64_t r = r0; r < r1; r++) {
        uint16_t *drow = &s_gfx.buf[s_gfx.draw_idx][(Y + r) * GW];
        const uint16_t *srow = &src[r * W];
        memcpy(drow + X + c0, srow + c0, (size_t)(c1 - c0) * sizeof(uint16_t));
    }
}
// Fill a destructible height field in ONE call: `tops` = int16 surface-y per column (guest mem,
// validated). Column x0+i is filled from tops[i] to ybot — a grass cap (cgrass) then dirt (cdirt).
// Saves a game from issuing ~1 draw call per terrain column each frame.
void nvi_gfx_terrain(wasm_exec_env_t env, void *ptr, uint32_t len, int32_t x0, int32_t ybot,
                     int32_t cgrass, int32_t cdirt) {
    if (!gfx_perm(env) || !ptr) return;
    s_gfx.dirty = true;
    mark_dirty(x0, 0, (int)(len / 2), ybot);
    const int16_t *tops = (const int16_t *)ptr;
    const int n = (int)(len / 2);
    uint16_t g = (uint16_t)cgrass, d = (uint16_t)cdirt;
    if (ybot > s_gfx.h) ybot = s_gfx.h;
    for (int i = 0; i < n; i++) {
        int x = x0 + i;
        if ((unsigned)x >= (unsigned)s_gfx.w) continue;
        int top = tops[i];
        if (top < 0) top = 0;
        uint16_t *col = &s_gfx.buf[s_gfx.draw_idx][x];
        for (int y = top; y < ybot; y++) col[y * s_gfx.w] = (y < top + 3) ? g : d;
    }
}
void nvi_gfx_tone(wasm_exec_env_t env, int32_t freq, int32_t ms) {
    if (!gfx_perm(env)) return;
    nv_audio_tone(freq, ms);
}
// Draw a string with the built-in 5x7 font, magnified by `scale`. Advance = 6*scale px/char.
void nvi_gfx_text(wasm_exec_env_t env, int32_t x, int32_t y, const char *s, int32_t color, int32_t scale) {
    if (!gfx_perm(env) || !s) return;
    s_gfx.dirty = true;
    if (scale < 1) scale = 1;
    if (scale > 16) scale = 16;   // guest int: scale=10^6 was 10^12 gfx_px calls in native code (unstoppable)
    const int adv = 6 * scale;
    mark_dirty(x, y, (int64_t)strlen(s) * adv, 7 * scale);
    if (y >= s_gfx.h || (int64_t)y + 7 * scale <= 0) return;
    uint16_t c = (uint16_t)color;
    // Only glyphs that reach the canvas are drawn, and the walk stops at its right edge: the string
    // length is the guest's (up to its whole linear memory), the pixel work must stay O(canvas).
    int64_t cx = x;
    for (const char *p = s; *p && cx < s_gfx.w; p++, cx += adv) {
        if (cx + adv <= 0) continue;
        const uint8_t *gl = FONT5x7[font_glyph(*p)];
        for (int row = 0; row < 7; row++) {
            uint8_t bits = gl[row];
            for (int col = 0; col < 5; col++) {
                if (!(bits & (1 << (4 - col)))) continue;
                for (int dy = 0; dy < scale; dy++)
                    for (int dx = 0; dx < scale; dx++)
                        gfx_px((int)cx + col * scale + dx, y + row * scale + dy, c);
            }
        }
    }
}
// ABI v4: width in px that nvi_gfx_text would advance for `s` at `scale` (6*scale per char). Lets
// apps center/right-align text without hard-coding the font metric.
int32_t nvi_gfx_text_width(wasm_exec_env_t env, const char *s, int32_t scale) {
    if (!gfx_perm(env) || !s) return 0;
    if (scale < 1) scale = 1;
    return (int32_t)strlen(s) * 6 * scale;
}
// ABI v4: request a panel backlight level (0..100%). Gated on gfx. The WORKER must not touch LEDC
// (peripheral access belongs to the UI thread — cross-thread here is a deadlock risk during abort),
// so it only records the request; the UI drains it via nv_wasm_gfx_take_backlight() and restores the
// user's saved brightness on teardown.
void nvi_backlight(wasm_exec_env_t env, int32_t level) {
    if (!gfx_perm(env)) return;
    if (level < 0) level = 0; else if (level > 100) level = 100;
    pthread_mutex_lock(&s_exec.lock);
    s_gfx.bl_pending = level;
    pthread_mutex_unlock(&s_exec.lock);
}
int32_t nvi_gfx_input(wasm_exec_env_t env) {
    if (!gfx_perm(env)) return 0;
    pthread_mutex_lock(&s_exec.lock);
    int32_t v = ((s_gfx.in_state & 0x3) << 24) |
                ((s_gfx.in_y & 0xFFF) << 12) | (s_gfx.in_x & 0xFFF);
    pthread_mutex_unlock(&s_exec.lock);
    return v;
}
// Multi-touch (ABI v3): number of fingers currently down (0..5). The full set is pushed each frame
// by the UI from the raw GT911 cache (nv_wasm_gfx_set_multi). FALLBACK: when the hardware cache is
// empty, the single LVGL pointer (in_x/in_y/in_state) is reported as one finger — so a synthetic tap
// (/api/ui/tap remote test) or an HID mouse/trackpad still drive a multi-touch-only app as one point.
int32_t nvi_gfx_touch_count(wasm_exec_env_t env) {
    if (!gfx_perm(env)) return 0;
    pthread_mutex_lock(&s_exec.lock);
    int32_t n = s_gfx.mt_cnt;
    if (n == 0 && (s_gfx.in_state & 0x3)) n = 1;
    pthread_mutex_unlock(&s_exec.lock);
    return n;
}
// One finger by index: packs (valid<<24) | (y<<12) | x in canvas pixels. valid=0 (whole word 0)
// when idx is out of range — the guest stops iterating there. Same single-pointer fallback as above.
int32_t nvi_gfx_touch_point(wasm_exec_env_t env, int32_t idx) {
    if (!gfx_perm(env)) return 0;
    pthread_mutex_lock(&s_exec.lock);
    int32_t v = 0;
    if (s_gfx.mt_cnt > 0) {
        if (idx >= 0 && idx < s_gfx.mt_cnt)
            v = (1 << 24) | ((s_gfx.mt_y[idx] & 0xFFF) << 12) | (s_gfx.mt_x[idx] & 0xFFF);
    } else if (idx == 0 && (s_gfx.in_state & 0x3)) {
        v = (1 << 24) | ((s_gfx.in_y & 0xFFF) << 12) | (s_gfx.in_x & 0xFFF);
    }
    pthread_mutex_unlock(&s_exec.lock);
    return v;
}
// Pending OS back-gesture requests since the last call (the game handles its own back-stack,
// exiting only when it's at its own root). Cleared on read.
int32_t nvi_gfx_back(wasm_exec_env_t env) {
    if (!gfx_perm(env)) return 0;
    pthread_mutex_lock(&s_exec.lock);
    int v = s_gfx.back_req; s_gfx.back_req = 0;
    pthread_mutex_unlock(&s_exec.lock);
    return v;
}
// Publish the just-drawn frame and block until the UI has shown it (frame pacing). Returns 0 when
// the OS wants the app to exit — the guest's loop condition, its cooperative stop point.
int32_t nvi_gfx_present(wasm_exec_env_t env) {
    RunReq *r = req_of(env);
    if (!r || !r->ex || !(r->perms & NV_WPERM_GFX) || !s_gfx.open) return 0;
    Exec *ex = r->ex;
    s_gfx.present_seq++;   // heartbeat for the UI-side wedge watchdog (u32 store: no torn read)
    // Nothing drawn since the last present (games skip their draw pass on static screens): don't
    // republish — the UI would otherwise recomposite the full 1024×600 canvas at 60 fps forever,
    // starving the LVGL draw units. Keep the loop paced at ~60 Hz for input polling.
    if (!s_gfx.dirty) {
        pthread_mutex_lock(&ex->lock);
        bool stop_clean = s_gfx.want_stop || ex->abort_req;
        pthread_mutex_unlock(&ex->lock);
        if (stop_clean) return 0;
        vTaskDelay(pdMS_TO_TICKS(16));
        return 1;
    }
    s_gfx.dirty = false;
    pthread_mutex_lock(&ex->lock);
    s_gfx.ready_idx   = s_gfx.draw_idx;
    // Hand the UI the region to re-blit. persist mode: the accumulated dirty bbox (partial blit).
    // legacy mode: whole canvas (dx stays empty since mark_dirty is a no-op when !persist).
    if (s_gfx.persist && s_gfx.dx1 > s_gfx.dx0) {
        s_gfx.pdx0 = s_gfx.dx0; s_gfx.pdy0 = s_gfx.dy0; s_gfx.pdx1 = s_gfx.dx1; s_gfx.pdy1 = s_gfx.dy1;
    } else {
        s_gfx.pdx0 = 0; s_gfx.pdy0 = 0; s_gfx.pdx1 = s_gfx.w; s_gfx.pdy1 = s_gfx.h;
    }
    s_gfx.frame_ready = true;
    const uint32_t mine = ++s_gfx.pub_seq;
    const bool async = s_gfx.async_ok && !s_gfx.persist;
    bool stop = s_gfx.want_stop || ex->abort_req;
    pthread_mutex_unlock(&ex->lock);
    s_gfx.dx0 = 1; s_gfx.dy0 = 1; s_gfx.dx1 = 0; s_gfx.dy1 = 0;   // start a fresh dirty accumulation
    if (async) {
        // The next frame goes into the other buffer, which holds frame mine-1: wait (if at all) only
        // until the UI is done blitting that one. At most one frame waits to be shown, so a fast game
        // is still paced by the display.
        s_gfx.draw_idx ^= 1;
        while (!stop) {
            pthread_mutex_lock(&ex->lock);
            const bool free_buf = s_gfx.done_seq + 1 >= mine || !s_gfx.async_ok;
            stop = s_gfx.want_stop || ex->abort_req;
            pthread_mutex_unlock(&ex->lock);
            if (free_buf) break;
            vTaskDelay(1);
        }
        return stop ? 0 : 1;
    }
    while (!stop) {
        vTaskDelay(1);
        pthread_mutex_lock(&ex->lock);
        const bool rdy = s_gfx.frame_ready;
        stop = s_gfx.want_stop || ex->abort_req;
        pthread_mutex_unlock(&ex->lock);
        if (!rdy) break;   // UI consumed the frame
    }
    if (!s_gfx.persist) s_gfx.draw_idx ^= 1;   // legacy double-buffers; persist stays on one buffer
    return stop ? 0 : 1;
}

// Persistence: a game saves/loads a small blob in its own SD folder (/sdcard/apps/<id>/<name>).
// Lets games keep high scores, collectibles and progress across runs (the guest can't touch the SD
// itself). Gated on the gfx permission (games); name is sanitized, size capped at 8 KB.
// A plain file name: [A-Za-z0-9_.], no "..". Asset names (an extension is appended) need no more.
static bool leaf_ok(const char *n) {
    if (!n || !n[0] || strstr(n, "..")) return false;
    for (const char *p = n; *p; p++) {
        char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.'))
            return false;
    }
    return true;
}
static bool save_name_ok(const char *n) {
    if (!leaf_ok(n)) return false;
    // FatFs drops trailing dots and spaces ("app.aot." opens app.aot), so the names below compare
    // only if no name may end in one (ENGINEERING_RULES §6).
    const size_t len = strlen(n);
    if (n[len - 1] == '.') return false;
    // The app's own install files are off limits: a gfx-only game could rewrite its manifest and
    // grant itself "net" (or a bigger ram_budget) for the next launch.
    // app.aot above all: it is native code, so writing it would escape the WASM sandbox for good.
    static const char *const kInstalled[] = {"manifest.json", "app.wasm", "app.aot", "app.lpk",
                                             "icon.argb", "icon.z", "category", "origin", "package.sig"};
    for (const char *f : kInstalled)
        if (!strcasecmp(n, f)) return false;
    return len <= 4 || strcasecmp(n + len - 4, ".tmp") != 0;   // install staging files
}
int32_t nvi_save(wasm_exec_env_t env, const char *name, void *ptr, uint32_t len) {
    RunReq *r = req_of(env);
    if (!r || !(r->perms & NV_WPERM_GFX) || !save_name_ok(name) || !ptr || len == 0 || len > 8192) return 0;
    char path[160];
    snprintf(path, sizeof path, "/sdcard/apps/%s/%s", s_exec.app.id, name);
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    size_t n = fwrite(ptr, 1, len, f);
    fclose(f);
    return (n == len) ? 1 : 0;
}
// Sound effects: play a WAV (48kHz mono 16-bit; polyphony baked into the sample) from the app's own
// SD folder /sdcard/apps/<id>/snd/<name>.wav. A dedicated task streams it to the audio codec via the
// PCM path, so the guest never blocks. Richer than the mono gfx_tone beeps.
bool s_app_pcm = false;       // exec worker only: the app holds its own raw stream (ABI v10)
QueueHandle_t s_snd_q = nullptr;
void snd_task(void *) {
    char path[128];
    NV_PSRAM_BSS static int16_t buf[1024];   // fread target, memcpy'd into the PSRAM ring: no DMA
    for (;;) {
        if (xQueueReceive(s_snd_q, path, portMAX_DELAY) != pdTRUE) continue;
        FILE *f = fopen(path, "rb");
        if (!f) continue;
        // Parse the fmt chunk instead of assuming the canonical 44-byte 48 kHz/mono header:
        // editor exports insert LIST/fact chunks and ship other rates — the blind skip played
        // those as wrong-pitch noise. PCM 16-bit only; anything else is skipped in silence.
        uint8_t riff[12];
        uint32_t rate = 0; uint16_t ch = 0, bits = 0; bool pcm_ok = false;
        if (fread(riff, 1, 12, f) == 12 && !memcmp(riff, "RIFF", 4) && !memcmp(riff + 8, "WAVE", 4)) {
            for (;;) {
                uint8_t ck[8];
                if (fread(ck, 1, 8, f) != 8) break;
                const uint32_t sz = ck[4] | (ck[5] << 8) | (ck[6] << 16) | ((uint32_t)ck[7] << 24);
                if (!memcmp(ck, "fmt ", 4)) {
                    uint8_t fm[16];
                    if (sz < 16 || fread(fm, 1, 16, f) != 16) break;
                    const uint16_t afmt = fm[0] | (fm[1] << 8);
                    ch   = fm[2] | (fm[3] << 8);
                    rate = fm[4] | (fm[5] << 8) | (fm[6] << 16) | ((uint32_t)fm[7] << 24);
                    bits = fm[14] | (fm[15] << 8);
                    if (afmt != 1) break;                      // PCM only
                    if (sz > 16) fseek(f, (long)(sz - 16 + (sz & 1)), SEEK_CUR);
                } else if (!memcmp(ck, "data", 4)) {           // file now positioned at the samples
                    pcm_ok = ch >= 1 && ch <= 2 && bits == 16 && rate >= 8000 && rate <= 48000;
                    break;
                } else {
                    fseek(f, (long)(sz + (sz & 1)), SEEK_CUR); // chunks are word-padded
                }
            }
        }
        if (!pcm_ok) { fclose(f); continue; }
        if (!nv_audio_pcm_begin_as((int)rate, ch, bits, NV_PCM_SFX)) { fclose(f); continue; }
        size_t n;
        // Tagged NV_PCM_SFX: if the voice engine preempts (pcm_write returns <0), stop at once so
        // the spoken word never plays over the jingle.
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) { if (nv_audio_pcm_write(buf, n) < 0) break; }
        nv_audio_pcm_end();
        fclose(f);
    }
}
void nvi_sound(wasm_exec_env_t env, const char *name) {
    RunReq *r = req_of(env);
    if (!r || !(r->perms & NV_WPERM_GFX)) return;
    // Sound-effect player: a task drains a small queue of WAV paths and streams them to the codec.
    // Started by the first nv.sound (WASM worker only, one app at a time), not at boot.
    // PSRAM stack (it only reads the SD and writes audio - no internal-flash access).
    if (!s_snd_q) {
        s_snd_q = xQueueCreate(2, 128);   // set before the task starts: snd_task reads it at once
        if (!s_snd_q) return;
        if (xTaskCreateWithCaps(snd_task, "nvsnd", 4096, nullptr, 4, nullptr, MALLOC_CAP_SPIRAM) != pdPASS) {
            vQueueDelete(s_snd_q);
            s_snd_q = nullptr;
            return;
        }
    }
    char path[128];
    if (!asset_path(name, "snd", "wav", path, sizeof path)) return;   // own snd/ or "lib:name"
    // ABI v15: through the mixer (sounds overlap instead of cutting each other), unless the app
    // holds its own raw stream (then the old one-at-a-time player, as before).
    if (!s_app_pcm && nv_wsnd_play(path, 256, 256, 0) >= 0) return;
    xQueueSend(s_snd_q, path, 0);                      // drop if a sound is already queued
}
// ---- ABI v15: the game sound mixer (nv_wasm_snd.cpp) -------------------------------------------
// Voices of the app's own snd/<name>.wav: overlapping, looping, streamed (music), with volume and
// pitch. The mixer runs in its own task, so the sound never waits on the game's frame.
int32_t nvi_snd_play(wasm_exec_env_t env, const char *name, int32_t vol, int32_t pitch, int32_t flags) {
    RunReq *r = req_of(env);
    if (!r || !(r->perms & NV_WPERM_GFX) || s_app_pcm) return -1;
    char path[128];
    if (!asset_path(name, "snd", "wav", path, sizeof path)) return -1;
    return nv_wsnd_play(path, vol, pitch, flags & (NV_WSND_LOOP | NV_WSND_STREAM));
}
int32_t nvi_snd_preload(wasm_exec_env_t env, const char *name) {
    RunReq *r = req_of(env);
    if (!r || !(r->perms & NV_WPERM_GFX)) return -1;
    char path[128];
    if (!asset_path(name, "snd", "wav", path, sizeof path)) return -1;
    return nv_wsnd_preload(path);
}
void nvi_snd_set(wasm_exec_env_t env, int32_t h, int32_t vol, int32_t pitch) {
    RunReq *r = req_of(env);
    if (r && (r->perms & NV_WPERM_GFX)) nv_wsnd_set(h, vol, pitch);
}
void nvi_snd_stop(wasm_exec_env_t env, int32_t h, int32_t fade_ms) {
    RunReq *r = req_of(env);
    if (r && (r->perms & NV_WPERM_GFX)) nv_wsnd_stop(h, fade_ms);
}
void nvi_snd_master(wasm_exec_env_t env, int32_t vol) {
    RunReq *r = req_of(env);
    if (r && (r->perms & NV_WPERM_GFX)) nv_wsnd_master(vol);
}
// nv.speak: speak `text` via the OS offline voice (nv_tts) in `lang` ("it"/"en"/…; only installed
// packs play). Non-blocking. Any word/number the voice pack covers is spoken naturally.
void nvi_speak(wasm_exec_env_t env, const char *text, const char *lang) {
    RunReq *r = req_of(env);
    if (!r || !(r->perms & NV_WPERM_GFX) || !text) return;
    nv_tts_say(text, lang);
}
int32_t nvi_load(wasm_exec_env_t env, const char *name, void *ptr, uint32_t len) {
    RunReq *r = req_of(env);
    if (!r || !(r->perms & NV_WPERM_GFX) || !save_name_ok(name) || !ptr || len == 0 || len > 8192) return 0;
    char path[160];
    snprintf(path, sizeof path, "/sdcard/apps/%s/%s", s_exec.app.id, name);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t n = fread(ptr, 1, len, f);
    fclose(f);
    return (int32_t)n;
}

// ---- ABI v6: dirty-rect engine (permission "gfx") -----------------------------------------------
// Opt a game into persistent single-buffer mode: the OS keeps ONE buffer across frames (no swap, no
// auto-clear), every draw auto-tracks its bbox, and present() re-blits ONLY the changed region. A
// game keeps a background snapshot (bg_save) and erases moving sprites cheaply (bg_restore = copy the
// cached background back over their old position). Turns a full-screen repaint (~2 fps, PSRAM-bound)
// into a handful of small blits.
void nvi_gfx_persist(wasm_exec_env_t env, int32_t on) {
    if (!gfx_perm(env)) return;
    pthread_mutex_lock(&s_exec.lock);
    s_gfx.persist = (on != 0);
    if (s_gfx.persist) {
        s_gfx.draw_idx = 0; s_gfx.ready_idx = 0;   // single fixed buffer
        s_gfx.dx0 = 0; s_gfx.dy0 = 0; s_gfx.dx1 = s_gfx.w; s_gfx.dy1 = s_gfx.h;   // first frame: full
    }
    pthread_mutex_unlock(&s_exec.lock);
}
void nvi_gfx_bg_save(wasm_exec_env_t env) {
    if (!gfx_perm(env)) return;
    const int px = s_gfx.w * s_gfx.h;
    if (!s_gfx.bg || s_gfx.bg_cap < px) {
        if (s_gfx.bg) heap_caps_free(s_gfx.bg);
        s_gfx.bg = (uint16_t *)heap_caps_aligned_alloc(64, (size_t)px * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        s_gfx.bg_cap = s_gfx.bg ? px : 0;
    }
    if (s_gfx.bg) memcpy(s_gfx.bg, s_gfx.buf[s_gfx.draw_idx], (size_t)px * 2);
}
void nvi_gfx_bg_restore(wasm_exec_env_t env, int32_t x, int32_t y, int32_t w, int32_t h) {
    if (!gfx_perm(env) || !s_gfx.bg) return;
    int x1 = x + w, y1 = y + h;
    if (x < 0) x = 0; if (y < 0) y = 0;
    if (x1 > s_gfx.w) x1 = s_gfx.w; if (y1 > s_gfx.h) y1 = s_gfx.h;
    if (x >= x1 || y >= y1) return;
    uint16_t *dst = s_gfx.buf[s_gfx.draw_idx];
    for (int yy = y; yy < y1; yy++)
        memcpy(&dst[yy * s_gfx.w + x], &s_gfx.bg[yy * s_gfx.w + x], (size_t)(x1 - x) * 2);
    s_gfx.dirty = true;
    mark_dirty(x, y, x1 - x, y1 - y);
}

// ---- ABI v19: turned canvas (permission "gfx") ---------------------------------------------------
// A scaled canvas (manifest "canvas_scale") shown turned q quarter turns by the PPA as it is scaled to
// the panel, so an app can draw upright in portrait (q=1: a 1024x600 canvas becomes 600x1024, read with
// the device's left edge up, like the system's portrait mode) without turning pixels itself (~95 ms a
// frame from WASM, PSRAM-bound). An odd q swaps the canvas sides (same buffers: same pixel count);
// the canvas is cleared and wholly dirty afterwards, touch arrives in the turned canvas's pixels.
// Returns the turn now in effect, or -1: no gfx, not a scaled canvas (the 1:1 LVGL path can't turn),
// a WASM-4 cart, or Vertice already bound to the canvas size.
int32_t nvi_gfx_set_rotation(wasm_exec_env_t env, int32_t q) {
    if (!gfx_perm(env) || q < 0 || q > 3) return -1;
    if (s_exec.app.canvas_scale == NV_WASM_SCALE_NONE || s_exec.app.w4 || vx_is_open()) return -1;
    if (q == s_gfx.rot) return q;
    pthread_mutex_lock(&s_exec.lock);
    if ((q ^ s_gfx.rot) & 1) { const int t = s_gfx.w; s_gfx.w = s_gfx.h; s_gfx.h = t; }
    s_gfx.rot = q;
    s_gfx.in_x = s_gfx.in_y = s_gfx.in_state = 0;
    s_gfx.mt_cnt = 0;
    s_gfx.dx0 = 0; s_gfx.dy0 = 0; s_gfx.dx1 = s_gfx.w; s_gfx.dy1 = s_gfx.h;   // next frame: full
    pthread_mutex_unlock(&s_exec.lock);
    // Old pixels in the new shape are noise: start black (the UI may be reading the shown buffer —
    // the same size, so at worst one frame shows half-cleared).
    const size_t n = (size_t)s_gfx.w * s_gfx.h * 2;
    for (int i = 0; i < 2; i++) if (s_gfx.buf[i]) memset(s_gfx.buf[i], 0, n);
    s_gfx.dirty = true;
    return q;
}

// ---- ABI v5: UDP networking (permission "net") --------------------------------------------------
// A tiny non-blocking UDP surface so a WASM app (e.g. cross-device Nucleo Tanks over LAN) can talk to
// peers. One socket per run; IPs are opaque network-order tokens the app just echoes (from net_recv /
// net_ip / broadcast) — no address parsing needed. Gated on NV_WPERM_NET; the OS closes the socket on
// collect so a module can never leak one. Sockets run from the worker thread (lwip is thread-safe).
bool net_perm(wasm_exec_env_t env) { RunReq *r = req_of(env); return r && (r->perms & NV_WPERM_NET); }

int32_t nvi_net_open(wasm_exec_env_t env, int32_t port) {
    if (!net_perm(env)) return -1;
    if (s_exec.net_fd >= 0) { close(s_exec.net_fd); s_exec.net_fd = -1; }
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof on);
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    struct sockaddr_in a = {};
    a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port); a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0) { close(fd); return -1; }
    s_exec.net_fd = fd;
    return 0;
}
void nvi_net_close(wasm_exec_env_t env) {
    if (!net_perm(env)) return;
    if (s_exec.net_fd >= 0) { close(s_exec.net_fd); s_exec.net_fd = -1; }
}
int32_t nvi_net_send(wasm_exec_env_t env, int32_t ip, int32_t port, const void *buf, uint32_t len) {
    if (!net_perm(env) || s_exec.net_fd < 0 || !buf || len == 0 || len > 1400) return -1;
    struct sockaddr_in a = {};
    a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port); a.sin_addr.s_addr = (in_addr_t)(uint32_t)ip;
    return (int32_t)sendto(s_exec.net_fd, buf, len, 0, (struct sockaddr *)&a, sizeof a);
}
int32_t nvi_net_bcast(wasm_exec_env_t env, int32_t port, const void *buf, uint32_t len) {
    return nvi_net_send(env, (int32_t)0xFFFFFFFFu, port, buf, len);   // 255.255.255.255
}
int32_t nvi_net_recv(wasm_exec_env_t env, void *buf, uint32_t maxlen) {
    if (!net_perm(env) || s_exec.net_fd < 0 || !buf || maxlen == 0) return -1;
    struct sockaddr_in from = {};
    socklen_t fl = sizeof from;
    int n = (int)recvfrom(s_exec.net_fd, buf, maxlen, 0, (struct sockaddr *)&from, &fl);
    if (n < 0) return (errno == EWOULDBLOCK || errno == EAGAIN) ? 0 : -1;
    s_exec.net_from_ip = (uint32_t)from.sin_addr.s_addr;
    s_exec.net_from_port = ntohs(from.sin_port);
    return n;
}
int32_t nvi_net_from_ip(wasm_exec_env_t env)   { return net_perm(env) ? (int32_t)s_exec.net_from_ip : 0; }
int32_t nvi_net_from_port(wasm_exec_env_t env) { return net_perm(env) ? (int32_t)s_exec.net_from_port : 0; }
int32_t nvi_net_ip(wasm_exec_env_t env) {
    if (!net_perm(env)) return 0;
    esp_netif_t *nif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t info;
    if (nif && esp_netif_get_ip_info(nif, &info) == ESP_OK) return (int32_t)info.ip.addr;
    return 0;
}

struct HttpGetResp {
    char *buf;
    int len;
    int cap;
    bool overflow;
};

static esp_err_t http_get_evt_handler(esp_http_client_event_t *evt) {
    if (evt->event_id != HTTP_EVENT_ON_DATA) return ESP_OK;
    HttpGetResp *rb = (HttpGetResp *)evt->user_data;
    if (!rb || rb->overflow) return ESP_OK;
    int avail = rb->cap - 1 - rb->len;
    int take = evt->data_len < avail ? evt->data_len : avail;
    if (take > 0) {
        memcpy(rb->buf + rb->len, evt->data, take);
        rb->len += take;
    }
    if (take < evt->data_len) rb->overflow = true;
    return ESP_OK;
}

int32_t nvi_http_get(wasm_exec_env_t env, const char *url, void *buf, uint32_t maxlen) {
    if (!net_perm(env) || !url || !buf || maxlen < 2) return -1;
    // "net" alone is the public Internet (ABI v12): a private address needs "lan" here too, and a
    // redirect is not followed, or a public URL could bounce the request onto the home network.
    if (!nv_wasm_net_http_url_ok(url, req_of(env)->perms)) return -2;
    HttpGetResp rb = { (char *)buf, 0, (int)maxlen, false };
    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.event_handler = http_get_evt_handler;
    cfg.user_data = &rb;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.timeout_ms = 10000;
    cfg.disable_auto_redirect = true;
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return -2;
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    if (err != ESP_OK) return -2;
    if (status != 200) return -3;
    if (rb.overflow) return -4;
    rb.buf[rb.len] = '\0';
    return (int32_t)rb.len;
}

// ---- ABI v7: the launch file (NO permission bit) ------------------------------------------------
// An app the user opened ON a file ("Open" / "Open with" / a default app) may read exactly that file,
// read-only: the user's choice of app is the grant, so no "fs" permission is involved and no other
// path is reachable from these imports. Each call snapshots the grant under the lock, then does its
// own open+seek+read+close off-lock via nv_sd_fopen (a hot-unmount drains it; nothing is held open
// between calls). Synchronous demo runs (no Exec) never carry a grant.
constexpr uint32_t kOpenReadMax = 64 * 1024;   // per call: native work runs outside the opcode meter

bool grant_snapshot(wasm_exec_env_t env, char *out, size_t n) {
    out[0] = '\0';
    RunReq *r = req_of(env);
    if (!r || !r->ex) return false;
    const uint32_t gen = nv_sd_generation();
    pthread_mutex_lock(&r->ex->lock);
    if (s_grant.path[0] && s_grant.sd_gen == gen) snprintf(out, n, "%s", s_grant.path);
    pthread_mutex_unlock(&r->ex->lock);
    return out[0] != '\0';
}

int32_t nvi_open_path(wasm_exec_env_t env, char *buf, uint32_t len) {
    char p[kGrantPathMax];
    grant_snapshot(env, p, sizeof p);
    const size_t full = strlen(p);
    if (buf && len) {   // truncate to the guest buffer, always NUL-terminated
        const size_t k = full < len ? full : len - 1;
        memcpy(buf, p, k);
        buf[k] = '\0';
    }
    return (int32_t)full;   // 0 = not opened with a file
}

int32_t nvi_open_size(wasm_exec_env_t env) {
    char p[kGrantPathMax];
    if (!grant_snapshot(env, p, sizeof p)) return -1;
    FILE *f = nv_sd_fopen(p, "rb");
    if (!f) return -1;
    long sz = -1;
    if (fseek(f, 0, SEEK_END) == 0) sz = ftell(f);   // long is 32-bit here: a >= 2 GB file fails -> -1
    nv_sd_fclose(f);
    return sz < 0 ? -1 : (int32_t)sz;
}

int32_t nvi_open_read(wasm_exec_env_t env, int32_t offset, void *buf, uint32_t len) {
    char p[kGrantPathMax];
    if (offset < 0 || !grant_snapshot(env, p, sizeof p)) return -1;
    if (len == 0) return 0;
    if (!buf) return -1;
    if (len > kOpenReadMax) len = kOpenReadMax;
    FILE *f = nv_sd_fopen(p, "rb");
    if (!f) return -1;
    int32_t n = -1;
    if (fseek(f, (long)offset, SEEK_SET) == 0) {   // read-only FATFS clips a seek past EOF -> 0 bytes
        const size_t rd = fread(buf, 1, len, f);
        n = (rd == 0 && ferror(f)) ? -1 : (int32_t)rd;
    }
    nv_sd_fclose(f);
    return n;
}

// ---- ABI v8: host-mediated non-local exit (no permission) ---------------------------------------
// wasi-sdk's setjmp/longjmp needs the WebAssembly exception-handling proposal, which neither the
// fast interpreter nor AOT runs. Ported interpreters (Lua) unwind through the host instead — see
// ports/common/nv_sjlj.h: try_call runs fn(ud) through a nested call; throw raises a trap marked
// kThrowMark that the innermost try_call clears. Any other trap (a real fault, the instruction cap,
// wasm_runtime_terminate) is left set, so it keeps unwinding past every try_call to the runner.
constexpr char kThrowMark[] = "nv: throw";

int32_t nvi_try_call(wasm_exec_env_t env, int32_t fn, int32_t ud) {
    wasm_module_inst_t inst = wasm_runtime_get_module_inst(env);
    uint32_t argv[1] = { (uint32_t)ud };
    if (wasm_runtime_call_indirect(env, (uint32_t)fn, 1, argv)) return 0;
    const char *ex = wasm_runtime_get_exception(inst);
    if (ex && strstr(ex, kThrowMark)) wasm_runtime_clear_exception(inst);
    return 1;
}

void nvi_throw(wasm_exec_env_t env) {
    wasm_runtime_set_exception(wasm_runtime_get_module_inst(env), kThrowMark);
}

// ---- ABI v10: nv.audio_* — a raw PCM stream the guest renders itself (permission "gfx") ---------
// For synths/trackers/emulators. 16-bit PCM, mono or stereo, one stream per run on the MUSIC
// class sink (tones and nv.sound are skipped while it is open). The sink queues up to ~3 s; the
// guest keeps latency low by writing only while audio_backlog() is under its target. Every call
// runs on the exec worker task (pcm_write may block there, never on the UI thread); the run's
// teardown closes a stream the guest left open.
int  s_app_pcm_align = 2;     // bytes per frame (2 mono / 4 stereo)

int32_t nvi_audio_open(wasm_exec_env_t env, int32_t rate, int32_t ch) {
    RunReq *r = req_of(env);
    if (!r || !(r->perms & NV_WPERM_GFX)) return 0;
    if (s_app_pcm) return 1;
    if (rate < 8000 || rate > 48000 || ch < 1 || ch > 2) return 0;
    nv_wsnd_stop(-1, 0);
    nv_wsnd_pause(true);                                // ABI v15 mixer: the app's own stream goes on the DAC
    if (!nv_audio_pcm_begin_timeout((int)rate, (int)ch, 16, 400)) { nv_wsnd_pause(false); return 0; }   // Music app busy
    s_app_pcm = true;
    s_app_pcm_align = 2 * (int)ch;
    return 1;
}
int32_t nvi_audio_write(wasm_exec_env_t env, const void *pcm, uint32_t len) {
    RunReq *r = req_of(env);
    if (!r || !s_app_pcm || !pcm) return -1;
    len -= len % (uint32_t)s_app_pcm_align;   // whole frames only
    if (!len) return 0;
    return nv_audio_pcm_write(pcm, len);
}
int32_t nvi_audio_backlog(wasm_exec_env_t env) {
    (void)env;
    return s_app_pcm ? (int32_t)nv_audio_pcm_backlog() : 0;
}
void app_pcm_close(void) {
    if (!s_app_pcm) return;
    nv_audio_pcm_flush();   // instant cut: the app is gone, its queued tail must not play on
    nv_audio_pcm_end();
    s_app_pcm = false;
    nv_wsnd_pause(false);   // ABI v15: the mixer may take the DAC again
}
void nvi_audio_close(wasm_exec_env_t env) {
    (void)env;
    app_pcm_close();
}

// ---- ABI v9: nv.gfx_pad — USB keyboard and gamepads as one SNES-style pad (permission "gfx") --
// Bits: NV_PAD_* in nucleo_sdk.h. Every controller (nv_pad: USB, XInput, Bluetooth) is already in
// the standard layout: A B X Y, LB -> L, RB -> R, Back -> Select, Start; D-pad or left stick
// steer. All of them are OR-ed together. Bits 29/30 say a gamepad / keyboard is connected, so a game
// can hide its touch controls. Keys: arrows/WASD, Space/X/Enter/K = A, Z/C/Backspace/J = B,
// V = X, B = Y, Q = L, E = R, P/Tab = Start, Esc = Select.
int32_t nvi_gfx_pad(wasm_exec_env_t env) {
    if (!gfx_perm(env)) return 0;
    enum { U = 1, D = 2, L = 4, R = 8, A = 16, B = 32, X = 64, Y = 128, TL = 256, TR = 512, ST = 1024, SE = 2048 };
    int32_t v = 0;
    if (nv_hid_host_keyboard_present()) {
        v |= 1 << 30;
        uint8_t u[6];
        const int n = nv_hid_host_keys_down(u);
        for (int i = 0; i < n; i++) {
            switch (u[i]) {
            case 0x52: case 0x1a: v |= U; break;                            // Up, W
            case 0x51: case 0x16: v |= D; break;                            // Down, S
            case 0x50: case 0x04: v |= L; break;                            // Left, A
            case 0x4f: case 0x07: v |= R; break;                            // Right, D
            case 0x2c: case 0x1b: case 0x28: case 0x0e: v |= A; break;      // Space, X, Enter, K
            case 0x1d: case 0x06: case 0x2a: case 0x0d: v |= B; break;      // Z, C, Backspace, J
            case 0x19: v |= X; break;                                       // V
            case 0x05: v |= Y; break;                                       // B
            case 0x14: v |= TL; break;                                      // Q
            case 0x08: v |= TR; break;                                      // E
            case 0x13: case 0x2b: v |= ST; break;                           // P, Tab
            case 0x29: v |= SE; break;                                      // Esc
            default: break;
            }
        }
    }
    const int pads = nv_pad_count();
    if (pads > 0) v |= 1 << 29;
    for (int i = 0; i < pads && i < NV_PAD_MAX; i++) {
        nv_pad_input_t in;
        if (!nv_pad_get(i, &in, nullptr)) continue;
        const uint32_t d = nv_pad_dirs(&in), b = in.buttons;
        if (d & NV_PADB_UP) v |= U;
        if (d & NV_PADB_DOWN) v |= D;
        if (d & NV_PADB_LEFT) v |= L;
        if (d & NV_PADB_RIGHT) v |= R;
        if (b & NV_PADB_A) v |= A;
        if (b & NV_PADB_B) v |= B;
        if (b & NV_PADB_X) v |= X;
        if (b & NV_PADB_Y) v |= Y;
        if (b & NV_PADB_LB) v |= TL;
        if (b & NV_PADB_RB) v |= TR;
        if (b & NV_PADB_BACK) v |= SE;
        if (b & NV_PADB_START) v |= ST;
    }
    return v;
}

// ---- ABI v11: nv.pad_* — every controller as its own standard pad (permission "gfx") ----------
// USB HID, USB XInput and Bluetooth LE pads, mapped to the Xbox layout by nv_pad (SDL
// GameControllerDB). Index = player (connection order). The guest struct is nv_pad_state_t in
// nucleo_sdk.h: written field by field, little-endian, so its layout is fixed whatever the guest.
int32_t nvi_pad_count(wasm_exec_env_t env) {
    return gfx_perm(env) ? nv_pad_count() : 0;
}
int32_t nvi_pad_state(wasm_exec_env_t env, int32_t index, void *buf, uint32_t len) {
    enum { kSize = 24 };
    nv_pad_input_t in;
    nv_pad_info_t info;
    if (!gfx_perm(env) || !nv_pad_get(index, &in, &info)) return 0;
    uint8_t s[kSize];
    memcpy(s, &in.buttons, 4);
    for (int i = 0; i < NV_PAD_N_AXES; i++) memcpy(s + 4 + 2 * i, &in.axis[i], 2);
    s[16] = info.source;
    s[17] = info.battery;
    s[18] = info.mapped;
    s[19] = info.rumble;
    memcpy(s + 20, &info.vid, 2);
    memcpy(s + 22, &info.pid, 2);
    const uint32_t n = len < kSize ? len : kSize;
    memcpy(buf, s, n);
    return (int32_t)n;
}
int32_t nvi_pad_name(wasm_exec_env_t env, int32_t index, char *buf, uint32_t len) {
    nv_pad_info_t info;
    if (!gfx_perm(env) || !len || !nv_pad_get(index, nullptr, &info)) return 0;
    const int n = snprintf(buf, len, "%s", info.name);
    return n < 0 ? 0 : n;
}
int32_t nvi_pad_rumble(wasm_exec_env_t env, int32_t index, int32_t low, int32_t high, int32_t ms) {
    auto clamp16 = [](int32_t v) { return (uint16_t)(v < 0 ? 0 : v > 65535 ? 65535 : v); };
    if (!gfx_perm(env)) return 0;
    return nv_pad_rumble(index, clamp16(low), clamp16(high), ms < 0 ? 0 : (uint32_t)ms) ? 1 : 0;
}
// ---- ABI v14: raw keyboard + relative mouse (permission "gfx") ------------------------------------
// kbd_state: buf[0] = HID modifier byte, buf[1..] = usages held now (6-key rollover); returns the
// usage count, -1 without a keyboard. mouse_read fills {dx, dy, wheel, buttons} (nv_mouse_t, 16
// bytes) with the motion since the previous call; the first call captures the mouse for the rest
// of the run (UI pointer hidden and frozen, released in run_worker's teardown). 1 = mouse, 0 none.
bool s_mouse_captured = false;   // exec worker only
int32_t nvi_kbd_state(wasm_exec_env_t env, uint8_t *buf, uint32_t len) {
    if (!gfx_perm(env)) return -1;
    uint8_t st[7] = {0};
    const int n = nv_hid_host_kbd_state(st);
    if (n < 0) return -1;
    const uint32_t c = len < 1u + (uint32_t)n ? len : 1u + (uint32_t)n;
    memcpy(buf, st, c);
    return c ? (int32_t)c - 1 : 0;
}
int32_t nvi_mouse_read(wasm_exec_env_t env, uint8_t *buf, uint32_t len) {
    if (!gfx_perm(env) || len < 16) return 0;
    if (!s_mouse_captured) { nv_hid_host_mouse_capture(true); s_mouse_captured = true; }
    int32_t v[4] = {0, 0, 0, 0};
    uint8_t b = 0;
    if (!nv_hid_host_mouse_take(&v[0], &v[1], &v[2], &b)) { memset(buf, 0, 16); return 0; }
    v[3] = b;
    memcpy(buf, v, 16);
    return 1;
}
// ---- ABI v9: Vertice, the OS 3D engine (permission "gfx") ------------------------------------------
// The scene lives in Vertice (both cores, PSRAM-only heap, hard caps; vertice.h); these are thin
// validated wrappers. The engine binds to the canvas size on first use, renders straight into the
// canvas draw buffer (2D gfx_* calls then draw a HUD on top) and is closed when the run ends
// (run_worker). Guest arrays are read in place, so their pointers must be naturally aligned: a
// misaligned int32 load from a hostile pointer would be a CPU fault in native code. A zero-length
// optional array means "none" (WAMR hands a valid pointer even for guest NULL).
bool vx_ready(wasm_exec_env_t env) {
    if (!gfx_perm(env) || !s_gfx.open) return false;
    return vx_is_open() || vx_open(s_gfx.w, s_gfx.h);
}
int32_t nvi_vx_texture(wasm_exec_env_t env, void *px, uint32_t len, int32_t w, int32_t h, int32_t flags) {
    if (!vx_ready(env) || w <= 0 || h <= 0 || (int64_t)w * h * 2 > (int64_t)len) return -1;
    return vx_texture((const uint16_t *)px, w, h, flags);   // copied (memcpy: any alignment)
}
int32_t nvi_vx_texture_new(wasm_exec_env_t env, int32_t w, int32_t h, int32_t color, int32_t flags) {
    return vx_ready(env) ? vx_texture_new(w, h, (uint32_t)color & 0xFFFF, flags) : -1;
}
void nvi_vx_texture_write(wasm_exec_env_t env, int32_t tex, int32_t x, int32_t y, int32_t w, int32_t h,
                          void *px, uint32_t len) {
    if (!vx_ready(env) || w <= 0 || h <= 0 || (int64_t)w * h * 2 > (int64_t)len) return;
    vx_texture_write(tex, x, y, w, h, (const uint16_t *)px);   // memcpy per row: any alignment
}
// A texture from the app's own img/<name>.565 asset (same files and cache as gfx_image).
int32_t nvi_vx_texture_load(wasm_exec_env_t env, const char *name, int32_t flags) {
    if (!vx_ready(env)) return -1;
    ImgCache *c = img_get(name);                            // own img/ or "lib:name" (asset_path)
    return c ? vx_texture(c->px, c->w, c->h, flags) : -1;
}
int32_t nvi_vx_material(wasm_exec_env_t env, int32_t color, int32_t shading, int32_t alpha, int32_t tex,
                        int32_t specular) {
    return vx_ready(env) ? vx_material((uint32_t)color & 0xFFFF, shading, alpha, tex, specular) : -1;
}
void nvi_vx_mat_color(wasm_exec_env_t env, int32_t mat, int32_t color) {
    if (vx_ready(env)) vx_mat_color(mat, (uint32_t)color & 0xFFFF);
}
int32_t nvi_vx_prim(wasm_exec_env_t env, int32_t kind, int32_t a, int32_t b, int32_t c, int32_t mat,
                    int32_t mat2) {
    return vx_ready(env) ? vx_prim(kind, a, b, c, mat, mat2) : -1;
}
int32_t nvi_vx_mesh(wasm_exec_env_t env, void *xyz, uint32_t xyz_len, void *idx, uint32_t idx_len,
                    void *uv, uint32_t uv_len, void *mats, uint32_t mats_len, int32_t mat, int32_t flags) {
    if (!vx_ready(env) || !xyz || !idx || ((uintptr_t)xyz & 3) || ((uintptr_t)idx & 1)) return -1;
    const int nverts = (int)(xyz_len / 12), ntris = (int)(idx_len / 6);
    if (mats_len && (uint32_t)ntris > mats_len) return -1;                 // one handle per triangle
    if (uv_len && (((uintptr_t)uv & 1) || uv_len < (uint32_t)nverts * 4)) return -1;   // u,v per vertex
    return vx_mesh((const int32_t *)xyz, nverts, (const uint16_t *)idx, ntris,
                   uv_len ? (const int16_t *)uv : nullptr, mats_len ? (const uint8_t *)mats : nullptr,
                   mat, flags);
}
// A .vxm model from the app's own models/<name>.vxm, or "lib:name" from a required package.
int32_t nvi_vx_model(wasm_exec_env_t env, const char *name, int32_t flags) {
    char path[160];
    if (!vx_ready(env) || !asset_path(name, "models", "vxm", path, sizeof path)) return -1;
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    int32_t id = -1;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    constexpr long kMaxModel = 2 * 1024 * 1024;
    uint8_t *buf = (n > 12 && n <= kMaxModel)
                 ? (uint8_t *)heap_caps_malloc((size_t)n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : nullptr;
    if (buf && fread(buf, 1, (size_t)n, f) == (size_t)n) id = vx_model(buf, (size_t)n, flags);
    fclose(f);
    heap_caps_free(buf);
    return id;
}
int32_t nvi_vx_clone(wasm_exec_env_t env, int32_t id) { return vx_ready(env) ? vx_clone(id) : -1; }
void nvi_vx_obj_free(wasm_exec_env_t env, int32_t id) { if (vx_ready(env)) vx_obj_free(id); }
void nvi_vx_obj_pos(wasm_exec_env_t env, int32_t id, int32_t x, int32_t y, int32_t z) {
    if (vx_ready(env)) vx_obj_pos(id, x, y, z);
}
void nvi_vx_obj_rot(wasm_exec_env_t env, int32_t id, int32_t rx, int32_t ry, int32_t rz) {
    if (vx_ready(env)) vx_obj_rot(id, rx, ry, rz);
}
void nvi_vx_obj_show(wasm_exec_env_t env, int32_t id, int32_t on) {
    if (vx_ready(env)) vx_obj_show(id, on != 0);
}
void nvi_vx_obj_depth(wasm_exec_env_t env, int32_t id, int32_t bias, int32_t flags) {
    if (vx_ready(env)) vx_obj_depth(id, bias, flags);
}
void nvi_vx_obj_scale(wasm_exec_env_t env, int32_t id, int32_t percent) {
    if (vx_ready(env)) vx_obj_scale(id, percent);
}
int32_t nvi_vx_obj_lod(wasm_exec_env_t env, int32_t id, int32_t lod, int32_t dist) {
    return vx_ready(env) ? vx_obj_lod(id, lod, dist) : -1;
}
void nvi_vx_camera(wasm_exec_env_t env, int32_t x, int32_t y, int32_t z, int32_t rx, int32_t ry, int32_t rz) {
    if (vx_ready(env)) vx_camera(x, y, z, rx, ry, rz);
}
void nvi_vx_look_at(wasm_exec_env_t env, int32_t x, int32_t y, int32_t z) {
    if (vx_ready(env)) vx_look_at(x, y, z);
}
void nvi_vx_lens(wasm_exec_env_t env, int32_t fov, int32_t znear, int32_t zfar) {
    if (vx_ready(env)) vx_lens(fov, znear, zfar);
}
void nvi_vx_sun(wasm_exec_env_t env, int32_t az, int32_t el, int32_t rgb, int32_t intensity) {
    if (vx_ready(env)) vx_sun(az, el, (uint32_t)rgb, intensity);
}
void nvi_vx_ambient(wasm_exec_env_t env, int32_t rgb) {
    if (vx_ready(env)) vx_ambient((uint32_t)rgb);
}
void nvi_vx_sky(wasm_exec_env_t env, int32_t top, int32_t bottom) {
    if (vx_ready(env)) vx_sky((uint16_t)top, (uint16_t)bottom);
}
void nvi_vx_fog(wasm_exec_env_t env, int32_t znear, int32_t zfar) {
    if (vx_ready(env)) vx_fog(znear, zfar);
}
void nvi_vx_water(wasm_exec_env_t env, int32_t strength, int32_t wave) {
    if (vx_ready(env)) vx_water(strength, wave);
}
void nvi_vx_caustics(wasm_exec_env_t env, int32_t strength, int32_t speed) {   // Vertice 1.3
    if (vx_ready(env)) vx_caustics(strength, speed);
}
void nvi_vx_ceiling(wasm_exec_env_t env, int32_t y, int32_t tex, int32_t repeat) {   // Vertice 1.3
    if (vx_ready(env)) vx_ceiling(y, tex, repeat);
}
void nvi_vx_shafts(wasm_exec_env_t env, int32_t strength, int32_t slope) {     // Vertice 1.3
    if (vx_ready(env)) vx_shafts(strength, slope);
}
void nvi_vx_floor(wasm_exec_env_t env, int32_t y, int32_t tex, int32_t repeat, int32_t color) {
    if (vx_ready(env)) vx_floor(y, tex, repeat, (uint32_t)color & 0xFFFF);
}
void nvi_vx_panorama(wasm_exec_env_t env, int32_t tex, int32_t horizon_row) {
    if (vx_ready(env)) vx_panorama(tex, horizon_row);
}
void nvi_vx_depth(wasm_exec_env_t env, int32_t on) {
    if (vx_ready(env)) vx_depth(on != 0);
}
int32_t nvi_vx_emitter(wasm_exec_env_t env, int32_t max, int32_t c0, int32_t c1, int32_t s0, int32_t s1,
                       int32_t life_ms, int32_t gravity, int32_t flags) {
    return vx_ready(env) ? vx_emitter(max, (uint32_t)c0 & 0xFFFF, (uint32_t)c1 & 0xFFFF, s0, s1, life_ms,
                                      gravity, flags) : -1;
}
void nvi_vx_emit(wasm_exec_env_t env, int32_t em, int32_t x, int32_t y, int32_t z, int32_t vx, int32_t vy,
                 int32_t vz, int32_t spread, int32_t count) {
    if (vx_ready(env)) vx_emit(em, x, y, z, vx, vy, vz, spread, count);
}
void nvi_vx_reset(wasm_exec_env_t env) {
    if (vx_ready(env)) vx_reset();
}
int32_t nvi_vx_render(wasm_exec_env_t env) {
    if (!vx_ready(env)) return -1;
    mark_dirty(0, 0, s_gfx.w, s_gfx.h);
    return vx_render(gfx_dst());
}
void nvi_vx_pick_at(wasm_exec_env_t env, int32_t x, int32_t y) {
    if (vx_ready(env)) vx_pick_at(x, y);
}
int32_t nvi_vx_picked(wasm_exec_env_t env) { return vx_ready(env) ? vx_picked() : -1; }
int32_t nvi_vx_stat(wasm_exec_env_t env, int32_t what) {
    return vx_ready(env) ? vx_stat(what) : -1;
}
// ---- Vertice 1.5 (ABI 16): queries and quality settings. Results go out through memcpy (any alignment).
int32_t nvi_vx_project(wasm_exec_env_t env, int32_t x, int32_t y, int32_t z, void *out, uint32_t len) {
    if (!vx_ready(env) || len < 12) return 0;
    int v[3];
    if (!vx_project(x, y, z, v)) return 0;
    memcpy(out, v, 12);
    return 1;
}
int32_t nvi_vx_texture_size(wasm_exec_env_t env, int32_t tex) { return vx_ready(env) ? vx_texture_size(tex) : -1; }
int32_t nvi_vx_obj_get_pos(wasm_exec_env_t env, int32_t id, void *out, uint32_t len) {
    if (!vx_ready(env) || len < 12) return 0;
    int v[3];
    if (!vx_obj_get_pos(id, v)) return 0;
    memcpy(out, v, 12);
    return 1;
}
void nvi_vx_obj_fade(wasm_exec_env_t env, int32_t id, int32_t near, int32_t far) { if (vx_ready(env)) vx_obj_fade(id, near, far); }
void nvi_vx_obj_appear(wasm_exec_env_t env, int32_t id, int32_t near, int32_t far) { if (vx_ready(env)) vx_obj_appear(id, near, far); }
void nvi_vx_emitter_clear(wasm_exec_env_t env, int32_t em) { if (vx_ready(env)) vx_emitter_clear(em); }
int32_t nvi_vx_config(wasm_exec_env_t env, int32_t key, int32_t value) { return vx_ready(env) ? vx_config(key, value) : -1; }
void nvi_vx_obj_material(wasm_exec_env_t env, int32_t id, int32_t mat) { if (vx_ready(env)) vx_obj_material(id, mat); }
void nvi_vx_obj_alpha(wasm_exec_env_t env, int32_t id, int32_t a) { if (vx_ready(env)) vx_obj_alpha(id, a); }
void nvi_vx_mat_set(wasm_exec_env_t env, int32_t mat, int32_t key, int32_t v) { if (vx_ready(env)) vx_mat_set(mat, key, v); }
int32_t nvi_vx_obj_parent(wasm_exec_env_t env, int32_t c, int32_t p) { return vx_ready(env) ? vx_obj_parent(c, p) : -1; }
int32_t nvi_vx_obj_shadow(wasm_exec_env_t env, int32_t id, int32_t r, int32_t y, int32_t a) { return vx_ready(env) ? vx_obj_shadow(id, r, y, a) : -1; }

NativeSymbol s_env_natives[] = {
    { "host_log", (void *)host_log, "(i)", nullptr },
};

NativeSymbol s_nv_natives[] = {
    { "print",     (void *)nvi_print,     "($)",   nullptr },
    { "log",       (void *)nvi_log,       "(i$)",  nullptr },
    { "toast",     (void *)nvi_toast,     "(i$)",  nullptr },
    { "millis",    (void *)nvi_millis,    "()i",   nullptr },
    { "time_unix", (void *)nvi_time_unix, "()I",   nullptr },
    { "lang",      (void *)nvi_lang,      "(*~)i", nullptr },
    { "rand",      (void *)nvi_rand,      "()i",   nullptr },
    { "sleep_ms",  (void *)nvi_sleep_ms,  "(i)",   nullptr },
    { "save",      (void *)nvi_save,      "($*~)i", nullptr },
    { "load",      (void *)nvi_load,      "($*~)i", nullptr },
    { "sound",     (void *)nvi_sound,     "($)",    nullptr },
    { "speak",     (void *)nvi_speak,     "($$)",   nullptr },
    // ABI v2 game surface
    { "gfx_width",   (void *)nvi_gfx_width,   "()i",      nullptr },
    { "gfx_height",  (void *)nvi_gfx_height,  "()i",      nullptr },
    { "gfx_clear",   (void *)nvi_gfx_clear,   "(i)",      nullptr },
    { "gfx_rect",    (void *)nvi_gfx_rect,    "(iiiii)",  nullptr },
    { "gfx_circle",  (void *)nvi_gfx_circle,  "(iiii)",   nullptr },
    { "gfx_line",    (void *)nvi_gfx_line,    "(iiiii)",  nullptr },
    { "gfx_tri",     (void *)nvi_gfx_tri,     "(iiiiiii)", nullptr },
    { "gfx_image",   (void *)nvi_gfx_image,   "($iiii)",  nullptr },
    { "gfx_sprite",  (void *)nvi_gfx_sprite,  "($iiiiiiiii)", nullptr },  // ABI v15
    { "gfx_panel",   (void *)nvi_gfx_panel,   "(iiiiiiii)",  nullptr },   // ABI v15
    { "snd_play",    (void *)nvi_snd_play,    "($iii)i",  nullptr },   // ABI v15 mixer
    { "snd_preload", (void *)nvi_snd_preload, "($)i",     nullptr },
    { "snd_set",     (void *)nvi_snd_set,     "(iii)",    nullptr },
    { "snd_stop",    (void *)nvi_snd_stop,    "(ii)",     nullptr },
    { "snd_master",  (void *)nvi_snd_master,  "(i)",      nullptr },
    { "gfx_blit",    (void *)nvi_gfx_blit,    "(*~iiii)", nullptr },
    { "gfx_text",    (void *)nvi_gfx_text,    "(ii$ii)",  nullptr },
    { "gfx_text_width", (void *)nvi_gfx_text_width, "($i)i", nullptr },  // ABI v4
    { "backlight",   (void *)nvi_backlight,   "(i)",      nullptr },     // ABI v4
    { "gfx_terrain", (void *)nvi_gfx_terrain, "(*~iiii)", nullptr },
    { "gfx_tone",    (void *)nvi_gfx_tone,    "(ii)",     nullptr },
    { "gfx_input",   (void *)nvi_gfx_input,   "()i",      nullptr },
    { "gfx_touch_count", (void *)nvi_gfx_touch_count, "()i",  nullptr },
    { "gfx_touch_point", (void *)nvi_gfx_touch_point, "(i)i", nullptr },
    { "gfx_back",    (void *)nvi_gfx_back,    "()i",      nullptr },
    { "gfx_present", (void *)nvi_gfx_present, "()i",      nullptr },
    // ABI v6 dirty-rect engine
    { "gfx_persist",    (void *)nvi_gfx_persist,    "(i)",     nullptr },
    { "gfx_bg_save",    (void *)nvi_gfx_bg_save,    "()",      nullptr },
    { "gfx_bg_restore", (void *)nvi_gfx_bg_restore, "(iiii)",  nullptr },
    { "gfx_set_rotation", (void *)nvi_gfx_set_rotation, "(i)i", nullptr },   // ABI v19
    // ABI v5 UDP networking (permission "net")
    { "net_open",      (void *)nvi_net_open,      "(i)i",    nullptr },
    { "net_close",     (void *)nvi_net_close,     "()",      nullptr },
    { "net_send",      (void *)nvi_net_send,      "(ii*~)i", nullptr },
    { "net_bcast",     (void *)nvi_net_bcast,     "(i*~)i",  nullptr },
    { "net_recv",      (void *)nvi_net_recv,      "(*~)i",   nullptr },
    { "net_from_ip",   (void *)nvi_net_from_ip,   "()i",     nullptr },
    { "net_from_port", (void *)nvi_net_from_port, "()i",     nullptr },
    { "net_ip",        (void *)nvi_net_ip,        "()i",     nullptr },
    { "http_get",      (void *)nvi_http_get,      "($*~)i",  nullptr },
    // ABI v7 launch file (no permission: only ever the file the user opened the app with)
    { "open_path",     (void *)nvi_open_path,     "(*~)i",   nullptr },
    { "open_size",     (void *)nvi_open_size,     "()i",     nullptr },
    { "open_read",     (void *)nvi_open_read,     "(i*~)i",  nullptr },
    // ABI v8 non-local exit for ported C code (setjmp/longjmp substitute)
    { "try_call",      (void *)nvi_try_call,      "(ii)i",   nullptr },
    { "throw",         (void *)nvi_throw,         "()",      nullptr },
    // ABI v10 raw audio stream (permission "gfx")
    { "audio_open",    (void *)nvi_audio_open,    "(ii)i",   nullptr },
    { "audio_write",   (void *)nvi_audio_write,   "(*~)i",   nullptr },
    { "audio_backlog", (void *)nvi_audio_backlog, "()i",     nullptr },
    { "audio_close",   (void *)nvi_audio_close,   "()",      nullptr },
    // ABI v11 game controllers (permission "gfx")
    { "pad_count",     (void *)nvi_pad_count,     "()i",     nullptr },
    { "pad_state",     (void *)nvi_pad_state,     "(i*~)i",  nullptr },
    { "pad_name",      (void *)nvi_pad_name,      "(i*~)i",  nullptr },
    { "pad_rumble",    (void *)nvi_pad_rumble,    "(iiii)i", nullptr },
    // ABI v14 raw keyboard + relative mouse (permission "gfx")
    { "kbd_state",     (void *)nvi_kbd_state,     "(*~)i",   nullptr },
    { "mouse_read",    (void *)nvi_mouse_read,    "(*~)i",   nullptr },
    // ABI v9 Vertice 3D engine (permission "gfx")
    { "gfx_pad",         (void *)nvi_gfx_pad,             "()i",            nullptr },
    { "vx_texture",      (void *)nvi_vx_texture,          "(*~iii)i",       nullptr },
    { "vx_texture_new",  (void *)nvi_vx_texture_new,      "(iiii)i",        nullptr },
    { "vx_texture_write",(void *)nvi_vx_texture_write,    "(iiiii*~)",      nullptr },
    { "vx_texture_load", (void *)nvi_vx_texture_load,     "($i)i",          nullptr },
    { "vx_material",     (void *)nvi_vx_material,         "(iiiii)i",       nullptr },
    { "vx_mat_color",    (void *)nvi_vx_mat_color,        "(ii)",           nullptr },
    { "vx_prim",         (void *)nvi_vx_prim,             "(iiiiii)i",      nullptr },
    { "vx_mesh",         (void *)nvi_vx_mesh,             "(*~*~*~*~ii)i",  nullptr },
    { "vx_model",        (void *)nvi_vx_model,            "($i)i",          nullptr },
    { "vx_clone",        (void *)nvi_vx_clone,            "(i)i",           nullptr },
    { "vx_obj_free",     (void *)nvi_vx_obj_free,         "(i)",            nullptr },
    { "vx_obj_pos",      (void *)nvi_vx_obj_pos,          "(iiii)",         nullptr },
    { "vx_obj_rot",      (void *)nvi_vx_obj_rot,          "(iiii)",         nullptr },
    { "vx_obj_show",     (void *)nvi_vx_obj_show,         "(ii)",           nullptr },
    { "vx_obj_depth",    (void *)nvi_vx_obj_depth,        "(iii)",          nullptr },
    { "vx_obj_lod",      (void *)nvi_vx_obj_lod,          "(iii)i",         nullptr },
    { "vx_obj_scale",    (void *)nvi_vx_obj_scale,        "(ii)",           nullptr },
    { "vx_camera",       (void *)nvi_vx_camera,           "(iiiiii)",       nullptr },
    { "vx_look_at",      (void *)nvi_vx_look_at,          "(iii)",          nullptr },
    { "vx_lens",         (void *)nvi_vx_lens,             "(iii)",          nullptr },
    { "vx_sun",          (void *)nvi_vx_sun,              "(iiii)",         nullptr },
    { "vx_ambient",      (void *)nvi_vx_ambient,          "(i)",            nullptr },
    { "vx_sky",          (void *)nvi_vx_sky,              "(ii)",           nullptr },
    { "vx_fog",          (void *)nvi_vx_fog,              "(ii)",           nullptr },
    { "vx_floor",        (void *)nvi_vx_floor,            "(iiii)",         nullptr },
    { "vx_water",        (void *)nvi_vx_water,            "(ii)",           nullptr },
    { "vx_caustics",     (void *)nvi_vx_caustics,         "(ii)",           nullptr },
    { "vx_shafts",       (void *)nvi_vx_shafts,           "(ii)",           nullptr },
    { "vx_ceiling",      (void *)nvi_vx_ceiling,          "(iii)",          nullptr },
    { "vx_panorama",     (void *)nvi_vx_panorama,         "(ii)",           nullptr },
    { "vx_depth",        (void *)nvi_vx_depth,            "(i)",            nullptr },
    { "vx_emitter",      (void *)nvi_vx_emitter,          "(iiiiiiii)i",    nullptr },
    { "vx_emit",         (void *)nvi_vx_emit,             "(iiiiiiiii)",    nullptr },
    { "vx_reset",        (void *)nvi_vx_reset,            "()",             nullptr },
    { "vx_render",       (void *)nvi_vx_render,           "()i",            nullptr },
    { "vx_pick_at",      (void *)nvi_vx_pick_at,          "(ii)",           nullptr },
    { "vx_picked",       (void *)nvi_vx_picked,           "()i",            nullptr },
    { "vx_stat",         (void *)nvi_vx_stat,             "(i)i",           nullptr },
    { "vx_project",      (void *)nvi_vx_project,          "(iii*~)i",       nullptr },   // Vertice 1.5 / ABI 16
    { "vx_texture_size", (void *)nvi_vx_texture_size,     "(i)i",           nullptr },
    { "vx_obj_get_pos",  (void *)nvi_vx_obj_get_pos,      "(i*~)i",         nullptr },
    { "vx_obj_fade",     (void *)nvi_vx_obj_fade,         "(iii)",          nullptr },
    { "vx_obj_appear",   (void *)nvi_vx_obj_appear,       "(iii)",          nullptr },
    { "vx_emitter_clear",(void *)nvi_vx_emitter_clear,    "(i)",            nullptr },
    { "vx_config",       (void *)nvi_vx_config,           "(ii)i",          nullptr },
    { "vx_obj_material", (void *)nvi_vx_obj_material,     "(ii)",           nullptr },
    { "vx_obj_alpha",    (void *)nvi_vx_obj_alpha,        "(ii)",           nullptr },
    { "vx_mat_set",      (void *)nvi_vx_mat_set,          "(iii)",          nullptr },
    { "vx_obj_parent",   (void *)nvi_vx_obj_parent,       "(ii)i",          nullptr },
    { "vx_obj_shadow",   (void *)nvi_vx_obj_shadow,       "(iiii)i",        nullptr },
};

// ---- bundled demo modules (hand-assembled; no wasm toolchain needed) ----------------------------
// add(i32 a, i32 b) -> i32  { return a + b; }   — proves load/instantiate/call + return value.
const uint8_t kAddWasm[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
    0x01, 0x07, 0x01, 0x60, 0x02, 0x7f, 0x7f, 0x01, 0x7f,
    0x03, 0x02, 0x01, 0x00,
    0x07, 0x07, 0x01, 0x03, 0x61, 0x64, 0x64, 0x00, 0x00,
    0x0a, 0x09, 0x01, 0x07, 0x00, 0x20, 0x00, 0x20, 0x01, 0x6a, 0x0b,
};

// run() { host_log(6 * 7); }   — imports env.host_log; boot self-test of the import path.
const uint8_t kAppWasm[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,                          // header
    0x01, 0x08, 0x02, 0x60, 0x01, 0x7f, 0x00, 0x60, 0x00, 0x00,             // types: (i32)->(), ()->()
    0x02, 0x10, 0x01, 0x03, 0x65, 0x6e, 0x76, 0x08, 0x68, 0x6f, 0x73, 0x74, // import "env"."host_log"
    0x5f, 0x6c, 0x6f, 0x67, 0x00, 0x00,                                      //   func type 0
    0x03, 0x02, 0x01, 0x01,                                                  // func: run, type 1
    0x07, 0x07, 0x01, 0x03, 0x72, 0x75, 0x6e, 0x00, 0x01,                    // export "run" -> func 1
    0x0a, 0x0b, 0x01, 0x09, 0x00, 0x41, 0x06, 0x41, 0x07, 0x6c, 0x10, 0x00, 0x0b,  // run{6 7 mul call0}
};

void set_err(char *err, size_t n, const char *msg) {
    NV_LOGE(TAG, "%s", msg);
    if (err && n) { strncpy(err, msg, n - 1); err[n - 1] = '\0'; }
}

void worker_stack_to_psram(size_t stack);   // defined below; used by both spawn paths

// Read a whole app module (app.wasm / app.aot) into PSRAM — a plain malloc under 16 KB would pin
// small modules in internal SRAM. Returns nullptr on success, else a short reason.
const char *read_module(const char *path, uint8_t **out, size_t *out_n, size_t min_alloc = 0) {
    const size_t len = strlen(path);
    const size_t cap = len > 4 && !strcmp(path + len - 4, ".aot") ? kMaxAotSize : kMaxModuleSize;
    // POSIX read() straight into a cache-line aligned buffer: the SD driver then does whole
    // multi-block DMA transfers into it (~6 MB/s) instead of one bounced 512-byte sector per
    // command (an 8 MB app.aot took 11 s to open). Not stdio: newlib's unbuffered fread went
    // byte by byte (2.4 MB in 32 s).
    const int fd = open(path, O_RDONLY);
    if (fd < 0) return "open app module failed";
    struct stat st;
    const long sz = fstat(fd, &st) == 0 ? (long)st.st_size : -1;
    if (sz <= 0 || (size_t)sz > cap) { close(fd); return "bad app module size"; }
    // Largest first, then a step (256 KB = a TLSF size class at this scale) smaller, then just the
    // image: a freed block exactly the size of an earlier request can never serve that same request
    // again (TLSF rounds a request up to the next class), and a region that one small, long-lived
    // allocation seals at exactly that size is what a relaunch finds.
    const size_t tries[3] = { min_alloc, min_alloc > 192 * 1024 ? min_alloc - 192 * 1024 : 0, 0 };
    uint8_t *b = nullptr;
    for (size_t want : tries) {
        const size_t alloc = (size_t)sz > want ? (size_t)sz : want;
        b = (uint8_t *)heap_caps_aligned_alloc(128, alloc, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (b) break;
    }
    if (!b) { close(fd); return "oom"; }
    size_t rd = 0;
    while (rd < (size_t)sz) {
        const size_t want = (size_t)sz - rd > 256 * 1024 ? 256 * 1024 : (size_t)sz - rd;
        const ssize_t n = read(fd, b + rd, want);
        if (n <= 0) break;
        rd += (size_t)n;
    }
    close(fd);
    if (rd != (size_t)sz) { free(b); return "read app module failed"; }
    *out = b;
    *out_n = (size_t)sz;
    return nullptr;
}

// The free PSRAM blocks of 256 KB or more in address order, with the used bytes between
// consecutive ones, in one log line: what an app.aot that did not fit was up against.
struct FragWalk { uint32_t addr[16], size[16], gap[16]; int n; uint32_t used_since; };
bool frag_walk(walker_heap_into_t, walker_block_info_t b, void *user) {
    auto *w = static_cast<FragWalk *>(user);
    if (!b.used && b.size >= 256 * 1024) {
        if (w->n < 16) { w->addr[w->n] = (uint32_t)(uintptr_t)b.ptr; w->size[w->n] = b.size; w->gap[w->n] = w->used_since; w->n++; }
        w->used_since = 0;
    } else if (b.used) {
        w->used_since += b.size;
    }
    return true;
}
void log_frag(const char *tag, const char *when) {
    FragWalk w = {};
    heap_caps_walk(MALLOC_CAP_SPIRAM, frag_walk, &w);
    char line[400];
    int n = snprintf(line, sizeof line, "%s: frag %s:", tag, when);
    for (int i = 0; i < w.n && n < (int)sizeof line - 32; i++)
        n += snprintf(line + n, sizeof line - n, " [+%uK] %08lx:%uK", (unsigned)(w.gap[i] / 1024),
                      (unsigned long)w.addr[i], (unsigned)(w.size[i] / 1024));
    NV_LOGI(TAG, "%s", line);
}

// Size of an app.aot's native code (WAMR AOT_SECTION_TYPE_TEXT = 2) from its section headers, of
// the whole file and of the linear memory it starts with (init data section = 1: import memory
// count, memory count, then flags, page size, initial pages; 0 when not there). 0 when the image
// cannot be read.
size_t aot_text_size(const char *path, size_t *file_size, size_t *start_mem) {
    *start_mem = 0;
    const int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    struct stat st;
    *file_size = fstat(fd, &st) == 0 ? (size_t)st.st_size : 0;
    uint32_t h[2];
    size_t text = 0;
    if (read(fd, h, sizeof h) == (ssize_t)sizeof h && h[0] == 0x746f6100u) {   // "\0aot"
        off_t at = sizeof h;
        for (int i = 0; i < 32 && !text; i++) {
            if (lseek(fd, at, SEEK_SET) != at || read(fd, h, sizeof h) != (ssize_t)sizeof h) break;
            if (h[0] == 1) {
                uint32_t m[5];   // import memories, memories, flags, page size, initial pages
                if (read(fd, m, sizeof m) == (ssize_t)sizeof m && m[0] == 0 && m[1] >= 1)
                    *start_mem = (size_t)m[3] * m[4];
            }
            if (h[0] == 2) text = h[1];
            at += (off_t)sizeof h + (off_t)h[1];
        }
    }
    close(fd);
    return text;
}

struct LargestFree { uintptr_t addr; size_t size; };
bool largest_walk(walker_heap_into_t, walker_block_info_t b, void *user) {
    auto *l = static_cast<LargestFree *>(user);
    if (!b.used && b.size > l->size) { l->addr = (uintptr_t)b.ptr; l->size = b.size; }
    return true;
}

// An AOT run's two big blocks - its native code and the block its linear memory starts in - at the
// TOP end of the largest free PSRAM block: [free][memory][code]. Allocated the usual way they took
// the bottom end, and whatever the system allocated while the app ran (stacks, buffers, a few
// bytes here and there) then landed right next to them and stayed: after two or three apps the
// 22 MB block was cut into 16 + 6 MB or 14 + 4 MB, and ScummVM (10.25 MB memory + 6.3 MB code,
// one piece each) fell back to the interpreter with 22 MB free. At the top end the run leaves the
// low part free for everyone else, and its own blocks merge back into one when it ends. Returns
// why (nothing allocated) when the two do not fit there.
const char *place_top(size_t code, size_t mem, void **code_out, void **mem_out) {
    LargestFree l = {};
    heap_caps_walk(MALLOC_CAP_SPIRAM, largest_walk, &l);
    // TLSF sorts free blocks into size classes 1/32 of a power of two wide (128 KB at 4-8 MB,
    // 512 KB at 16-32 MB) and searches one class above a request: one class of the last block plus
    // the headers stays free above it.
    auto tlsf_step = [](size_t n) { size_t p = 1; while (p <= n / 2) p <<= 1; return p / 32; };
    const size_t last = code ? code : mem;
    const size_t need = mem + code + tlsf_step(last) + 8192;
    const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    // Take the largest block whole - no other is big enough, so TLSF has to give exactly that one
    // (down to its class's lower edge, the most a search can ask for) - then shrink it in place:
    // TLSF trims the tail without moving, and that tail, the top end, is the one free block big
    // enough for the memory. Asking for the bottom end alone did not work: a request that size went to the
    // smallest hole it fitted in, elsewhere.
    const size_t whole = l.size / tlsf_step(l.size) * tlsf_step(l.size) - 4096;
    if (whole < need + 64 * 1024) return "too small";
    void *low = heap_caps_malloc(whole, caps);
    if (!low) return "no bottom";
    void *c = nullptr, *m = nullptr;
    const char *why = nullptr;
    if ((uintptr_t)low < l.addr || (uintptr_t)low >= l.addr + l.size) {
        why = "bottom elsewhere";
    } else if (void *same = heap_caps_realloc(low, whole - need, caps); same != low) {
        why = "bottom moved";   // never for a shrink
        if (same) low = same;
    } else {
        m = heap_caps_aligned_alloc(128, mem, caps);
        c = m && code ? heap_caps_aligned_alloc(128, code, caps) : nullptr;
        if (!m) why = "no memory block";
        else if (code && !c) why = "no code block";
    }
    heap_caps_free(low);
    if (why) { if (m) heap_caps_free(m); return why; }
    if (code_out) *code_out = c;
    *mem_out = m;
    return nullptr;
}

// Read a whole file into `b` (cap bytes, cache-line aligned: see read_module).
const char *read_into(const char *path, uint8_t *b, size_t cap, size_t *out_n) {
    const int fd = open(path, O_RDONLY);
    if (fd < 0) return "open app module failed";
    struct stat st;
    const long sz = fstat(fd, &st) == 0 ? (long)st.st_size : -1;
    if (sz <= 0 || (size_t)sz > cap) { close(fd); return "bad app module size"; }
    size_t rd = 0;
    while (rd < (size_t)sz) {
        const size_t want = (size_t)sz - rd > 256 * 1024 ? 256 * 1024 : (size_t)sz - rd;
        const ssize_t n = read(fd, b + rd, want);
        if (n <= 0) break;
        rd += (size_t)n;
    }
    close(fd);
    if (rd != (size_t)sz) return "read app module failed";
    *out_n = (size_t)sz;
    return nullptr;
}

// "<dir>/app.wasm" -> "<dir>/app.aot", true only if that AOT image exists and is non-empty.
bool aot_path_for(const char *wasm_path, char *out, size_t n) {
    const size_t len = strlen(wasm_path);
    if (len < 5 || strcmp(wasm_path + len - 5, ".wasm") != 0 || len >= n) return false;
    snprintf(out, n, "%.*s.aot", (int)(len - 5), wasm_path);
    struct stat st;
    return stat(out, &st) == 0 && st.st_size > 0;
}

// An app.aot runs as native code with the firmware's own privileges: anything that can write the
// app's folder (the SD card in a PC, a paired web client, the Terminal, a WASI program's folder
// grant) could otherwise drop one in. Only the bytes the store signed run natively; the rest run
// from app.wasm, inside the sandbox. Developer mode (Settings > Security, unsigned apps) allows it.
nv_wasm_aot_verifier_t s_aot_verifier = nullptr;

bool aot_trusted(const nv_wasm_app_t *app, const uint8_t *bytes, size_t n) {
    if (s_aot_verifier) {
        // The module's own package signs it: an app with an "engine" runs that package's module.
        const char *owner = app->engine[0] ? app->engine : app->id;
        char dir[sizeof app->wasm_path];
        snprintf(dir, sizeof dir, "%s", app->wasm_path);
        if (char *slash = strrchr(dir, '/')) *slash = '\0';
        if (s_aot_verifier(owner, dir, bytes, n)) return true;
    }
    if (nv_config_get_bool("store_unsigned", false)) {
        NV_LOGW(TAG, "'%s': app.aot not signed, run natively (developer mode)", app->id);
        return true;
    }
    NV_LOGW(TAG, "'%s': app.aot not signed by the store, running app.wasm instead", app->id);
    nv_seclog_add(NV_SEC_APP_REFUSED, app->id);
    return false;
}

// WAMR writes an export's results back into argv. A NULL argv (fine for a void function) crashes
// the host when an untrusted module's export does return values (seen in real WASM-4 carts whose
// _start returns one), and results wider than the caller's buffer overrun it — RunReq::argv sits
// right before argc/perms. So check the result signature against the buffer first.
bool call_checked(wasm_exec_env_t env, wasm_module_inst_t inst, wasm_function_inst_t f,
                  uint32_t argc, uint32_t *argv, uint32_t cells) {
    const uint32_t nres = wasm_func_get_result_count(f, inst);
    uint32_t need = 0;
    if (nres > 8) {
        wasm_runtime_set_exception(inst, "export returns too many values");
        return false;
    }
    if (nres) {
        wasm_valkind_t kinds[8];
        wasm_func_get_result_types(f, inst, kinds);
        for (uint32_t i = 0; i < nres; i++)
            need += (kinds[i] == WASM_I64 || kinds[i] == WASM_F64) ? 2 : kinds[i] == WASM_V128 ? 4 : 1;
    }
    if (need > cells || argc > cells) {
        wasm_runtime_set_exception(inst, "export returns more values than the host expects");
        return false;
    }
    return wasm_runtime_call_wasm(env, f, argc, argv);
}

// Argument-less cart export (_start, _initialize, start, update); any results are discarded.
bool w4_call(wasm_exec_env_t env, wasm_module_inst_t inst, wasm_function_inst_t f) {
    uint32_t argv[4] = {};
    return call_checked(env, inst, f, 0, argv, 4);
}

// WASM-4 console loop: the host owns the frame clock. update() runs at a fixed 60 Hz (catching up
// to 3 frames when the display side stalls, so game speed doesn't depend on the UI), and each
// display frame upscales the cart's 160x160 framebuffer into the persistent 1024x600 canvas —
// re-blitting only the part of the screen whose pixels changed. gfx_present() is the
// pacing/stop point exactly as for native games (and bumps the wedge-watchdog heartbeat).
void w4_loop(RunReq *r, wasm_module_inst_t inst, wasm_exec_env_t env, wasm_function_inst_t update) {
    char err[96] = "";
    if (!s_gfx.open || s_gfx.w != kW4CanvasW || s_gfx.h != kW4CanvasH) {
        set_err(r->err, sizeof r->err, "WASM-4: canvas unavailable");
        return;
    }
    if (!nv_w4_begin(inst, s_exec.app.id, err, sizeof err)) {
        set_err(r->err, sizeof r->err, err);
        return;
    }
    wasm_function_inst_t start = wasm_runtime_lookup_function(inst, "start");

    pthread_mutex_lock(&s_exec.lock);
    s_gfx.persist = true;                        // one fixed buffer: the gamepad art is drawn once
    s_gfx.draw_idx = s_gfx.ready_idx = 0;
    pthread_mutex_unlock(&s_exec.lock);
    uint16_t *cv = s_gfx.buf[0];
    int rc[4];
    if (nv_w4_render_overlay(cv, true, rc)) { s_gfx.dirty = true; mark_dirty(rc[0], rc[1], rc[2], rc[3]); }

    bool first = true, ok = true, quit = false;
    int64_t next = esp_timer_get_time(), last_big_us = 0;
    int xs[5], ys[5];
    for (;;) {
        int n = 0;
        pthread_mutex_lock(&s_exec.lock);
        const bool stop = s_gfx.want_stop || s_exec.abort_req;
        const bool back = s_gfx.back_req > 0;    // WASM-4 has no menu of its own: Back quits the cart
        s_gfx.back_req = 0;
        n = s_gfx.mt_cnt;
        for (int i = 0; i < n; i++) { xs[i] = s_gfx.mt_x[i]; ys[i] = s_gfx.mt_y[i]; }
        if (n == 0 && (s_gfx.in_state & 0x3)) { xs[0] = s_gfx.in_x; ys[0] = s_gfx.in_y; n = 1; }
        pthread_mutex_unlock(&s_exec.lock);
        if (stop || back) break;

        const int64_t now = esp_timer_get_time();
        if (now - next > 250000) next = now;     // long stall: drop the backlog instead of racing
        // Catch up at most 3 frames, and only while it's cheap: a cart whose update() alone costs
        // more than a frame (heavy carts on the interpreter) runs slower instead of starving the
        // display — one update per shown frame.
        for (int step = 0; step < 3 && next <= now &&
                           (step == 0 || esp_timer_get_time() - now < 12000); step++, next += 16667) {
            nv_w4_input(xs, ys, n);
            if (nv_w4_quit_requested()) { quit = true; break; }   // Esc on a USB keyboard
            nv_w4_frame_begin(first);
            if (first) {                          // upstream order: start() replaces the first clear
                first = false;
                // Like the upstream hosts, run a toolchain entry first: wasi-sdk reactors export
                // _initialize (constructors). A .wasm cart has them renamed by
                // nv_w4_prepare_module; an app.aot keeps the originals (WAMR runs _initialize
                // itself only for modules that import WASI).
                wasm_function_inst_t f = wasm_runtime_lookup_function(inst, kW4Start);
                if (!f) f = wasm_runtime_lookup_function(inst, "_start");
                if (f && !w4_call(env, inst, f)) { ok = false; break; }
                f = wasm_runtime_lookup_function(inst, kW4Init);
                if (!f) f = wasm_runtime_lookup_function(inst, "_initialize");
#if CONFIG_WAMR_ENABLE_LIBC_WASI
                if (wasm_runtime_is_wasi_mode(inst)) f = nullptr;
#endif
                if (f && !w4_call(env, inst, f)) { ok = false; break; }
                if (start && !w4_call(env, inst, start)) { ok = false; break; }
            }
            if (!w4_call(env, inst, update)) { ok = false; break; }
            nv_w4_frame_end();
        }
        if (!ok || quit) break;
        // Big redraws at most ~30 per second: the DSI panel reads its framebuffer from the same
        // PSRAM, and back-to-back full-screen blits starve it (underrun = blue flash).
        const int64_t tr = esp_timer_get_time();
        if (nv_w4_render(cv, false, rc, tr - last_big_us < 33000)) {
            s_gfx.dirty = true;
            mark_dirty(rc[0], rc[1], rc[2], rc[3]);
            int sx, sy, side;
            nv_w4_screen_rect(&sx, &sy, &side);
            if (rc[2] * rc[3] * 10 > side * side * 4) last_big_us = tr;
        }
        if (nv_w4_render_overlay(cv, false, rc)) { s_gfx.dirty = true; mark_dirty(rc[0], rc[1], rc[2], rc[3]); }
        if (!nvi_gfx_present(env)) break;         // publishes (or just paces) and reports an OS stop
        const int64_t ahead = next - esp_timer_get_time();
        if (ahead > 1500) vTaskDelay(pdMS_TO_TICKS(ahead / 1000));
    }
    nv_w4_end();
    if (ok) {
        r->ok = true;
    } else {
        const char *ex = wasm_runtime_get_exception(inst);
        set_err(r->err, sizeof r->err, ex ? ex : "cart trapped");
    }
}

// The first PSRAM allocation that failed while an app.aot was loading (0 = none): WAMR only says
// "allocate memory failed", and which block did not fit decides what to do about it.
volatile size_t s_aot_fail_size = 0;
volatile bool   s_aot_tracing = false;
void aot_alloc_failed(size_t size, uint32_t caps, const char *) {
    if (s_aot_tracing && (caps & MALLOC_CAP_SPIRAM) && !s_aot_fail_size) s_aot_fail_size = size;
}

extern "C" void *os_mmap_set_handoff(void *block, size_t size);   // WAMR esp-idf platform (tools/patches)
extern "C" void os_mmap_set_handoff_keep(bool keep);              // (same patch)
extern "C" void *os_mmap_set_exec_handoff(void *block, size_t size);   // (same patch)

// The module bytes an async run was started with (Exec::bytes, read by exec_start) as soon as the
// loader is done with them, instead of at collect: an AOT image can be several MB of PSRAM.
// Synchronous demo runs point at static arrays and own nothing.
void release_module_bytes(RunReq *r, bool handoff) {
    Exec *ex = r->ex;
    if (!ex) return;
    pthread_mutex_lock(&ex->lock);
    if (ex->bytes && ex->bytes == r->mod) {
        if (handoff) {
            // Not freed: exec_start sized this block for the linear memory, which starts in it
            // (os_mmap_set_handoff, WAMR's esp-idf os_mmap): trimmed to the start size, it grows
            // in place into the tail (os_mremap). A freed block could not be found again whole in
            // a fragmented PSRAM — the next app launch failed "allocate linear memory".
            os_mmap_set_handoff(ex->bytes, heap_caps_get_allocated_size(ex->bytes));
        } else {
            free(ex->bytes);
        }
        ex->bytes = nullptr;
    }
    r->mod = nullptr;
    pthread_mutex_unlock(&ex->lock);
}

// nv_bt is not a dependency of nv_wasm (and is absent from some builds): weak, called only if linked.
extern "C" __attribute__((weak)) void nv_bt_realtime_hold(bool on);

static void *run_worker_body(void *p);

void *run_worker(void *p) {
    RunReq *r = static_cast<RunReq *>(p);
    const bool rt = r->realtime && nv_bt_realtime_hold;
    if (rt) nv_bt_realtime_hold(true);
    void *res = run_worker_body(p);
    if (rt) nv_bt_realtime_hold(false);
    return res;
}

static void *run_worker_body(void *p) {
    RunReq *r = static_cast<RunReq *>(p);
    r->ok = false; r->err[0] = '\0';
#if CONFIG_WAMR_ENABLE_SHARED_MEMORY
    // Threads the app starts itself (wasi-libc pthread_create -> WAMR "thread-spawn" -> pthread_create
    // on THIS thread) take their attributes from this thread's esp_pthread config (WAMR's espidf_thread.c
    // keeps it and only moves the stack to PSRAM). Without it they would get the defaults: priority 5,
    // above the LVGL SW draw units, any core. ARCADIA Band runs its audio engine in one: pinned to core 0,
    // AWAY from taskLVGL (core 1, priority 6: nv_hal.cpp) and nv_touch (core 1, priority 7), which preempted
    // it for a whole frame (blocks of 23-47 ms measured on core 1 at priority 4); priority 5, above the
    // LVGL draw units (3) and this worker (2). Wi-Fi/SDIO (esp_hosted, priority 23) and lwIP float on
    // both cores and stay above it. The app's threads also carry its user data (thread_manager.c), so
    // they may call the nv_* the app is allowed to (nv_net_send: lwIP sockets are thread-safe).
    {
        esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
        cfg.stack_size       = 32 * 1024;
        cfg.stack_alloc_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
        cfg.prio             = 5;
        cfg.pin_to_core      = 0;
        cfg.thread_name      = "wasm_thread";
        esp_pthread_set_cfg(&cfg);
    }
#endif

    // Bytecode: WAMR loads from a MUTABLE buffer (fast-interp rewrites opcodes in place) -> copy
    // per run. An AOT image is never written by the loader: its code is copied into executable
    // PSRAM and, with wasm_binary_freeable, the strings and data it keeps too. So it loads straight
    // from the bytes exec_start read, which are freed right after: the image sits in PSRAM once
    // instead of three times (file bytes + this copy + the code). ScummVM's 8 MB AOT with a 10 MB
    // heap did not fit in ~20 MB before.
    const bool is_aot = r->mod_size >= 4 && !memcmp(r->mod, "\0aot", 4);
    uint8_t stackbuf[128];
    // PSRAM explicitly: a plain malloc under 16 KB pins the module in internal SRAM for the whole run.
    uint8_t *buf = is_aot ? const_cast<uint8_t *>(r->mod)
                 : r->mod_size <= sizeof(stackbuf) ? stackbuf
                 : (uint8_t *)heap_caps_malloc(r->mod_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool borrowed = is_aot;   // buf is the Exec's own copy (r->mod): never freed here
    if (!is_aot && r->code_blk) { heap_caps_free(r->code_blk); r->code_blk = nullptr; }
    struct MemBlkGuard {   // a placed memory block no instance took (load failed before instantiate)
        RunReq *r;
        ~MemBlkGuard() { if (r->mem_blk) { heap_caps_free(r->mem_blk); r->mem_blk = nullptr; } }
    } mem_guard{r};
    if (!buf) { set_err(r->err, sizeof r->err, "oom"); goto done; }
    if (!is_aot) {
        memcpy(buf, r->mod, r->mod_size);
        if (r->w4) nv_w4_prepare_module(buf, r->mod_size);   // template carts: hide the WASI reactor ABI
    }

    {
        char ebuf[128] = "";
        wasm_module_t module;
        if (is_aot) {
            LoadArgs la = {};
            la.name = const_cast<char *>("");
            la.wasm_binary_freeable = true;
            s_aot_fail_size = 0;
            s_aot_tracing = true;
            if (r->code_blk) os_mmap_set_exec_handoff(r->code_blk, r->code_size);   // the code goes there
            module = wasm_runtime_load_ex(buf, r->mod_size, &la, ebuf, sizeof(ebuf));
            if (void *unused = os_mmap_set_exec_handoff(nullptr, 0)) heap_caps_free(unused);   // not taken
            r->code_blk = nullptr;
            s_aot_tracing = false;
            if (!module) log_frag(r->tag, "aot rejected");
            if (!module && s_aot_fail_size)
                NV_LOGW(TAG, "%s: no room for a %u KB block of its app.aot: PSRAM free %u KB, largest block %u KB",
                        r->tag, (unsigned)(s_aot_fail_size / 1024),
                        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
                        (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
            if (!module && r->fallback && r->ex && !r->mem_blk) {
                // The app.wasm runs instead: the block placed for the AOT memory (top of PSRAM) holds
                // the interpreter's memory, rather than a fresh one at the bottom.
                pthread_mutex_lock(&r->ex->lock);
                if (r->ex->bytes && r->ex->bytes == r->mod) { r->mem_blk = r->ex->bytes; r->ex->bytes = nullptr; }
                pthread_mutex_unlock(&r->ex->lock);
            }
            release_module_bytes(r, module != nullptr);   // loaded: the block becomes the memory
            buf = nullptr;
        } else {
            module = wasm_runtime_load(buf, r->mod_size, ebuf, sizeof(ebuf));
        }
        if (!module && r->fallback) {
            // app.aot rejected (built by an older wamrc, feature mismatch, no memory for its
            // code): run the portable app.wasm rather than failing the launch.
            NV_LOGW(TAG, "%s: app.aot rejected (%s), falling back to app.wasm", r->tag, ebuf);
            uint8_t *wb = nullptr;
            size_t wn = 0;
            if (!read_module(r->fallback, &wb, &wn)) {
                if (buf && buf != stackbuf && !borrowed) free(buf);
                borrowed = false;
                buf = wb;
                ebuf[0] = '\0';
                if (r->w4) nv_w4_prepare_module(buf, (uint32_t)wn);
                module = wasm_runtime_load(buf, (uint32_t)wn, ebuf, sizeof(ebuf));
            }
        }
        if (!module) {
            set_err(r->err, sizeof r->err, ebuf[0] ? ebuf : "load failed");
            goto free_buf;
        }

#if CONFIG_WAMR_ENABLE_LIBC_WASI
        // A wasi-sdk guest: stdio -> this run's output, "/" -> its own data folder (fs permission
        // only). `wasi` must outlive the instance (WAMR reads its strings while instantiating).
        nv_wasi_run_t wasi;
        wasi.active = false;
        wasi.fd_in = wasi.fd_out = wasi.fd_err = -1;
        const bool is_wasi = nv_wasi_module_uses_wasi(module);
        nv_wasi_opts_t wopts;
        wopts.app_id     = r->ex ? r->ex->app.id : "demo";
        wopts.allow_fs   = (r->perms & NV_WPERM_FS) != 0;
        wopts.allow_home = (r->perms & NV_WPERM_HOME) != 0;
        wopts.console    = r->console;
        wopts.args       = r->args;
        wopts.engine_id  = (r->ex && r->ex->app.engine[0]) ? r->ex->app.engine : nullptr;   // ABI v14
        wopts.cwd        = r->console && s_console.cwd[0] ? s_console.cwd : nullptr;
        // ABI v7 grant (the file the run was opened on): a console run sees that file's folder
        char open_dir[NV_WASI_PATH_CAP] = "";
        if (r->console && s_grant.path[0] && strlen(s_grant.path) < sizeof open_dir) {
            snprintf(open_dir, sizeof open_dir, "%s", s_grant.path);
            char *slash = strrchr(open_dir, '/');
            if (slash && slash != open_dir) *slash = '\0';
            else open_dir[0] = '\0';
        }
        wopts.open_dir   = open_dir[0] ? open_dir : nullptr;
        // a full-screen program run with no screen (ANIMA, a pipe) sees a dumb terminal: curses
        // then stops at once instead of drawing into a capture nobody can answer
        wopts.tty        = r->console && r->ex && r->ex->app.tty && s_console.cols > 0 && s_console.rows > 0;
        wopts.cols       = s_console.cols;
        wopts.rows       = s_console.rows;
        if (is_wasi && !nv_wasi_prepare(&wasi, module, &wopts, wasi_sink, r, ebuf, sizeof(ebuf))) {
            set_err(r->err, sizeof r->err, ebuf);
            wasm_runtime_unload(module);
            goto free_buf;
        }
#endif
        InstantiationArgs ia;
        memset(&ia, 0, sizeof ia);
        ia.default_stack_size     = r->stack_size;
        ia.host_managed_heap_size = r->heap_size;
        // An nv-ABI module may still memory.grow up to its own declared maximum (up to 4 GB): the
        // ram_budget the broker reserved caps it too. WAMR keeps the module's initial size when
        // that is larger, and adds the host heap on top of both.
        ia.max_memory_pages       = (r->heap_size + 65535) / 65536;
#if CONFIG_WAMR_ENABLE_LIBC_WASI
        // wasi-libc brings its own malloc inside linear memory, so no host-managed app heap; the
        // manifest ram_budget caps memory.grow instead (never below the module's initial size).
        if (is_wasi) {
            ia.host_managed_heap_size = 0;
            ia.max_memory_pages       = (r->heap_size + 65535) / 65536;
        }
#endif
        // A WASM-4 cart gets exactly its 64 KB console memory: no host heap appended and no growth,
        // since the console state lives at fixed offsets the host keeps pointers into.
        if (r->w4) {
            ia.host_managed_heap_size = 0;
            ia.max_memory_pages       = 1;
        }
        NV_LOGI(TAG, "%s: instantiate, PSRAM free %u KB, largest block %u KB", r->tag,
                (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
                (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
        // An app run from the UI keeps the whole handoff block as room to grow in place: the
        // broker already reserved its ram_budget. A console program (Terminal, the sc-im engine of
        // Fogli) only gets its start size and gives the rest back to the system.
        if (r->mem_blk) {   // interpreter run: its memory goes where exec_start placed it
            if (void *prev = os_mmap_set_handoff(r->mem_blk, heap_caps_get_allocated_size(r->mem_blk)))
                heap_caps_free(prev);
            r->mem_blk = nullptr;
        }
        os_mmap_set_handoff_keep(!r->console);
        wasm_module_inst_t inst = wasm_runtime_instantiate_ex(module, &ia, ebuf, sizeof(ebuf));
        os_mmap_set_handoff_keep(false);
        if (void *unused = os_mmap_set_handoff(nullptr, 0)) heap_caps_free(unused);   // not taken
        if (!inst) {
            set_err(r->err, sizeof r->err, ebuf[0] ? ebuf : "instantiate failed");
#if CONFIG_WAMR_ENABLE_LIBC_WASI
            nv_wasi_finish(&wasi);
#endif
            wasm_runtime_unload(module);
            goto free_buf;
        }

        // Publish the live instance so nv_wasm_exec_abort_run can wasm_runtime_terminate it. If an
        // abort raced in before we got here, terminate right away.
        if (r->ex) {
            pthread_mutex_lock(&r->ex->lock);
            r->ex->inst = inst;
            const bool aborted = r->ex->abort_req;
            pthread_mutex_unlock(&r->ex->lock);
            if (aborted) wasm_runtime_terminate(inst);
        }

        wasm_function_inst_t func = wasm_runtime_lookup_function(inst, r->fn);
#if CONFIG_WAMR_ENABLE_LIBC_WASI
        if (!func && is_wasi) func = wasm_runtime_lookup_function(inst, "_start");   // WASI command
#endif
        if (!func) {
            set_err(r->err, sizeof r->err, "export not found");
        } else {
            wasm_exec_env_t env = wasm_runtime_create_exec_env(inst, r->stack_size);
            if (!env) {
                set_err(r->err, sizeof r->err, "exec env failed");
            } else {
                wasm_runtime_set_user_data(env, r);   // host imports read perms + sinks
                // A console run that dies "native stack overflow" is reported with where its stack was
                // (below): seen on the first headless run of some ANIMA chats on 1.2.109, while zim uses
                // ~1 KB of the 256 KB (docs/ZIM_READER_PLAN.md 4c) - a boundary problem, not a deep call.
                uint8_t *con_base = nullptr;
                uintptr_t con_sp = 0;
                if (r->console) {
                    uint8_t *base = os_thread_get_stack_boundary();
                    if (base) wasm_runtime_set_native_stack_boundary(env, base + kConsoleStackGuard);
                    uint8_t probe = 0;
                    con_base = base;
                    con_sp = (uintptr_t)&probe;
                }
                // Cap total opcodes so a runaway console app traps promptly. Games run their own
                // frame loop indefinitely, so they get NO cap — gfx_present() is the cooperative
                // stop point, and since THREAD_MGR (wamr CMakeLists) nv_wasm_exec_abort_run() is the
                // forcible one: terminate() spreads the TERMINATE suspend flag, which the
                // interpreter checks at every br/call, so even a while(1){} dies in microseconds.
                // A console program (a REPL waiting on stdin, a long script) is stopped by the user.
                wasm_runtime_set_instruction_count_limit(env, (r->game || r->console) ? -1 : kInstrBudget);
                if (r->w4) {
                    w4_loop(r, inst, env, func);   // sets r->ok / r->err itself
                } else if (call_checked(env, inst, func, r->argc, r->argv, 4)) {
                    r->ok = true;
                } else {
                    const char *ex = wasm_runtime_get_exception(inst);
#if CONFIG_WAMR_ENABLE_LIBC_WASI
                    uint32_t code = 0;
                    if (is_wasi && nv_wasi_exited(inst, &code)) {   // exit(): ends the command
                        if (code == 0) r->ok = true;
                        else snprintf(r->err, sizeof r->err, "exit code %u", (unsigned)code);
                    } else
#endif
                    set_err(r->err, sizeof r->err, ex ? ex : "call trapped");
                }
                if (r->console) {
                    const char *ex = wasm_runtime_get_exception(inst);
                    if (ex && strstr(ex, "native stack"))   // free-min high = a wrong boundary, low = real use
                        NV_LOGW(TAG, "%s: native stack overflow on %s: sp=0x%08x base=%p boundary=%p free-min=%u B",
                                r->tag, pcTaskGetName(nullptr), (unsigned)con_sp, (void *)con_base,
                                (void *)(con_base ? con_base + kConsoleStackGuard : nullptr),
                                (unsigned)uxTaskGetStackHighWaterMark(nullptr));
                }
                wasm_runtime_destroy_exec_env(env);
            }
        }

        if (r->ex) {   // retire the instance handle BEFORE tearing it down
            pthread_mutex_lock(&r->ex->lock);
            r->ex->inst = nullptr;
            // A detached terminate_task (from abort) may still be inside wasm_runtime_terminate() on
            // this inst — wait it out before deinstantiate() frees it, or that task would touch freed
            // memory. terminate() returns once our guest call has trapped (which just happened), so
            // this is a brief spin. (The old code held the lock across terminate to get this ordering;
            // that's exactly what deadlocked the UI, so instead we drain the counter here off-lock.)
            while (r->ex->term_pending > 0) {
                pthread_mutex_unlock(&r->ex->lock);
                vTaskDelay(pdMS_TO_TICKS(2));
                pthread_mutex_lock(&r->ex->lock);
            }
            pthread_mutex_unlock(&r->ex->lock);
        }
        wasm_runtime_deinstantiate(inst);
#if CONFIG_WAMR_ENABLE_LIBC_WASI
        nv_wasi_finish(&wasi);
#endif
        wasm_runtime_unload(module);
        // ABI v9: the 3D scene belongs to this run. Freed here, on the worker, after the guest can
        // no longer call in — the only thread that ever touches the engine.
        vx_close();
        voxel_close();     // ABI v20: the terrain world belongs to the run too
        app_pcm_close();   // ABI v10: a stream the guest left open ends with the run
        nv_wsnd_shutdown(); // ABI v15: the run's voices and decoded sounds go with it
        for (int i = 0; i < NV_PAD_MAX; i++) nv_pad_rumble(i, 0, 0, 0);   // ABI v11: no motor left running
        if (s_mouse_captured) { nv_hid_host_mouse_capture(false); s_mouse_captured = false; }   // ABI v14
    }

free_buf:
    if (buf && buf != stackbuf && !borrowed) free(buf);
done:
    if (r->ex) {
        Exec *ex = r->ex;
        pthread_mutex_lock(&ex->lock);
        ex->elapsed_ms = (uint32_t)((esp_timer_get_time() - ex->t_start_us) / 1000);
        ex->state = NV_WRUN_DONE;
        pthread_mutex_unlock(&ex->lock);
    }
    return nullptr;
}

// Run a module export on a dedicated pthread (WAMR pthread_self requirement). Blocks until done.
// Synchronous demo path only — installed apps go through nv_wasm_exec_start.
bool run_on_pthread(RunReq *r, char *err, size_t err_n) {
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, kWorkerNativeStk);
    worker_stack_to_psram(kWorkerNativeStk);
    int rc = pthread_create(&t, &at, run_worker, r);
    pthread_attr_destroy(&at);
    if (rc != 0) { set_err(err, err_n, "worker thread failed"); return false; }
    pthread_join(t, nullptr);
    if (!r->ok) set_err(err, err_n, r->err[0] ? r->err : "run failed");
    return r->ok;
}

// Place the WASM worker's (large) stack in PSRAM: internal SRAM runs as low as ~30 KB contiguous
// with Wi-Fi/LVGL up, too little for a 48 KB stack, so an internal-stack pthread_create fails
// ("worker thread failed"). PSRAM has tens of MB free and the interpreter never runs with flash
// cache disabled, so an external stack is safe here. Must be set on the calling thread right
// before pthread_create.
void worker_stack_to_psram(size_t stack) {
    esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
    cfg.stack_size       = stack;
    cfg.stack_alloc_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    cfg.thread_name      = "wasm_worker";
    // Prio 2, BELOW the LVGL SW draw units (prio 3): the pthread default (5) let the interpreter
    // preempt the very draw workers the prio-6 LVGL task blocks on — full-UI freezes during heavy
    // game frames. The worker is pure CPU-bound background work; nothing waits on it synchronously.
    cfg.prio             = 2;
    esp_pthread_set_cfg(&cfg);
}

void req_defaults(RunReq *r) {
    memset(r, 0, sizeof(*r));
    r->heap_size  = 8 * 1024;
    r->stack_size = 8 * 1024;
    r->game       = false;
    snprintf(r->tag, sizeof r->tag, "%s", "wasmapp");
}

}  // namespace

// ABI v20 helpers for nv_wasm_vs.cpp (declared in nv_wasm_net.h).
bool nv_wasm_app_asset(const char *name, const char *sub, const char *ext, char *out, size_t n) {
    return asset_path(name, sub, ext, out, n);
}

uint16_t *nv_wasm_gfx_frame_target(int *w, int *h, int *rot) {
    if (!s_gfx.open || !s_gfx.buf[s_gfx.draw_idx]) return nullptr;
    mark_dirty(0, 0, s_gfx.w, s_gfx.h);
    *w = s_gfx.w; *h = s_gfx.h; *rot = s_gfx.rot;
    return gfx_dst();
}


// ABI v12 (nv_wasm_net.cpp): the permissions of the run executing `env`.
uint32_t nv_wasm_env_perms(wasm_exec_env_t env) {
    const RunReq *r = req_of(env);
    return r ? r->perms : 0;
}

const char *nv_wasm_env_app_id(wasm_exec_env_t env) {
    const RunReq *r = req_of(env);
    return r && r->ex ? r->ex->app.id : "";
}

// WAMR allocator -> PSRAM, 16-byte aligned. Two constraints together:
//  1) Plain malloc pulls from internal SRAM, whose largest free block is only ~31KB under normal
//     load, so per-run allocations (exec-env stack, instance structs) intermittently failed as
//     internal fragmented -> route to the 25MB+ of PSRAM.
//  2) WAMR's ems app-heap requires its control struct to be 8-byte aligned, but heap_caps_malloc on
//     PSRAM only guarantees 4-byte -> ~50% of runs died "init app heap failed / heap init struct buf
//     not 8-byte aligned". heap_caps_aligned_alloc(16, ...) fixes that.
// free() and heap_caps_free() handle aligned allocations on IDF 5.x; realloc is done by hand (there
// is no aligned realloc) using the block's queried size, so alignment is preserved across grows.
static void *wamr_malloc(unsigned int size) {
    void *p = heap_caps_aligned_alloc(16, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) p = heap_caps_aligned_alloc(16, size, MALLOC_CAP_8BIT);   // fall back to internal
    return p;
}
static void wamr_free(void *ptr) { if (ptr) heap_caps_free(ptr); }
static void *wamr_realloc(void *ptr, unsigned int size) {
    if (!ptr) return wamr_malloc(size);
    void *np = wamr_malloc(size);
    if (!np) return nullptr;
    size_t old = heap_caps_get_allocated_size(ptr);
    memcpy(np, ptr, old < size ? old : size);
    heap_caps_free(ptr);
    return np;
}

// Broker reclaim: between runs the runtime keeps the canvas double buffer (up to 2.4 MB) and the
// asset cache for a fast relaunch. A RAM-heavy app (camera: 4×4 MB contiguous PSRAM) matters more —
// drop them when no app is running. Fail-closed: mid-run, frees nothing.
static size_t wasm_reclaim(void *) {
    // Closing a game aborts its run, which then parks in DONE until someone collects it — nobody
    // does once the game view is gone, so the run kept its canvas marked open and this reclaim
    // freed nothing (the camera was refused after any game). The broker runs from an app launch,
    // after the previous app was torn down, so no owner is left waiting for the result (same
    // reasoning as nv_wasm_uninstall).
    // A run still winding down after its abort (a game closed straight into another launch) holds
    // its whole linear memory for a moment more: wait for it (bounded) instead of letting the
    // broker refuse the new app with "not enough memory" while that memory is about to come back.
    for (int i = 0; i < 150; i++) {   // <= 3 s
        pthread_mutex_lock(&s_exec.lock);
        const bool stopping = s_exec.state == NV_WRUN_RUNNING && s_exec.abort_req;
        pthread_mutex_unlock(&s_exec.lock);
        if (!stopping) break;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    nv_wasm_exec_collect(nullptr, nullptr, nullptr, 0);
    size_t freed = 0;
    pthread_mutex_lock(&s_exec.lock);
    if (s_exec.state == NV_WRUN_IDLE && !s_gfx.open) {
        for (int i = 0; i < 2; i++) {
            if (!s_gfx.buf[i]) continue;
            freed += (size_t)s_gfx.cap_px * 2;
            heap_caps_free(s_gfx.buf[i]);
            s_gfx.buf[i] = nullptr;
        }
        s_gfx.cap_px = 0;
        freed += img_cache_flush();
    }
    pthread_mutex_unlock(&s_exec.lock);
    return freed;
}

bool nv_wasm_init(void) {
    if (s_ready) return true;

    RuntimeInitArgs init;
    memset(&init, 0, sizeof(init));
    init.mem_alloc_type = Alloc_With_Allocator;
    init.mem_alloc_option.allocator.malloc_func  = (void *)wamr_malloc;
    init.mem_alloc_option.allocator.realloc_func = (void *)wamr_realloc;
    init.mem_alloc_option.allocator.free_func    = (void *)wamr_free;

    heap_caps_register_failed_alloc_callback(aot_alloc_failed);
    if (!wasm_runtime_full_init(&init)) {
        NV_LOGE(TAG, "wasm_runtime_full_init failed");
        return false;
    }
    // Publish the host import tables BEFORE any module instantiates.
    if (!wasm_runtime_register_natives("env", s_env_natives,
                                       sizeof(s_env_natives) / sizeof(s_env_natives[0])))
        NV_LOGW(TAG, "register_natives(env) failed");
    if (!wasm_runtime_register_natives("nv", s_nv_natives,
                                       sizeof(s_nv_natives) / sizeof(s_nv_natives[0])))
        NV_LOGW(TAG, "register_natives(nv) failed");
    nv_wasm_net_register();   // ABI v12: http_req / ws_* / mqtt_* / ha_* (nv_wasm_net.cpp)
    nv_wasm_dl_register();    // ABI v18: dl_* (nv_wasm_dl.cpp, the system downloader nv_dl)
    nv_wasm_vs_register();    // ABI v20: vs_* (nv_wasm_vs.cpp, the VoxelSpaceNG terrain engine)
    nv_wasm_jpeg_register();  // ABI v19: jpeg_info / jpeg_decode (nv_wasm_jpeg.cpp, the hardware decoder)


    nv_mem_reclaimer_add("wasm-caches", wasm_reclaim, nullptr);

#if CONFIG_WAMR_ENABLE_LIBC_WASI
    if (!nv_wasi_init()) NV_LOGW(TAG, "WASI VFS unavailable: WASI apps will fail to start");
#endif
    if (!nv_w4_init()) NV_LOGW(TAG, "WASM-4 imports unavailable: carts will fail to link");

    s_ready = true;
    NV_LOGI(TAG, "WAMR runtime up (interpreter), host ABI v%d", NV_WASM_ABI);
    return true;
}

bool nv_wasm_run_demo(int a, int b, int *out, char *err, size_t err_n) {
    if (!nv_wasm_init()) { set_err(err, err_n, "runtime init failed"); return false; }
    RunReq r;
    req_defaults(&r);
    r.mod = kAddWasm; r.mod_size = sizeof(kAddWasm); r.fn = "add";
    r.argv[0] = (uint32_t)a; r.argv[1] = (uint32_t)b; r.argc = 2;
    r.perms = NV_WPERM_LOG;
    bool ok = run_on_pthread(&r, err, err_n);
    if (ok) {
        if (out) *out = (int)r.argv[0];
        NV_LOGI(TAG, "demo add(%d,%d) = %d", a, b, (int)r.argv[0]);
    }
    return ok;
}

bool nv_wasm_run_app(char *err, size_t err_n) {
    if (!nv_wasm_init()) { set_err(err, err_n, "runtime init failed"); return false; }
    RunReq r;
    req_defaults(&r);
    r.mod = kAppWasm; r.mod_size = sizeof(kAppWasm); r.fn = "run";
    r.perms = NV_WPERM_LOG;
    bool ok = run_on_pthread(&r, err, err_n);
    if (ok) NV_LOGI(TAG, "app run() OK (called host_log)");
    return ok;
}

// ---- installed WASM apps (manifest v2 + SD) -----------------------------------------------------
namespace {

constexpr char kAppsDir[] = "/sdcard/apps";

uint32_t clamp_u32(uint32_t v, uint32_t lo, uint32_t hi) { return v < lo ? lo : (v > hi ? hi : v); }

bool id_valid(const char *id) {
    if (!id || !id[0]) return false;
    for (const char *p = id; *p; ++p) {
        const char c = *p;
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok) return false;
        if (p - id >= 31) return false;
    }
    return true;
}

uint32_t parse_perms(const cJSON *arr) {
    uint32_t p = 0;
    if (!cJSON_IsArray(arr)) return 0;
    const cJSON *it = nullptr;
    cJSON_ArrayForEach(it, arr) {
        if (!cJSON_IsString(it) || !it->valuestring) continue;
        const uint32_t bit = nv_wasm_perm_bit(it->valuestring);   // nv_wasm_perms.cpp
        if (bit) p |= bit;
        else NV_LOGW(TAG, "manifest: unknown permission '%s' (ignored)", it->valuestring);
    }
    return p;
}

uint32_t json_u32(const cJSON *root, const char *key, uint32_t def) {
    const cJSON *j = cJSON_GetObjectItem(root, key);
    return cJSON_IsNumber(j) && j->valuedouble >= 0 ? (uint32_t)j->valuedouble : def;
}

// ---- ABI v7 file associations ("opens", "file_types") -------------------------------------------
// Store manifests are untrusted: every token is validated strictly and copied into fixed buffers
// (overlong / malformed entries are skipped with a log line, never truncated into another value).

bool mime_tok_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '+' || c == '-';
}

// Normalize a MIME token into out (lowercased): "type/sub", or "type/*" when allow_star. Rejects
// "*/*" (an app may not claim every file), empty parts, other characters, and anything that
// doesn't fit out. Returns false (out = "") when invalid.
bool mime_norm(const char *in, bool allow_star, char *out, size_t n) {
    out[0] = '\0';
    if (!in || n < 4) return false;
    size_t k = 0, type_len = 0;
    bool slash = false;
    for (const char *p = in; *p; ++p) {
        if (k + 1 >= n) { out[0] = '\0'; return false; }
        char c = *p;
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c == '/') {
            if (slash || k == 0) { out[0] = '\0'; return false; }
            slash = true; type_len = k;
        } else if (c == '*') {
            // only as the whole subtype: "type/*"
            if (!allow_star || !slash || k != type_len + 1 || p[1]) { out[0] = '\0'; return false; }
        } else if (!mime_tok_char(c)) {
            out[0] = '\0'; return false;
        }
        out[k++] = c;
    }
    out[k] = '\0';
    if (!slash || k <= type_len + 1) { out[0] = '\0'; return false; }   // no subtype
    return true;
}

// "opens": up to NV_WASM_OPENS_MAX valid patterns, space-separated into out ("" = opens nothing).
void parse_opens(const cJSON *arr, const char *id, char *out, size_t n) {
    out[0] = '\0';
    if (!arr) return;
    if (!cJSON_IsArray(arr)) { NV_LOGW(TAG, "manifest %s: \"opens\" is not an array (ignored)", id); return; }
    size_t len = 0;
    int kept = 0;
    const cJSON *it = nullptr;
    cJSON_ArrayForEach(it, arr) {
        if (kept >= NV_WASM_OPENS_MAX) {
            NV_LOGW(TAG, "manifest %s: more than %d \"opens\" patterns (rest ignored)", id, NV_WASM_OPENS_MAX);
            break;
        }
        char m[80];
        const char *raw = (cJSON_IsString(it) && it->valuestring) ? it->valuestring : nullptr;
        if (!mime_norm(raw, true, m, sizeof m)) {
            NV_LOGW(TAG, "manifest %s: bad \"opens\" pattern '%.48s' (skipped)", id, raw ? raw : "?");
            continue;
        }
        const size_t k = strlen(m);
        if (len + (len ? 1 : 0) + k + 1 > n) {
            NV_LOGW(TAG, "manifest %s: \"opens\" list too long, '%s' skipped", id, m);
            continue;
        }
        if (len) out[len++] = ' ';
        memcpy(out + len, m, k + 1);
        len += k;
        kept++;
    }
}

// "file_types": up to NV_WASM_FILE_TYPES_MAX {"ext","mime","kind"} objects the app teaches the OS.
void parse_file_types(const cJSON *arr, const char *id, nv_wasm_app_t *out) {
    static const char *const kKinds[] = { "text", "image", "audio", "video", "app", "archive", "other" };
    out->n_file_types = 0;
    if (!arr) return;
    if (!cJSON_IsArray(arr)) { NV_LOGW(TAG, "manifest %s: \"file_types\" is not an array (ignored)", id); return; }
    const cJSON *it = nullptr;
    cJSON_ArrayForEach(it, arr) {
        if (out->n_file_types >= NV_WASM_FILE_TYPES_MAX) {
            NV_LOGW(TAG, "manifest %s: more than %d \"file_types\" (rest ignored)", id, NV_WASM_FILE_TYPES_MAX);
            break;
        }
        auto &ft = out->file_types[out->n_file_types];
        memset(&ft, 0, sizeof ft);
        const cJSON *je = cJSON_IsObject(it) ? cJSON_GetObjectItem(it, "ext")  : nullptr;
        const cJSON *jm = cJSON_IsObject(it) ? cJSON_GetObjectItem(it, "mime") : nullptr;
        const cJSON *jk = cJSON_IsObject(it) ? cJSON_GetObjectItem(it, "kind") : nullptr;
        const char *ext  = (cJSON_IsString(je) && je->valuestring) ? je->valuestring : nullptr;
        const char *mime = (cJSON_IsString(jm) && jm->valuestring) ? jm->valuestring : nullptr;
        // ext: [a-z0-9]{1,11}, lowercased, no dot
        bool ok = ext && ext[0];
        size_t k = 0;
        for (const char *p = ext; ok && *p; ++p) {
            char c = *p;
            if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
            if (k + 1 >= sizeof ft.ext || !((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) ok = false;
            else ft.ext[k++] = c;
        }
        if (ok) ft.ext[k] = '\0';
        if (!ok || !mime_norm(mime, false, ft.mime, sizeof ft.mime)) {
            NV_LOGW(TAG, "manifest %s: bad \"file_types\" entry '%.16s' / '%.48s' (skipped)", id,
                    ext ? ext : "?", mime ? mime : "?");
            memset(&ft, 0, sizeof ft);
            continue;
        }
        snprintf(ft.kind, sizeof ft.kind, "%s", "other");
        if (cJSON_IsString(jk) && jk->valuestring) {
            bool known = false;
            for (const char *kd : kKinds)
                if (!strcasecmp(jk->valuestring, kd)) { snprintf(ft.kind, sizeof ft.kind, "%s", kd); known = true; break; }
            if (!known) NV_LOGW(TAG, "manifest %s: unknown kind '%.16s' for .%s (using \"other\")", id, jk->valuestring, ft.ext);
        }
        out->n_file_types++;
    }
}

// Read a manifest.json + fill an app record. Returns false if it isn't a usable app.
bool read_manifest(const char *dir, const char *id, nv_wasm_app_t *out) {
    if (!id_valid(id)) return false;
    char path[192];
    snprintf(path, sizeof path, "%s/%s/manifest.json", dir, id);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    // 8 KB heap (PSRAM): the store accepts manifests up to 8 KB, and the old 1 KB stack buffer
    // truncated anything bigger into "Installed files are invalid" (files left on the card).
    const size_t kJsonCap = 8192;
    char *json = (char *)heap_caps_malloc(kJsonCap + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!json) { fclose(f); return false; }
    size_t n = fread(json, 1, kJsonCap, f);
    fclose(f);
    json[n] = '\0';

    cJSON *root = cJSON_Parse(json);
    heap_caps_free(json);
    if (!root) return false;

    memset(out, 0, sizeof(*out));
    const cJSON *jn = cJSON_GetObjectItem(root, "name");
    {   // "names": {"en": ..., "it": ...}: the UI language's name on the tile, else "name"
        static const char *const kCode[NV_LANG_COUNT] = {"en", "it", "es", "fr", "de"};
        const int l = (int)nv_i18n_get_lang();
        const cJSON *jns = cJSON_GetObjectItem(root, "names");
        const cJSON *jl = cJSON_IsObject(jns) && l >= 0 && l < (int)NV_LANG_COUNT ? cJSON_GetObjectItem(jns, kCode[l]) : nullptr;
        if (cJSON_IsString(jl) && jl->valuestring && jl->valuestring[0]) jn = jl;
    }
    const cJSON *jv = cJSON_GetObjectItem(root, "version");
    const cJSON *je = cJSON_GetObjectItem(root, "entry");
    snprintf(out->id, sizeof out->id, "%s", id);
    snprintf(out->name, sizeof out->name, "%s",
             (cJSON_IsString(jn) && jn->valuestring) ? jn->valuestring : id);
    snprintf(out->version, sizeof out->version, "%s",
             (cJSON_IsString(jv) && jv->valuestring) ? jv->valuestring : "?");
    snprintf(out->entry, sizeof out->entry, "%s",
             (cJSON_IsString(je) && je->valuestring) ? je->valuestring : "run");
    out->ram_budget = clamp_u32(json_u32(root, "ram_budget", 256u * 1024), kMinHeap, kMaxHeap);
    out->stack_kb   = clamp_u32(json_u32(root, "stack_kb", kDefStackKb), kMinStackKb, kMaxStackKb);
    out->net_realtime = cJSON_IsTrue(cJSON_GetObjectItem(root, "net_realtime"));
    out->timeout_ms = clamp_u32(json_u32(root, "timeout_ms", kDefTimeoutMs),
                                kMinTimeoutMs, kMaxTimeoutMs);
    out->abi        = json_u32(root, "abi", 1);
    out->perms      = parse_perms(cJSON_GetObjectItem(root, "permissions"));
    parse_opens(cJSON_GetObjectItem(root, "opens"), id, out->opens, sizeof out->opens);   // ABI v7
    parse_file_types(cJSON_GetObjectItem(root, "file_types"), id, out);
    out->canvas_w   = json_u32(root, "canvas_w", 0);
    out->canvas_h   = json_u32(root, "canvas_h", 0);
    // Same clamp gfx_open applies to the allocation (0 = "default" stays 0). The Apps game view
    // used to bind its lv_canvas with the raw manifest size: 4096x4096 made LVGL read 32 MB.
    if (out->canvas_w) out->canvas_w = clamp_u32(out->canvas_w, 16, 1024);
    if (out->canvas_h) out->canvas_h = clamp_u32(out->canvas_h, 16, 600);
    {   // ABI v9: "canvas_scale" — how the game view maps the canvas onto the panel
        const cJSON *cs = cJSON_GetObjectItem(root, "canvas_scale");
        const char *v = (cJSON_IsString(cs) && cs->valuestring) ? cs->valuestring : "";
        out->canvas_scale = !strcmp(v, "fit")     ? NV_WASM_SCALE_FIT
                          : !strcmp(v, "stretch") ? NV_WASM_SCALE_STRETCH
                          : !strcmp(v, "zoom")    ? NV_WASM_SCALE_ZOOM : NV_WASM_SCALE_NONE;
    }
    // WASM-4 cart: the OS is the console, so the flag alone makes it a full-screen gfx game whose
    // entry is update() (w4_loop also calls start() once).
    out->w4 = cJSON_IsTrue(cJSON_GetObjectItem(root, "wasm4"));
    // A terminal program (WASI command with stdin): the Terminal runs it, not a launcher panel.
    out->console = cJSON_IsTrue(cJSON_GetObjectItem(root, "console"));
    // ...that owns the whole screen (curses): see "tty" in nv_wasm.h.
    out->tty = out->console && cJSON_IsTrue(cJSON_GetObjectItem(root, "tty"));
    out->no_home = cJSON_IsFalse(cJSON_GetObjectItem(root, "home"));
    // Dependencies: "requires": {"<id>": "<min version>", ...} — ids are package/component ids,
    // versions dotted numbers. Anything malformed is dropped (and logged): an app whose requirement
    // can't be read must not look satisfied, so a bad entry keeps its id with version "999".
    out->n_deps = 0;
    const cJSON *rq = cJSON_GetObjectItem(root, "requires");
    if (cJSON_IsObject(rq)) {
        const cJSON *d = nullptr;
        cJSON_ArrayForEach(d, rq) {
            if (out->n_deps >= NV_WASM_DEPS_MAX) { NV_LOGW(TAG, "%s: too many requires, extra ignored", id); break; }
            if (!d->string || !id_valid(d->string)) continue;
            const char *v = cJSON_IsString(d) && d->valuestring ? d->valuestring : "";
            bool ok = v[0] && strlen(v) < sizeof out->deps[0].version;
            for (const char *p = v; *p && ok; p++) ok = (*p >= '0' && *p <= '9') || *p == '.';
            nv_wasm_dep_t *dep = &out->deps[out->n_deps++];
            snprintf(dep->id, sizeof dep->id, "%s", d->string);
            snprintf(dep->version, sizeof dep->version, "%s", ok ? v : "999");
        }
    }
    // "kind": "library" — a shared package (assets, data) other apps require; no tile, never run.
    const char *kind = cJSON_IsString(cJSON_GetObjectItem(root, "kind"))
                     ? cJSON_GetObjectItem(root, "kind")->valuestring : "";
    out->library = kind && !strcmp(kind, "library");
    {
        const cJSON *sg = cJSON_GetObjectItem(root, "system_gestures");
        out->no_gestures = cJSON_IsFalse(sg);
    }
    if (out->w4) {
        out->perms   |= NV_WPERM_GFX;
        if (out->abi < 2) out->abi = 2;
        out->canvas_w = kW4CanvasW;
        out->canvas_h = kW4CanvasH;
        out->canvas_scale = NV_WASM_SCALE_NONE;   // the console upscales the cart itself
        snprintf(out->entry, sizeof out->entry, "%s", "update");
    }
    // ABI v14 "engine": run another package's module (it must be declared in "requires", so the
    // store installs it first and the runner checks its version before starting).
    out->engine[0] = '\0';
    const cJSON *je_eng = cJSON_GetObjectItem(root, "engine");
    if (const char *eng = cJSON_IsString(je_eng) ? je_eng->valuestring : nullptr) {
        bool declared = false;
        for (int i = 0; i < out->n_deps && !declared; i++) declared = !strcmp(out->deps[i].id, eng);
        if (!id_valid(eng) || !strcmp(eng, id) || !declared || out->library || out->w4) {
            NV_LOGW(TAG, "%s: \"engine\" must name a package listed in \"requires\"", id);
            cJSON_Delete(root);
            return false;
        }
        snprintf(out->engine, sizeof out->engine, "%s", eng);
    }
    // Store category: the manifest's, else the sidecar the store writes at install (8.3 name).
    out->category[0] = '\0';
    const cJSON *jc = cJSON_GetObjectItem(root, "category");
    if (cJSON_IsString(jc) && jc->valuestring) snprintf(out->category, sizeof out->category, "%s", jc->valuestring);
    else {
        char cp[96];
        snprintf(cp, sizeof cp, "/sdcard/apps/%s/category", id);
        if (FILE *cf = fopen(cp, "r")) {
            if (fgets(out->category, sizeof out->category, cf)) out->category[strcspn(out->category, "\r\n ")] = '\0';
            fclose(cf);
        }
    }
    // ABI v14 "args": argv[1..] for WASI runs, joined into one quoted command line.
    out->args[0] = '\0';
    const cJSON *av = cJSON_GetObjectItem(root, "args");
    if (cJSON_IsArray(av)) {
        size_t n = 0;
        const cJSON *a = nullptr;
        cJSON_ArrayForEach(a, av) {
            const char *v = cJSON_IsString(a) ? a->valuestring : nullptr;
            if (!v || !*v || strchr(v, '"') || strchr(v, '\'') ||
                n + strlen(v) + 4 >= sizeof out->args) {
                NV_LOGW(TAG, "%s: \"args\" entry refused (quotes, empty or too long)", id);
                out->args[0] = '\0';
                break;
            }
            n += (size_t)snprintf(out->args + n, sizeof out->args - n, "%s\"%s\"", n ? " " : "", v);
        }
    }
    snprintf(out->wasm_path, sizeof out->wasm_path, "%s/%s/app.wasm", dir, out->engine[0] ? out->engine : id);
    cJSON_Delete(root);

    struct stat st;
    // An app must have its module alongside; a library is data only (it may ship no code at all);
    // an engine package runs another package's module (missing engine = the runner says so).
    return out->library || out->engine[0] || stat(out->wasm_path, &st) == 0;
}

}  // namespace

// ---- dependencies ("requires") ------------------------------------------------------------------
const char *nv_wasm_sys_component(const char *id) {
    if (!id) return nullptr;
    if (!strcmp(id, "vertice")) return VX_VERSION;          // the 3D engine (ABI v9 nv.vx_*)
#if CONFIG_WAMR_ENABLE_LIBC_WASI
    // "wasi" 1.1 (1.1.140): files bigger than free PSRAM open (WAMR readlinkat_dup fix) and AOT
    // float -> int64 helpers. Apps with big data files require it.
    // 1.3: engine packages see their own package folder read-only as "/package" and the store
    // installs their signed app.lpk there (Lua apps start without a download).
    if (!strcmp(id, "wasi")) return "1.3";   // 1.1: big files (1.1.139); 1.2: AOT loaded once, library modules (1.1.141)
#endif
    if (!strcmp(id, "wasm4")) return "1.0";
    return nullptr;
}

// Store apps the OS itself relies on (the Terminal names them in its help), plus everyday tools
// (QR codes, unit conversions) every board should have. The store installs
// them on its own when they are missing (nv_appstore_system_start) and they can't be uninstalled.
static const char *const kSystemApps[] = { "lua", "js", "sqlite3", "qrencode", "units", "eigenmath",
                                           "dateutils", "html2text", "lowdown", "zstd", "pdfio", "python",
                                           "zim", "sc-im", "wordgrinder" };

bool nv_wasm_is_system_app(const char *id) {
    if (!id) return false;
    for (const char *s : kSystemApps) if (!strcmp(s, id)) return true;
    return false;
}

int nv_wasm_system_apps(const char *const **ids) {
    if (ids) *ids = kSystemApps;
    return (int)(sizeof kSystemApps / sizeof kSystemApps[0]);
}

// Display name of a dependency id: system components have product names, packages show their id
// (the Store shows catalog names; an uninstalled package has nothing better here).
const char *nv_wasm_dep_name(const char *id) {
    if (!strcmp(id, "vertice")) return "Vertice";
    if (!strcmp(id, "wasi")) return "WASI";
    if (!strcmp(id, "wasm4")) return "WASM-4";
    return id;
}

bool nv_wasm_version_ge(const char *have, const char *want) {
    int a[4] = {0, 0, 0, 0}, b[4] = {0, 0, 0, 0};
    sscanf(have ? have : "", "%d.%d.%d.%d", &a[0], &a[1], &a[2], &a[3]);
    sscanf(want ? want : "", "%d.%d.%d.%d", &b[0], &b[1], &b[2], &b[3]);
    for (int i = 0; i < 4; i++) if (a[i] != b[i]) return a[i] > b[i];
    return true;
}

bool nv_wasm_requires_met(const nv_wasm_app_t *a, char *err, size_t n) {
    if (err && n) err[0] = '\0';
    if (!a) return false;
    for (int i = 0; i < a->n_deps; i++) {
        const nv_wasm_dep_t *d = &a->deps[i];
        const char *sys = nv_wasm_sys_component(d->id);
        if (sys) {
            if (nv_wasm_version_ge(sys, d->version)) continue;
            if (err) snprintf(err, n, "system:%s %s", d->id, d->version);
            return false;
        }
        nv_wasm_app_t *pkg = (nv_wasm_app_t *)heap_caps_malloc(sizeof *pkg, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        const bool ok = pkg && nv_wasm_load_manifest(d->id, pkg) && nv_wasm_version_ge(pkg->version, d->version);
        heap_caps_free(pkg);
        if (ok) continue;
        if (err) snprintf(err, n, "pkg:%s %s", d->id, d->version);
        return false;
    }
    return true;
}

int nv_wasm_dependents(const char *id, char *who, size_t n) {
    if (who && n) who[0] = '\0';
    constexpr int kMax = NV_WASM_MAX_APPS;
    auto *apps = (nv_wasm_app_t *)heap_caps_malloc(sizeof(nv_wasm_app_t) * kMax, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!apps) return 0;
    const int cnt = nv_wasm_scan(apps, kMax);
    int users = 0;
    for (int i = 0; i < cnt; i++)
        for (int k = 0; k < apps[i].n_deps; k++)
            if (!strcmp(apps[i].deps[k].id, id)) {
                if (!users && who) snprintf(who, n, "%s", apps[i].name);
                users++;
                break;
            }
    heap_caps_free(apps);
    return users;
}

// Recursive delete of an app folder (img/, snd/, saves, icon...). Bounded depth; returns false if
// anything could not be removed. Deleting just app.wasm + manifest and then rmdir() failed on every
// real app and left an orphan folder with all its assets behind.
static bool rm_tree(const char *dir, int depth) {
    if (depth > 4) return false;
    DIR *d = opendir(dir);
    if (!d) return false;
    bool ok = true;
    struct dirent *e;
    while ((e = readdir(d)) != nullptr) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char p[256];
        if (snprintf(p, sizeof p, "%s/%s", dir, e->d_name) >= (int)sizeof p) { ok = false; continue; }
        struct stat st;
        if (stat(p, &st) != 0) { ok = false; continue; }
        if (S_ISDIR(st.st_mode)) { if (!rm_tree(p, depth + 1)) ok = false; }
        else if (unlink(p) != 0) ok = false;
    }
    closedir(d);
    if (rmdir(dir) != 0) ok = false;
    return ok;
}

bool nv_wasm_uninstall(const char *id, char *err, size_t err_n) {
    if (!id || !id_valid(id)) { set_err(err, err_n, "bad id"); return false; }
    if (!nv_sd_is_mounted()) { set_err(err, err_n, "no SD card"); return false; }
    if (nv_wasm_is_system_app(id)) { set_err(err, err_n, nv_tr(NV_STR_STORE_SYSTEM_LOCKED)); return false; }
    char dir[160];
    snprintf(dir, sizeof dir, "%s/%s", kAppsDir, id);
    struct stat st;
    if (stat(dir, &st) != 0) { set_err(err, err_n, "not installed"); return false; }   // no "uninstalled" for nothing
    // A run whose screen is gone (closed app, stopped Terminal program) parks in DONE until the
    // next start collects it; it's finished, so don't let it block the uninstall.
    nv_wasm_exec_collect(nullptr, nullptr, nullptr, 0);
    if (nv_wasm_exec_state() != NV_WRUN_IDLE && !strcmp(nv_wasm_exec_app_id(), id)) {
        set_err(err, err_n, "app is running");
        return false;
    }
    // A package another installed app requires stays until that app goes.
    char who[48];
    if (nv_wasm_dependents(id, who, sizeof who) > 0) {
        if (err && err_n) snprintf(err, err_n, nv_tr(NV_STR_STORE_USED_BY_FMT), who);
        return false;
    }
    if (!rm_tree(dir, 0) && stat(dir, &st) == 0) { set_err(err, err_n, "could not remove app folder"); return false; }
    NV_LOGI(TAG, "uninstalled '%s'", id);
    return true;
}

void nv_wasm_set_aot_verifier(nv_wasm_aot_verifier_t fn) { s_aot_verifier = fn; }

bool nv_wasm_load_manifest(const char *id, nv_wasm_app_t *out) {
    if (!id || !out || !nv_sd_is_mounted()) return false;
    return read_manifest(kAppsDir, id, out);
}

int nv_wasm_scan(nv_wasm_app_t *out, int max) {
    if (!out || max <= 0 || !nv_sd_is_mounted()) {
        NV_LOGI(TAG, "scan: skipped (sd_mounted=%d)", nv_sd_is_mounted());
        return 0;
    }
    DIR *d = opendir(kAppsDir);
    if (!d) { NV_LOGW(TAG, "scan: opendir(%s) failed", kAppsDir); return 0; }
    int count = 0, skipped = 0;
    struct dirent *e;
    while ((e = readdir(d)) != nullptr) {
        if (e->d_name[0] == '.') continue;
        if (count >= max) { skipped++; continue; }
        const bool ok = read_manifest(kAppsDir, e->d_name, &out[count]);
        NV_LOGI(TAG, "scan: '%s' -> %s", e->d_name, ok ? "app" : "skip");
        if (ok) count++;
    }
    closedir(d);
    if (skipped) NV_LOGW(TAG, "scan: %d app(s) beyond the %d cap were ignored", skipped, max);
    NV_LOGI(TAG, "scan: %d app(s) in %s", count, kAppsDir);
    return count;
}

const char *nv_wasm_perm_str(uint32_t perms, char *buf, size_t n) {
    if (!buf || !n) return "";
    buf[0] = '\0';
    size_t len = 0;
    for (int i = 0; i < 32 && len < n; i++) {
        const char *name = nv_wasm_perm_name(1u << i);
        if (!(perms & (1u << i)) || !name) continue;
        int k = snprintf(buf + len, n - len, "%s%s", len ? ", " : "", name);
        if (k > 0) len += (size_t)k;
    }
    if (!len) snprintf(buf, n, "%s", "none");
    return buf;
}

// ---- asynchronous runner ------------------------------------------------------------------------

nv_wrun_state_t nv_wasm_exec_state(void) {
    pthread_mutex_lock(&s_exec.lock);
    const nv_wrun_state_t st = s_exec.state;
    pthread_mutex_unlock(&s_exec.lock);
    return st;
}

nv_wrun_state_t nv_wasm_exec_state_of(nv_wrun_id_t id) {
    pthread_mutex_lock(&s_exec.lock);
    const nv_wrun_state_t st = (id != NV_WRUN_NONE && s_exec.run_id == id) ? s_exec.state
                             : (id != NV_WRUN_NONE && s_exec.orphan.id == id) ? NV_WRUN_DONE
                                                                              : NV_WRUN_IDLE;
    pthread_mutex_unlock(&s_exec.lock);
    return st;
}

bool nv_wasm_exec_guest_live(nv_wrun_id_t id) {
    pthread_mutex_lock(&s_exec.lock);
    const bool live = id != NV_WRUN_NONE && s_exec.run_id == id && s_exec.state == NV_WRUN_RUNNING
                   && s_exec.inst != nullptr;
    pthread_mutex_unlock(&s_exec.lock);
    return live;
}

nv_wrun_id_t nv_wasm_exec_current(void) {
    pthread_mutex_lock(&s_exec.lock);
    const nv_wrun_id_t id = s_exec.run_id;
    pthread_mutex_unlock(&s_exec.lock);
    return id;
}

const char *nv_wasm_exec_app_id(void) {
    static char id[sizeof s_exec.app.id];
    pthread_mutex_lock(&s_exec.lock);
    snprintf(id, sizeof id, "%s", s_exec.state == NV_WRUN_IDLE ? "" : s_exec.app.id);
    pthread_mutex_unlock(&s_exec.lock);
    return id;
}

// Collect the finished run. `want` = NV_WRUN_NONE collects whichever run is DONE (a discard: its
// result goes to the orphan slot for its owner); otherwise only that run, or its orphaned result.
static bool exec_collect(nv_wrun_id_t want, bool *ok, uint32_t *elapsed_ms, char *err, size_t err_n) {
    // The whole collect (join included) runs under the lock: setting DONE is the worker's LAST
    // locked action and it never re-acquires the lock afterwards, so joining here cannot
    // deadlock — and a concurrent collect/start can never double-join or see a half-freed run.
    pthread_mutex_lock(&s_exec.lock);
    if (want != NV_WRUN_NONE && s_exec.orphan.id == want) {   // someone else collected it for us
        if (ok) *ok = s_exec.orphan.ok;
        if (elapsed_ms) *elapsed_ms = s_exec.orphan.ms;
        if (err && err_n) snprintf(err, err_n, "%s", s_exec.orphan.err);
        s_exec.orphan.id = NV_WRUN_NONE;
        pthread_mutex_unlock(&s_exec.lock);
        return true;
    }
    if (s_exec.state != NV_WRUN_DONE || (want != NV_WRUN_NONE && s_exec.run_id != want)) {
        pthread_mutex_unlock(&s_exec.lock);
        return false;
    }
    // A detached terminate_task (from abort) may still hold this run's inst — wait it out before we
    // free the module instance, so it can't terminate() a freed pointer. The worker is already DONE,
    // so terminate() on it returns promptly; this loop is a couple of ms at worst. Releasing the lock
    // lets terminate_task decrement; collect callers are UI-thread-serialized, so state stays DONE.
    while (s_exec.term_pending > 0) {
        pthread_mutex_unlock(&s_exec.lock);
        vTaskDelay(pdMS_TO_TICKS(2));
        pthread_mutex_lock(&s_exec.lock);
    }
    if (s_exec.thread_valid) { pthread_join(s_exec.thread, nullptr); s_exec.thread_valid = false; }
    if (ok) *ok = s_exec.req.ok;
    if (elapsed_ms) *elapsed_ms = s_exec.elapsed_ms;
    if (err && err_n) snprintf(err, err_n, "%s", s_exec.req.ok ? "" : s_exec.req.err);
    if (want == NV_WRUN_NONE) {   // a discard: keep the result for the run's owner
        s_exec.orphan.id = s_exec.run_id;
        s_exec.orphan.ok = s_exec.req.ok;
        s_exec.orphan.ms = s_exec.elapsed_ms;
        snprintf(s_exec.orphan.err, sizeof s_exec.orphan.err, "%s", s_exec.req.ok ? "" : s_exec.req.err);
    }
    free(s_exec.bytes);
    s_exec.bytes = nullptr;
    s_exec.inst = nullptr;
    s_exec.state = NV_WRUN_IDLE;
    s_exec.run_id = NV_WRUN_NONE;
    s_grant.path[0] = '\0';   // ABI v7: the launch-file grant ends with the run
    s_gfx.open = false;   // canvas buffers stay allocated for reuse; UI must stop drawing them now
    s_gfx.bl_pending = -1;   // drop any unapplied backlight request (UI restores brightness on teardown)
    s_gfx.persist = false;   // ABI v6: reset the dirty-rect engine for the next run
    if (s_gfx.bg) { heap_caps_free(s_gfx.bg); s_gfx.bg = nullptr; s_gfx.bg_cap = 0; }
    if (s_exec.net_fd >= 0) { close(s_exec.net_fd); s_exec.net_fd = -1; }   // ABI v5: never leak a socket
    nv_wasm_net_cleanup();   // ABI v12: HTTP/WS handles, MQTT subscriptions
    img_cache_flush();    // assets are per-app (name-only key): never let them leak into the next run
    pthread_mutex_unlock(&s_exec.lock);
    return true;
}

bool nv_wasm_exec_collect(bool *ok, uint32_t *elapsed_ms, char *err, size_t err_n) {
    return exec_collect(NV_WRUN_NONE, ok, elapsed_ms, err, err_n);
}

bool nv_wasm_exec_collect_run(nv_wrun_id_t id, bool *ok, uint32_t *elapsed_ms, char *err, size_t err_n) {
    return id != NV_WRUN_NONE && exec_collect(id, ok, elapsed_ms, err, err_n);
}

// Failure path once the engine is claimed (state == RUNNING but no worker yet): release the claim.
static void exec_unclaim(void) {
    pthread_mutex_lock(&s_exec.lock);
    free(s_exec.bytes);
    s_exec.bytes = nullptr;
    s_exec.state = NV_WRUN_IDLE;
    s_exec.run_id = NV_WRUN_NONE;
    s_grant.path[0] = '\0';
    pthread_mutex_unlock(&s_exec.lock);
}

// ABI v7: park the launch file for the calling task's next exec_start. A path that is not absolute
// or does not fit is refused outright (truncating it could name a different file). NULL / "" drops
// only this task's pending grant, so a concurrent caller (web hot-reload) never clears the UI's.
void nv_wasm_exec_set_launch_file(const char *path) {
    const TaskHandle_t me = xTaskGetCurrentTaskHandle();
    size_t len = path ? strnlen(path, kGrantPathMax) : 0;
    if (len && (path[0] != '/' || len >= kGrantPathMax)) {
        NV_LOGW(TAG, "launch file refused (not an absolute path under %u bytes)", (unsigned)kGrantPathMax);
        len = 0;
    }
    pthread_mutex_lock(&s_exec.lock);
    if (len) {
        memcpy(s_grant.pending, path, len);
        s_grant.pending[len] = '\0';
        s_grant.pending_owner = me;
    } else if (s_grant.pending_owner == me) {
        s_grant.pending[0] = '\0';
        s_grant.pending_owner = nullptr;
    }
    pthread_mutex_unlock(&s_exec.lock);
}

// Consume the calling task's pending launch file into out ("" when none, or when it was set by
// another task — that one stays for its owner's own start).
static void grant_take(char *out, size_t n) {
    const TaskHandle_t me = xTaskGetCurrentTaskHandle();
    out[0] = '\0';
    pthread_mutex_lock(&s_exec.lock);
    if (s_grant.pending[0] && s_grant.pending_owner == me) {
        snprintf(out, n, "%s", s_grant.pending);
        s_grant.pending[0] = '\0';
        s_grant.pending_owner = nullptr;
    }
    pthread_mutex_unlock(&s_exec.lock);
}

// Consume the calling task's pending console request (see nv_wasm_exec_set_console).
static bool console_take(char *args, size_t n) {
    const TaskHandle_t me = xTaskGetCurrentTaskHandle();
    bool on = false;
    args[0] = '\0';
    pthread_mutex_lock(&s_exec.lock);
    if (s_console.pending && s_console.owner == me) {
        on = true;
        snprintf(args, n, "%s", s_console.args);
        s_console.pending = false;
        s_console.owner = nullptr;
    }
    pthread_mutex_unlock(&s_exec.lock);
    return on;
}

void nv_wasm_exec_set_console_cwd(const char *cwd) {
    pthread_mutex_lock(&s_exec.lock);
    snprintf(s_console.cwd, sizeof s_console.cwd, "%s", cwd ? cwd : "");
    pthread_mutex_unlock(&s_exec.lock);
}

void nv_wasm_exec_set_console_size(int cols, int rows) {
    pthread_mutex_lock(&s_exec.lock);
    s_console.cols = cols > 0 ? cols : 0;
    s_console.rows = rows > 0 ? rows : 0;
    pthread_mutex_unlock(&s_exec.lock);
}

void nv_wasm_exec_set_console(const char *args) {
    pthread_mutex_lock(&s_exec.lock);
    s_console.pending = true;
    s_console.owner = xTaskGetCurrentTaskHandle();
    snprintf(s_console.args, sizeof s_console.args, "%s", args ? args : "");
    pthread_mutex_unlock(&s_exec.lock);
}

bool nv_wasm_exec_is_console(void) {
    pthread_mutex_lock(&s_exec.lock);
    const bool c = s_exec.state == NV_WRUN_RUNNING && s_exec.req.console;
    pthread_mutex_unlock(&s_exec.lock);
    return c;
}

// Console run `id` is the engine's run and still executing: only then does its stdin take bytes.
static bool console_is(nv_wrun_id_t id) {
    pthread_mutex_lock(&s_exec.lock);
    const bool c = id != NV_WRUN_NONE && s_exec.run_id == id && s_exec.state == NV_WRUN_RUNNING &&
                   s_exec.req.console;
    pthread_mutex_unlock(&s_exec.lock);
    return c;
}

size_t nv_wasm_exec_write_stdin(nv_wrun_id_t id, const char *data, size_t n) {
#if CONFIG_WAMR_ENABLE_LIBC_WASI
    return console_is(id) ? nv_wasi_stdin_write(data, n) : 0;
#else
    (void)id; (void)data; (void)n;
    return 0;
#endif
}

bool nv_wasm_exec_write_stdin_whole(nv_wrun_id_t id, const char *data, size_t n) {
#if CONFIG_WAMR_ENABLE_LIBC_WASI
    return console_is(id) && nv_wasi_stdin_write_whole(data, n);
#else
    (void)id; (void)data; (void)n;
    return false;
#endif
}

void nv_wasm_exec_close_stdin(nv_wrun_id_t id) {
#if CONFIG_WAMR_ENABLE_LIBC_WASI
    if (console_is(id)) nv_wasi_stdin_close();
#else
    (void)id;
#endif
}

void nv_wasm_exec_end_stdin(nv_wrun_id_t id) {
#if CONFIG_WAMR_ENABLE_LIBC_WASI
    if (console_is(id)) nv_wasi_stdin_end();
#else
    (void)id;
#endif
}

bool nv_wasm_exec_stdin_blocked(nv_wrun_id_t id) {
#if CONFIG_WAMR_ENABLE_LIBC_WASI
    return console_is(id) && nv_wasi_stdin_blocked();
#else
    (void)id;
    return false;
#endif
}

nv_wrun_id_t nv_wasm_exec_start(const nv_wasm_app_t *app, char *err, size_t err_n) {
    // ABI v7: take this task's pending launch file first, so every exit path below consumes it.
    char grant[kGrantPathMax];
    grant_take(grant, sizeof grant);
    char cargs[NV_WASI_ARGS_CAP];
    const bool console = console_take(cargs, sizeof cargs);
    if (!console && app && app->args[0]) snprintf(cargs, sizeof cargs, "%s", app->args);   // ABI v14

    if (!app) { set_err(err, err_n, "no app"); return NV_WRUN_NONE; }
    if (!nv_wasm_init()) { set_err(err, err_n, "runtime init failed"); return NV_WRUN_NONE; }

    if (console && nv_wasm_app_is_game(app)) {
        set_err(err, err_n, "graphical app: open it from Home");
        return NV_WRUN_NONE;
    }
    if (app->abi > NV_WASM_ABI) {
        char m[64];
        snprintf(m, sizeof m, "app needs host ABI v%u (OS has v%d)", (unsigned)app->abi, NV_WASM_ABI);
        set_err(err, err_n, m);
        return NV_WRUN_NONE;
    }
    if (app->library) { set_err(err, err_n, nv_tr(NV_STR_DEP_IS_LIBRARY)); return NV_WRUN_NONE; }
    {   // "requires": a missing/old system component or package -> say which, and what to do
        char why[64];
        if (!nv_wasm_requires_met(app, why, sizeof why)) {
            const bool sys = !strncmp(why, "system:", 7);
            char dep[64], m[160];
            const char *colon = strchr(why, ':');
            snprintf(dep, sizeof dep, "%s", colon ? colon + 1 : why);
            char *ver = strchr(dep, ' ');
            if (ver) *ver++ = '\0';
            snprintf(m, sizeof m, nv_tr(sys ? NV_STR_DEP_SYSTEM_FMT : NV_STR_DEP_PACKAGE_FMT),
                     nv_wasm_dep_name(dep), ver ? ver : "");
            set_err(err, err_n, m);
            return NV_WRUN_NONE;
        }
    }

    // A finished-but-uncollected run (e.g. the viewer was torn down mid-run) is discarded here so
    // an orphan can never wedge the engine.
    nv_wasm_exec_collect(nullptr, nullptr, nullptr, 0);

    // Claim the engine atomically BEFORE the slow file I/O (no check-then-claim window).
    pthread_mutex_lock(&s_exec.lock);
    if (s_exec.state != NV_WRUN_IDLE) {
        const bool stopping = s_exec.state == NV_WRUN_RUNNING && s_exec.abort_req;
        pthread_mutex_unlock(&s_exec.lock);
        // An aborted run still unwinding is the expected case when an app opens straight out of
        // another: the caller retries (nv_wasm_exec_stopping), so no E line per attempt.
        if (stopping) {
            NV_LOGD(TAG, "busy: previous run still stopping");
            if (err && err_n) snprintf(err, err_n, "busy");
        } else {
            set_err(err, err_n, "busy");
        }
        return NV_WRUN_NONE;
    }
    s_exec.state = NV_WRUN_RUNNING;
    s_exec.run_id = s_exec.next_id++;
    if (s_exec.next_id == NV_WRUN_NONE) s_exec.next_id = 1;
    const nv_wrun_id_t run_id = s_exec.run_id;
    s_exec.bytes = nullptr;
    // ABI v7: fix the run's grant while no worker exists yet (cleared again on collect/unclaim).
    snprintf(s_grant.path, sizeof s_grant.path, "%s", grant);
    s_grant.sd_gen = nv_sd_generation();
    pthread_mutex_unlock(&s_exec.lock);

    // Drop what earlier runs left in PSRAM for a fast relaunch (canvas double buffer, image cache,
    // the WASI staging buffer) BEFORE the big allocations below: left in place they sit in the
    // middle of PSRAM and split the free space, and an 8 MB AOT image + 10 MB linear memory then
    // found no contiguous room (ScummVM fell back to the interpreter on every second launch).
    pthread_mutex_lock(&s_exec.lock);
    if (!s_gfx.open) {
        for (int i = 0; i < 2; i++) {
            if (s_gfx.buf[i]) { heap_caps_free(s_gfx.buf[i]); s_gfx.buf[i] = nullptr; }
        }
        s_gfx.cap_px = 0;
        img_cache_flush();
    }
    pthread_mutex_unlock(&s_exec.lock);
#if CONFIG_WAMR_ENABLE_LIBC_WASI
    nv_wasi_stage_release();
#endif

    // Prefer an AOT image (app.aot from wamrc) next to app.wasm: native RISC-V code instead of the
    // interpreter. If WAMR rejects it, the worker falls back to app.wasm (RunReq::fallback).
    char aot_path[sizeof app->wasm_path];
    bool aot = aot_path_for(app->wasm_path, aot_path, sizeof aot_path);
    uint8_t *bytes = nullptr;
    size_t sz = 0;
    // The image is read into a block at least as big as the app's linear memory: freed right after
    // the AOT loader has copied the code out (release_module_bytes), it leaves one free PSRAM block
    // the linear memory fits in exactly. Separate blocks (image + a spare) did not merge under the
    // TLSF allocator: an 8 MB image and a 10 MB memory failed with 14-20 MB free, fragmented.
    // + margin: TLSF rounds a request up to its size class (256 KB steps at 8-16 MB), so a block
    // exactly heap-sized cannot hold heap + the allocator header.
    const size_t mem_room = (size_t)clamp_u32(app->ram_budget, kMinHeap, kMaxHeap) + 256 * 1024;
    void *code_blk = nullptr;
    size_t code_size = 0;
    const char *why = "no app.aot";
    if (aot) {
        // The code block exactly as WAMR's loader asks for it (espidf_memmap.c p4_exec_alloc: one
        // cache line for the origin pointer + the text rounded to 4, then to whole lines; riscv32
        // has no PLT), placed with the memory block at the top end of PSRAM (place_top). A console
        // run's memory is trimmed to its start size anyway (os_mmap_set_handoff_keep), so it only
        // needs that much: WordGrinder starts at 768 KB of its 16 MB, and asking for the 16 MB
        // left its 3.2 MB of code without room even right after boot.
        size_t file_size = 0, start_mem = 0;
        const size_t text = aot_text_size(aot_path, &file_size, &start_mem);
        void *mem_blk = nullptr;
        const size_t want = console ? (start_mem ? start_mem + 4096 : 0) : mem_room;
        const size_t mem_size = file_size > want ? file_size : want;
        if (text && file_size) {
            code_size = 128 + ((((text + 3) & ~(size_t)3) + 127) & ~(size_t)127);
            const char *miss = place_top(code_size, mem_size, &code_blk, &mem_blk);
            if (!miss) {
                why = read_into(aot_path, (uint8_t *)mem_blk, mem_size, &sz);
                if (why) { heap_caps_free(mem_blk); heap_caps_free(code_blk); code_blk = nullptr; }
                else     bytes = (uint8_t *)mem_blk;
            } else {
                NV_LOGI(TAG, "'%s': code %u KB + memory %u KB not placed at the top of PSRAM (%s)", app->id,
                        (unsigned)(code_size / 1024), (unsigned)(mem_size / 1024), miss);
            }
        }
        if (!bytes) why = read_module(aot_path, &bytes, &sz, mem_room);
    }
    if (why && aot && !strcmp(why, "oom")) {
        // No room for the native image: the interpreter would need even more (bytecode + its
        // preprocessed copy) and run a heavy app far too slowly to be usable — refuse clearly.
        NV_LOGW(TAG, "'%s': no contiguous PSRAM for its %s app.aot + memory (largest %u KB)", app->id,
                aot_path, (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
        exec_unclaim();
        set_err(err, err_n, "not enough memory");
        return NV_WRUN_NONE;
    }
    if (!why && aot && !aot_trusted(app, bytes, sz)) {
        free(bytes);
        bytes = nullptr;
        if (code_blk) { heap_caps_free(code_blk); code_blk = nullptr; }
        code_size = 0;
        why = "app.aot not signed";
    }
    if (why) {
        aot = false;
        why = read_module(app->wasm_path, &bytes, &sz);
    }
    if (why) { exec_unclaim(); set_err(err, err_n, why); return NV_WRUN_NONE; }
    // An interpreted app run from the UI gets its memory block at the top end of PSRAM too (the
    // broker reserved its budget): left to instantiate it took the bottom end, and what the system
    // allocated meanwhile cut the free space up for the next app's AOT image.
    void *mem_blk = nullptr;
    if (!aot && !console && !app->w4 && mem_room >= 1024 * 1024) {
        if (const char *miss = place_top(0, mem_room, nullptr, &mem_blk))
            NV_LOGI(TAG, "'%s': memory %u KB not placed at the top of PSRAM (%s)", app->id,
                    (unsigned)(mem_room / 1024), miss);
    }

    if (!s_exec.outbuf) {
        s_exec.outbuf = (char *)heap_caps_malloc(kOutCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_exec.outbuf) s_exec.outbuf = (char *)malloc(kOutCap);
        if (!s_exec.outbuf) {
            free(bytes);
            if (code_blk) heap_caps_free(code_blk);
            if (mem_blk) heap_caps_free(mem_blk);
            exec_unclaim();
            set_err(err, err_n, "oom");
            return NV_WRUN_NONE;
        }
    }

    pthread_mutex_lock(&s_exec.lock);
    s_exec.app = *app;
    s_exec.bytes = bytes;
    s_exec.inst = nullptr;
    s_exec.abort_req = false;
    s_exec.out_w = s_exec.out_r = 0;
    s_exec.out_trunc = s_exec.out_trunc_told = false;
    s_exec.toast_n = 0;
    s_exec.elapsed_ms = 0;
    s_exec.t_start_us = esp_timer_get_time();

    req_defaults(&s_exec.req);
    s_exec.req.mod        = bytes;
    s_exec.req.mod_size   = (uint32_t)sz;
    s_exec.req.fn         = s_exec.app.entry[0] ? s_exec.app.entry : "run";
    s_exec.req.perms      = app->perms & ~nv_wasm_perm_revoked(app->id);   // Settings > Security
    s_exec.req.heap_size  = clamp_u32(app->ram_budget, kMinHeap, kMaxHeap);
    s_exec.req.stack_size = clamp_u32(app->stack_kb, kMinStackKb, kMaxStackKb) * 1024;
    s_exec.req.ex         = &s_exec;
    s_exec.req.game       = nv_wasm_app_is_game(app);
    s_exec.req.w4         = app->w4;
    snprintf(s_exec.args, sizeof s_exec.args, "%s", cargs);
    s_exec.req.console    = console;
    s_exec.req.realtime   = app->net_realtime && (s_exec.req.perms & NV_WPERM_NET);
    s_exec.req.args       = s_exec.args;   // Exec-owned: outlives the run
    s_exec.req.fallback   = aot ? s_exec.app.wasm_path : nullptr;   // s_exec.app outlives the run
    s_exec.req.code_blk   = code_blk;
    s_exec.req.code_size  = code_size;
    s_exec.req.mem_blk    = mem_blk;
    snprintf(s_exec.req.tag, sizeof s_exec.req.tag, "app:%s", app->id);

    // A game gets its double-buffered canvas up before the worker can draw into it.
    bool gfx_fail = false;
    if (s_exec.req.game) gfx_fail = !gfx_open((int)app->canvas_w, (int)app->canvas_h);
    else                 s_gfx.open = false;

    // Spawn + thread_valid under the SAME lock hold: a worker that finishes instantly cannot get
    // its DONE collected before thread_valid is set (which would skip the join and leak).
    int rc = -1;
    if (!gfx_fail) {
        pthread_attr_t at;
        pthread_attr_init(&at);
        const size_t stk = console ? kConsoleNativeStk : kWorkerNativeStk;
        pthread_attr_setstacksize(&at, stk);
        worker_stack_to_psram(stk);
        rc = pthread_create(&s_exec.thread, &at, run_worker, &s_exec.req);
        pthread_attr_destroy(&at);
        if (rc == 0) s_exec.thread_valid = true;
    }
    if (rc != 0 && s_exec.req.code_blk) { heap_caps_free(s_exec.req.code_blk); s_exec.req.code_blk = nullptr; }
    if (rc != 0 && s_exec.req.mem_blk) { heap_caps_free(s_exec.req.mem_blk); s_exec.req.mem_blk = nullptr; }
    pthread_mutex_unlock(&s_exec.lock);

    if (gfx_fail) { exec_unclaim(); set_err(err, err_n, "canvas alloc failed"); return NV_WRUN_NONE; }
    if (rc != 0) {
        s_gfx.open = false;   // canvas allocated but no run: let reclaim free it, don't report it open
        exec_unclaim();
        set_err(err, err_n, "worker thread failed");
        return NV_WRUN_NONE;
    }
    NV_LOGI(TAG, "run '%s' (%u KB %s%s, heap %u KB, stack %u KB, %s, from %s)",
            app->id, (unsigned)(sz / 1024), aot ? "AOT" : "module", code_blk || mem_blk ? " at the top" : "",
            (unsigned)(s_exec.req.heap_size / 1024),
            (unsigned)(s_exec.req.stack_size / 1024), console ? "console" : "async", pcTaskGetName(nullptr));
    if (grant[0]) NV_LOGI(TAG, "run '%s' opened with %s (read-only grant)", app->id, grant);
    return run_id;
}

// Only run `want`'s output: another owner's run reads as quiet.
static size_t exec_read(nv_wrun_id_t want, char *dst, size_t n) {
    if (!dst || n == 0) return 0;
    pthread_mutex_lock(&s_exec.lock);
    if (s_exec.run_id != want) {
        pthread_mutex_unlock(&s_exec.lock);
        return 0;
    }
    size_t avail = s_exec.out_w - s_exec.out_r;
    size_t k = avail < n ? avail : n;
    if (k) {
        memcpy(dst, s_exec.outbuf + s_exec.out_r, k);
        s_exec.out_r += k;
        if (s_exec.out_r == s_exec.out_w) s_exec.out_r = s_exec.out_w = 0;   // all read: rewind
    } else if (s_exec.out_trunc && !s_exec.out_trunc_told && s_exec.out_r == s_exec.out_w) {
        const char note[] = "[output truncated]\n";
        k = sizeof(note) - 1 < n ? sizeof(note) - 1 : n;
        memcpy(dst, note, k);
        s_exec.out_trunc_told = true;
    }
    pthread_mutex_unlock(&s_exec.lock);
    return k;
}

size_t nv_wasm_exec_read_run(nv_wrun_id_t id, char *dst, size_t n) {
    return id != NV_WRUN_NONE ? exec_read(id, dst, n) : 0;
}

static bool exec_take_toast(nv_wrun_id_t want, int *kind, char *msg, size_t n) {
    bool got = false;
    pthread_mutex_lock(&s_exec.lock);
    if (s_exec.toast_n > 0 && s_exec.run_id == want) {
        if (kind) *kind = s_exec.toasts[0].kind;
        if (msg && n) snprintf(msg, n, "%s", s_exec.toasts[0].msg);
        s_exec.toast_n--;
        memmove(&s_exec.toasts[0], &s_exec.toasts[1], sizeof(s_exec.toasts[0]) * s_exec.toast_n);
        got = true;
    }
    pthread_mutex_unlock(&s_exec.lock);
    return got;
}

bool nv_wasm_exec_take_toast_run(nv_wrun_id_t id, int *kind, char *msg, size_t n) {
    return id != NV_WRUN_NONE && exec_take_toast(id, kind, msg, n);
}

// wasm_runtime_terminate() (THREAD_MGR) can BLOCK: it waits for the worker to reach a safe point.
// A well-behaved game reaches it in ~a frame (gfx_present sees want_stop and returns 0), but a game
// runs with NO instruction cap (set_instruction_count_limit(-1)), so if a run doesn't get there
// quickly, terminate() stalls. It MUST NOT run on the LVGL thread — abort() is called from gv_deleted
// while the close path holds lvgl_port_lock, so a synchronous stall there freezes the whole UI (and,
// via the httpd handler that also takes lvgl_port_lock, the web server) with no reboot. So we set the
// cooperative flags synchronously (that alone stops any app that loops on present) and run the forceful
// terminate on a throwaway task. collect() waits for term_pending==0 before it frees inst, so the task
// never touches a freed module instance.
void terminate_task(void *arg) {
    wasm_module_inst_t inst = (wasm_module_inst_t)arg;
    wasm_runtime_terminate(inst);
    pthread_mutex_lock(&s_exec.lock);
    if (s_exec.term_pending > 0) s_exec.term_pending--;
    pthread_mutex_unlock(&s_exec.lock);
    vTaskDelete(nullptr);
}

// Abort run `want` only: another owner's run is never touched.
static void exec_abort(nv_wrun_id_t want) {
    pthread_mutex_lock(&s_exec.lock);
    wasm_module_inst_t inst = nullptr;
    if (s_exec.state == NV_WRUN_RUNNING && s_exec.run_id == want) {
        s_exec.abort_req = true;
        s_gfx.want_stop = true;          // wakes a game blocked in gfx_present() -> it returns 0
#if CONFIG_WAMR_ENABLE_LIBC_WASI
        nv_wasi_abort();                 // wakes a WASI guest sleeping in poll_oneoff/nanosleep
#endif
        inst = s_exec.inst;
        if (inst) s_exec.term_pending++;
    }
    pthread_mutex_unlock(&s_exec.lock);
    if (inst) {
        NV_LOGW(TAG, "abort requested for '%s'", s_exec.app.id);
        // internal 3 KB stack: terminate() itself does little; self-deleting, so no PSRAM stack.
        if (xTaskCreate(terminate_task, "wterm", 3072, inst, 6, nullptr) != pdPASS) {
            // Couldn't spawn (SRAM famine): terminate inline, and only THEN release the pending
            // count — the old order let the worker pass the term_pending==0 gate and deinstantiate
            // the instance while this call was still writing its exception into it.
            wasm_runtime_terminate(inst);
            pthread_mutex_lock(&s_exec.lock);
            if (s_exec.term_pending > 0) s_exec.term_pending--;
            pthread_mutex_unlock(&s_exec.lock);
        }
    }
}

void nv_wasm_exec_abort_run(nv_wrun_id_t id) {
    if (id != NV_WRUN_NONE) exec_abort(id);
}

bool nv_wasm_exec_stopping(void) {
    pthread_mutex_lock(&s_exec.lock);
    const bool stopping = s_exec.state == NV_WRUN_RUNNING && s_exec.abort_req;
    pthread_mutex_unlock(&s_exec.lock);
    return stopping;
}

// ---- ABI v2 game surface — UI accessors ---------------------------------------------------------
bool nv_wasm_app_is_game(const nv_wasm_app_t *a) {
    return a && a->abi >= 2 && (a->perms & NV_WPERM_GFX) && a->canvas_w > 0 && a->canvas_h > 0;
}

void nv_wasm_gfx_size(int *w, int *h) {
    pthread_mutex_lock(&s_exec.lock);
    if (w) *w = s_gfx.w;
    if (h) *h = s_gfx.h;
    pthread_mutex_unlock(&s_exec.lock);
}

void nv_wasm_gfx_shape(int *w, int *h, int *rot) {
    pthread_mutex_lock(&s_exec.lock);
    if (w) *w = s_gfx.w;
    if (h) *h = s_gfx.h;
    if (rot) *rot = s_gfx.rot;
    pthread_mutex_unlock(&s_exec.lock);
}

uint16_t *nv_wasm_gfx_current(void) {
    pthread_mutex_lock(&s_exec.lock);
    uint16_t *p = s_gfx.open ? s_gfx.buf[s_gfx.ready_idx] : nullptr;
    pthread_mutex_unlock(&s_exec.lock);
    return p;
}

// Next ready frame (or nullptr), plus the dirty rect the UI should re-blit (ABI v6 dirty-rect engine).
// dw/dh == full canvas when the whole frame changed (legacy games, or first persist frame).
uint16_t *nv_wasm_gfx_take_frame_ex(int *dx, int *dy, int *dw, int *dh) {
    uint16_t *p = nullptr;
    pthread_mutex_lock(&s_exec.lock);
    if (s_gfx.open && s_gfx.frame_ready) {
        p = s_gfx.buf[s_gfx.ready_idx]; s_gfx.frame_ready = false;
        s_gfx.taken_seq = s_gfx.pub_seq;
        if (dx) *dx = s_gfx.pdx0; if (dy) *dy = s_gfx.pdy0;
        if (dw) *dw = s_gfx.pdx1 - s_gfx.pdx0; if (dh) *dh = s_gfx.pdy1 - s_gfx.pdy0;
    }
    pthread_mutex_unlock(&s_exec.lock);
    return p;
}

// UI thread: the PPA-blit path takes frames synchronously in its poll, so it can let present() run
// ahead (see Gfx::async_ok). frame_done() after each blit releases the frame's buffer to the worker.
void nv_wasm_gfx_set_async(bool on) {
    pthread_mutex_lock(&s_exec.lock);
    s_gfx.async_ok = on;
    if (!on) s_gfx.done_seq = s_gfx.pub_seq;   // nobody will report: release everything
    pthread_mutex_unlock(&s_exec.lock);
}
void nv_wasm_gfx_frame_done(void) {
    pthread_mutex_lock(&s_exec.lock);
    s_gfx.done_seq = s_gfx.taken_seq;
    pthread_mutex_unlock(&s_exec.lock);
}

void nv_wasm_gfx_set_input(int x, int y, int state) {
    pthread_mutex_lock(&s_exec.lock);
    s_gfx.in_x = x; s_gfx.in_y = y; s_gfx.in_state = state;
    pthread_mutex_unlock(&s_exec.lock);
}
// UI thread: publish the full multi-touch set (canvas coords), read by the ABI v3 gfx_touch_* imports.
void nv_wasm_gfx_set_multi(const int *xs, const int *ys, int n) {
    if (n < 0) n = 0; else if (n > 5) n = 5;
    pthread_mutex_lock(&s_exec.lock);
    for (int i = 0; i < n; i++) { s_gfx.mt_x[i] = xs[i]; s_gfx.mt_y[i] = ys[i]; }
    s_gfx.mt_cnt = n;
    pthread_mutex_unlock(&s_exec.lock);
}
// UI thread: post an OS back-gesture to the running game (it pops its own screen; the game view
// closes the app only when the game exits on its own).
void nv_wasm_gfx_request_back(void) {
    pthread_mutex_lock(&s_exec.lock);
    s_gfx.back_req++;
    pthread_mutex_unlock(&s_exec.lock);
}

uint32_t nv_wasm_gfx_present_seq(void) { return s_gfx.present_seq; }   // volatile u32, lock-free read

// UI thread: drain a pending ABI v4 backlight request (0..100), or -1 when the guest asked for none
// since the last call. The UI applies it via LEDC (peripheral access stays on one thread).
int nv_wasm_gfx_take_backlight(void) {
    pthread_mutex_lock(&s_exec.lock);
    int bl = s_gfx.bl_pending;
    s_gfx.bl_pending = -1;
    pthread_mutex_unlock(&s_exec.lock);
    return bl;
}
