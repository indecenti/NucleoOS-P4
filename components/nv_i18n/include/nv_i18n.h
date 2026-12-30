// nv_i18n — NucleoOS Anima internationalization layer.
// A tiny compile-time string table: every UI string is an id (nv_str_id_t); nv_tr() maps
// the id to the active language's text, falling back to English when a cell is missing.
// The active language is persisted to nv_config ("lang") and a change publishes
// NV_EV_LANG_CHANGED so SystemUI can re-render live. No heap, no runtime parsing.
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Supported languages (index into the string table). Keep NV_LANG_EN first (the fallback).
typedef enum {
    NV_LANG_EN = 0,
    NV_LANG_IT,
    NV_LANG_ES,
    NV_LANG_FR,
    NV_LANG_DE,
    NV_LANG_COUNT
} nv_lang_t;

// Catalog ids — one per translatable UI string. Order MUST match the table in nv_i18n.c.
typedef enum {
    NV_STR_APP_SETTINGS = 0,
    NV_STR_APP_FILES,
    NV_STR_APP_ANIMA,
    NV_STR_APP_DIAG,
    NV_STR_APP_TERMINAL,
    NV_STR_APP_GALLERY,
    NV_STR_APP_MUSIC,
    NV_STR_APP_CAMERA,
    NV_STR_APP_VIDEO,
    NV_STR_APP_CALC,
    NV_STR_APP_TASKS,
    NV_STR_BACK,
    NV_STR_CLOSE,
    NV_STR_COMING_SOON,
    NV_STR_APP_COMING_SOON,
    NV_STR_QUICK_SETTINGS,
    NV_STR_NO_NOTIFICATIONS,
    NV_STR_MUTE,
    NV_STR_SET_NETWORK,
    NV_STR_SET_DISPLAY,
    NV_STR_SET_SOUND,
    NV_STR_SET_STORAGE,
    NV_STR_SET_MEMORY,
    NV_STR_SET_ANIMA,
    NV_STR_SET_LANGUAGE,
    NV_STR_SET_ABOUT,
    NV_STR_BRIGHTNESS,
    NV_STR_DARK_THEME,
    NV_STR_VOLUME,
    NV_STR_DUMP_LOG,
    NV_STR_LANGUAGE,
    NV_STR_STORAGE_INFO,
    NV_STR_MEM_STATS,
    NV_STR_ABOUT_INFO,
    NV_STR_PHOTOS,
    NV_STR_ITEMS_FMT,
    NV_STR_SCIENTIFIC,
    NV_STR_STANDARD,
    NV_STR_THEME,
    NV_STR_LIGHT,
    NV_STR_DARK,
    NV_STR_ACCENT_COLOR,
    NV_STR_FONT_SIZE,
    NV_STR_FONT_NORMAL,
    NV_STR_FONT_LARGE,
    NV_STR_NO_PHOTOS,
    NV_STR_ADD_PHOTOS_HINT,
    NV_STR_SD_MISSING,
    NV_STR_IMAGE_UNAVAILABLE,
    NV_STR_APP_NOTES,
    NV_STR_NOTES_PLACEHOLDER,
    NV_STR_SAVE,
    NV_STR_SAVED,
    NV_STR_SAVE_FAILED,
    NV_STR_NOTES_NEW,        // Notes app: new-note button
    NV_STR_NOTES_TITLE_PH,   // Notes app: title field placeholder
    NV_STR_NOTES_EMPTY,      // Notes app: empty state
    NV_STR_NOTES_SAVED_FMT,  // Notes app: "Saved at %s" (autosave status)
    NV_STR_NOTES_SAVING,     // Notes app: autosave in progress
    NV_STR_NOTES_RETRY,      // Notes app: retry a failed save
    NV_STR_NOTES_DISCARD,    // Notes app: discard unsaved edits and leave
    NV_STR_WIFI,
    NV_STR_WIFI_OFF,
    NV_STR_WIFI_DEMO,
    NV_STR_WIFI_CONNECTED,
    NV_STR_WIFI_ONLINE,
    NV_STR_WIFI_CONNECTING,
    NV_STR_WIFI_SCANNING,
    NV_STR_WIFI_SCAN,
    NV_STR_WIFI_DISCONNECT,
    NV_STR_WIFI_FORGET,
    NV_STR_WIFI_CONNECT,
    NV_STR_WIFI_FAILED,
    NV_STR_WIFI_AVAILABLE,
    NV_STR_WIFI_NO_NETWORKS,
    NV_STR_WIFI_SAVED,
    NV_STR_WIFI_FORGOTTEN,   // toast: long-press forgot a saved network
    NV_STR_WIFI_OPEN,
    NV_STR_WIFI_PASSWORD,
    NV_STR_WIFI_SHOW_PASSWORD,
    NV_STR_CANCEL,
    NV_STR_SET_UPDATE,
    NV_STR_UPDATE_CURRENT,
    NV_STR_UPDATE_CHECK,
    NV_STR_UPDATE_INSTALL,
    NV_STR_UPDATE_RESTART,
    NV_STR_UPDATE_URL,
    NV_STR_UPDATE_FROM_SD,
    NV_STR_UPDATE_NEED_SD,     // update page: no microSD card -> updates cannot be prepared
    NV_STR_UPDATE_WRONG_CHIP,  // update refused: the image is for the other ESP32-P4 chip revision family
    NV_STR_UPDATE_REFLASH,     // update page: layout-v1 board -> one reinstall from the web flasher
    NV_STR_UPDATE_SAFE_MODE,   // notification + update page: started in safe mode after repeated crashes
    NV_STR_UPDATE_RESTART_NORMAL, // update page button: leave safe mode
    NV_STR_UPDATE_FAILED_FMT,  // "Update to %s failed - NucleoOS %s kept"
    NV_STR_UPDATE_ROLLBACK_FMT,// "NucleoOS %s did not start correctly - %s restored"
    NV_STR_UPDATE_RESCUE_FMT,  // "NucleoOS %s kept stopping - %s restored"
    NV_STR_SET_BACKUP,
    NV_STR_BACKUP_INFO,
    NV_STR_BACKUP_NOW,
    NV_STR_BACKUP_RESTORE,
    // ---- Settings v2 (split view + new pages) ----
    NV_STR_SET_DATETIME,     // "Date & time" category
    NV_STR_TIME_24H,         // 24-hour format switch
    NV_STR_TIME_SYNCED,      // clock is NTP-synced
    NV_STR_TIME_WAIT_SYNC,   // waiting for first NTP sync
    NV_STR_TIMEZONE,         // section: time zone list
    NV_STR_SCREEN_SLEEP,     // display: idle screen-off
    NV_STR_SLEEP_NEVER,      // screen sleep "Never" choice
    NV_STR_KEY_CLICK,        // keyboard click sounds switch
    NV_STR_STARTUP_CHIME,    // boot chime switch
    NV_STR_TEST_SOUND,       // play test sound button
    NV_STR_MUTED,            // sound subtitle when muted
    NV_STR_STORAGE_SD,       // "microSD card" section
    NV_STR_STORAGE_FLASH,    // "Internal flash" section
    NV_STR_MB_FREE_OF,       // "%u MB free of %u MB"
    NV_STR_SD_HINT,          // insert-a-card hint
    NV_STR_NVS_USAGE,        // "Preferences store: %u of %u entries"
    NV_STR_KB_FREE,          // "%u KB free"
    NV_STR_MB_FREE,          // "%u MB free"
    NV_STR_GROUP_CONNECT,    // rail group: Connectivity
    NV_STR_GROUP_DEVICE,     // rail group: Device
    NV_STR_GROUP_PERSONAL,   // rail group: Personalization
    NV_STR_GROUP_SYSTEM,     // rail group: System
    NV_STR_ANIMA_TAGLINE,    // hero tagline
    NV_STR_ANIMA_DESC,       // what Anima will be
    NV_STR_ANIMA_SOON,       // not active yet (legacy)
    NV_STR_ANIMA_LIVE,       // Settings > Anima: it is on, and how it works
    NV_STR_WAKE_SECTION,     // section: hands-free voice
    NV_STR_WAKE_SWITCH,      // switch: listen for the wake word
    NV_STR_WAKE_WORD,        // label: which wake word
    NV_STR_WAKE_SENS,        // label: sensitivity
    NV_STR_WAKE_SENS_LOW,
    NV_STR_WAKE_SENS_NORMAL,
    NV_STR_WAKE_SENS_HIGH,
    NV_STR_WAKE_HINT,        // "Say \"%s\", then your question..." (%s = wake word)
    NV_STR_WAKE_LISTENING,   // "Listening for \"%s\""
    NV_STR_WAKE_OFF,         // status: off
    NV_STR_WAKE_HEARD,       // status: just heard
    NV_STR_WAKE_PAUSED,      // status: paused (mic busy)
    NV_STR_WAKE_COUNT,       // "%u activations" (%u)
    NV_STR_STT_SECTION,      // section: voice transcription
    NV_STR_STT_HOME,         // "Home Whisper server: %s" (%s = host)
    NV_STR_STT_CLOUD,        // "Cloud: %s" (%s = provider)
    NV_STR_STT_NONE,         // not configured: what to do
    NV_STR_HB_SECTION,       // section: proactive checks (heartbeat)
    NV_STR_HB_OFF,           // pill: off
    NV_STR_HB_NEXT,          // "Next check in %d min" (%d)
    NV_STR_HB_NOFILE,        // no HEARTBEAT.md yet: how to write one
    NV_STR_HB_DESC,          // what it does
    NV_STR_TG_SECTION,       // section: Telegram channel
    NV_STR_TG_NONE,          // not set up: where to do it
    NV_STR_TG_PAIR,          // "Send your bot @%s: /pair %s"
    NV_STR_TG_PAIRED,        // "Paired with @%s..."
    NV_STR_TG_OFF,           // "@%s is paused"
    NV_STR_ABOUT_VERSION,    // kv label
    NV_STR_ABOUT_BUILD,      // kv label: build date
    NV_STR_ABOUT_UPTIME,     // kv label
    NV_STR_UPTIME_FMT,       // "%ud %uh %um" (localized unit letters)
    NV_STR_RESTART_DEVICE,   // about: restart button
    NV_STR_FACTORY_RESET,    // backup page: danger section
    NV_STR_FACTORY_INFO,     // what a reset erases
    NV_STR_ERASE_CONFIRM,    // modal title
    NV_STR_ERASE_BTN,        // modal confirm button
    NV_STR_ACC_BLUE,         // accent color names
    NV_STR_ACC_GREEN,
    NV_STR_ACC_PURPLE,
    NV_STR_ACC_ORANGE,
    // ---- notification center + quick settings v2 ----
    NV_STR_NOTIFICATIONS,    // shade section header
    NV_STR_CLEAR_ALL,        // shade: clear notification list
    NV_STR_UPDATED_TO,       // "Updated to %s" (post-OTA boot notification)
    NV_STR_UPDATE_AVAILABLE, // "Version %s available: ..." (newer firmware found while running)
    NV_STR_RESET_FAILED,     // factory reset aborted: SD backup could not be removed
    NV_STR_ETH_DOWN,         // ethernet: no cable / no link
    NV_STR_TEMPERATURE,      // about: on-die temperature row
    // ---- lock screen + PIN ----
    NV_STR_SCREEN_LOCK,      // display: enable idle lock
    NV_STR_LOCK_NOW,         // quick-settings action
    NV_STR_UNLOCK,           // lock screen button (no PIN)
    NV_STR_ENTER_PIN,        // lock screen prompt
    NV_STR_WRONG_PIN,        // lock screen error
    NV_STR_SET_PIN,          // settings: define/replace the unlock PIN
    NV_STR_REMOVE_PIN,       // settings: clear the PIN
    NV_STR_PIN_SAVED,        // toast after storing a PIN
    NV_STR_CONFIRM_PIN,      // set flow: re-enter to confirm
    NV_STR_LOCK_ON_BOOT,     // require the PIN at startup
    NV_STR_SEARCH,           // launcher search placeholder
    NV_STR_NO_RESULTS,       // launcher search: nothing matched
    NV_STR_SET_SENSORS,      // rail: Sensors category
    NV_STR_SET_ACCESS,       // rail: Accessibility category
    NV_STR_APP_APPS,         // launcher: WASM app manager
    NV_STR_RUN,              // run a WASM app
    NV_STR_NO_APPS,          // app manager empty state
    NV_STR_I2C_DEVICES,      // sensors: I2C bus scan section
    NV_STR_RESCAN,           // sensors: re-run the I2C scan
    NV_STR_DND,              // notifications: Do Not Disturb
    NV_STR_NONE,             // generic "None"/empty result
    NV_STR_RUNNING,          // WASM runner: app executing
    NV_STR_STOP,             // WASM runner: abort the running app
    NV_STR_WASM_BUSY,        // WASM runner: another run is still active
    NV_STR_WASM_STARTING,    // WASM runner: waiting for the previous app's run to wind down
    NV_STR_WASM_TIMEOUT,     // WASM runner: watchdog stopped the app
    NV_STR_WASM_OK_FMT,      // WASM runner: success status ("OK - %u ms")
    NV_STR_APPS_INSTALLED_FMT, // app manager header ("%d apps installed")
    NV_STR_CRASH_NOTIF_FMT,  // boot notification ("Last boot crashed: %s @ 0x%08x")
    NV_STR_LAST_CRASH,       // diagnostics: crash section title
    NV_STR_NO_CRASH,         // diagnostics: no stored crash
    NV_STR_CRASH_INFO_FMT,   // diagnostics: crash details ("Task %s @ PC 0x%08x - dump %u KB")
    NV_STR_CLEAR,            // generic clear/erase action
    NV_STR_RENAME,           // files: rename action
    NV_STR_DELETE,           // files: delete action
    NV_STR_TAP_AGAIN,        // files: two-step delete confirm
    NV_STR_OPEN,             // files: open (image viewer)
    NV_STR_MICROPHONE,       // sound: mic section title
    NV_STR_MIC_TEST,         // sound: record-and-playback test button
    NV_STR_RECORDING,        // sound: mic test recording state
    NV_STR_PLAYING,          // sound: mic test playback state
    NV_STR_MIC_MISSING,      // sound: ES7210 unavailable
    // ---- Second Screen (USB extended display) ----
    NV_STR_APP_SCREEN,       // launcher label
    NV_STR_SS_WAIT,          // waiting for PC frames
    NV_STR_SS_HINT,          // cable + driver instructions
    NV_STR_SS_USB_OK,        // USB cable connected (host configured us)
    NV_STR_SS_USB_NO,        // USB cable not connected
    NV_STR_SS_PAUSED,        // streaming paused after edge-swipe exit
    NV_STR_SS_RESUME,        // resume streaming button
    NV_STR_ROTATE,           // quick-settings chip: portrait/landscape toggle
    NV_STR_FOLDER,           // launcher: default folder name
    NV_STR_SS_AUTO,          // Second Screen: auto-open app when the PC starts streaming
    NV_STR_SS_PC_CONNECTED,  // Second Screen: toast/notification on PC display link
    NV_STR_SS_NET_REQUEST,   // Second Screen: a network device (NucleoCast/VNC) wants to connect
    NV_STR_SCREENSHOT,       // quick-settings action chip
    NV_STR_SHOT_SAVED,       // notification: screenshot written to SD
    NV_STR_SHOT_FAIL,        // notification: screenshot capture failed
    NV_STR_RECENTS,          // task switcher overlay title
    NV_STR_NO_RECENTS,       // task switcher empty state
    NV_STR_SET_SECURITY,     // Settings category: Security
    NV_STR_ENCRYPTION,       // security page: encryption status label
    NV_STR_ENC_OFF,          // security page: encryption disabled (plaintext secrets)
    NV_STR_ENC_ON,           // security page: settings encrypted, key held by the chip
    NV_STR_SEC_EVENTS,       // security page: recent security events section
    NV_STR_SEC_EVENTS_NONE,  // security page: no events since boot
    NV_STR_SEV_PAIR_WRONG,   // security event: wrong pairing code
    NV_STR_SEV_PAIR_LOCKED,  // security event: pairing locked
    NV_STR_SEV_PAIR_OK,      // security event: new device paired
    NV_STR_SEV_REVOKED,      // security event: paired device revoked
    NV_STR_SEV_FW_REFUSED,   // security event: firmware refused
    NV_STR_SEV_APP_REFUSED,  // security event: app refused
    NV_STR_SEV_NVS_ENC,      // security event: settings encrypted
    NV_STR_SEV_NVS_PLAIN,    // security event: settings not encrypted
    NV_STR_SEV_UNLOCK_LOCKED,// security event: lock screen locked after wrong PINs
    NV_STR_PIN_WAIT,         // lock screen: too many wrong PINs, "%d" = seconds to wait
    NV_STR_PROTECTIONS,      // security page: section listing the active protections
    NV_STR_SEC_FW,           // security page: firmware updates row label
    NV_STR_SEC_FW_VAL,       // security page: firmware updates are signature-checked
    NV_STR_SEC_APPS,         // security page: store apps row label
    NV_STR_SEC_APPS_VAL,     // security page: store apps are signature-checked
    NV_STR_SEC_APPS_DEV,     // security page: unsigned store apps allowed (developer switch)
    NV_STR_SEC_WEB,          // security page: network API row label
    NV_STR_SEC_WEB_VAL,      // security page: network API needs pairing
    NV_STR_TASK_ADD,         // Tasks app: add button
    NV_STR_TASK_NEW,         // Tasks app: new-task input placeholder
    NV_STR_NO_TASKS,         // Tasks app: empty state
    NV_STR_NO_CAMERA,        // Camera app: no sensor detected
    NV_STR_CAPTURE,          // Camera app: shutter button
    NV_STR_PHOTO_SAVED,      // Camera app: photo written to SD
    NV_STR_CAM_PHOTO,        // Camera: photo mode tab
    NV_STR_CAM_VIDEO,        // Camera: video mode tab
    NV_STR_CAM_SAVED_IN,     // Camera: photo saved, %s = folder
    NV_STR_CAM_VIDEO_SAVED,  // Camera: recording finalized
    NV_STR_CAM_SAVING,       // Camera: recording being finalized
    NV_STR_CAM_FOLDER,       // Camera: folder picker title
    NV_STR_CAM_NEW_FOLDER,   // Camera: new-folder field placeholder
    NV_STR_CAM_BAD_FOLDER,   // Camera: rejected folder name
    NV_STR_CAM_FOLDER_FAIL,  // Camera: mkdir failed
    NV_STR_CAM_METER_SPOT,   // Camera: tap-to-meter hint
    NV_STR_CAM_METER_AUTO,   // Camera: metering back to auto
    NV_STR_CAM_FREE,         // Camera: free space, %s = size
    NV_STR_CAM_NO_SD,        // Camera: no card mounted
    NV_STR_CAM_CAPTURE_FAILED, // Camera: photo/recording could not start (not an SD problem)
    NV_STR_GAL_TITLE,        // Gallery: grid header
    NV_STR_GAL_DELETE_FAILED,// Gallery: remove() failed
    NV_STR_GAL_HINT,         // Gallery: empty-state hint
    NV_STR_NO_MUSIC,         // Music app: empty state
    NV_STR_NO_VIDEO,         // Video app: empty state
    NV_STR_APP_RECORDER,     // Voice Recorder app name
    NV_STR_REC_EMPTY,        // Recorder: no recordings yet
    NV_STR_NO_MIC,           // Recorder: microphone unavailable
    // ---- System Monitor (task manager) ----
    NV_STR_APP_SYSMON,       // launcher label
    NV_STR_SM_PERF,          // tab: Performance
    NV_STR_SM_PROC,          // tab: Processes
    NV_STR_SM_SERVICES,      // tab: Services
    NV_STR_SM_SYSTEM,        // perf card: System
    NV_STR_SM_INTERNAL,      // perf card: Internal RAM (SRAM)
    NV_STR_SM_FREQ,          // perf: CPU frequency label
    NV_STR_SM_UPTIME,        // perf: uptime label
    NV_STR_SM_STACK,         // processes column: stack free
    NV_STR_SM_STATE,         // processes column: state
    NV_STR_SM_CORE,          // processes column: core affinity
    NV_STR_SM_PRIO,          // processes column: priority
    NV_STR_SM_STOPPED,       // state: stopped
    NV_STR_SM_READY,         // task state: ready
    NV_STR_SM_BLOCKED,       // task state: blocked
    NV_STR_SM_SUSPENDED,     // task/service state: suspended
    NV_STR_SM_WAITING,       // service state: on, waiting (for the network, a client...)
    NV_STR_SM_ERROR,         // service state: its last attempt failed
    NV_STR_LAUNCH_NO_MEMORY, // toast: an app could not open, not enough free RAM
    NV_STR_SM_LARGEST,       // memory: largest free block
    NV_STR_GENERATING_THUMBS, // Gallery: first-run thumbnail-cache backlog toast
    // ---- App Store (remote WASM app catalog) ----
    NV_STR_STORE_STORE,        // tab: Store
    NV_STR_STORE_INSTALLED,    // tab / status: Installed
    NV_STR_STORE_INSTALL,      // button: Install
    NV_STR_STORE_UPDATE,       // button: Update
    NV_STR_STORE_INSTALLING,   // status: Installing…
    NV_STR_STORE_UPDATE_AVAIL, // status: Update available
    NV_STR_STORE_UPD_ONE,      // notification: "%s: update available"
    NV_STR_STORE_UPD_N,        // notification: "%d app updates available: %s"
    NV_STR_STORE_UPD_CHECK,    // Settings switch: check the store for app updates in the background
    NV_STR_STORE_NOT_INSTALLED,// status: Not installed
    NV_STR_STORE_ALL,          // category filter: All
    NV_STR_STORE_APPS,         // chip: native apps (not console games)
    NV_STR_STORE_TOTAL_FMT,    // "%d apps and games" above the chips
    NV_STR_STORE_FEATURED,     // category filter / badge: Featured
    NV_STR_STORE_CONTACTING,   // status: Contacting store…
    NV_STR_STORE_EMPTY,        // empty state: no apps for this region
    NV_STR_STORE_REFRESH,      // button: Refresh
    NV_STR_STORE_RETRY,        // button: Retry
    NV_STR_STORE_NEEDS_OS,     // status: app needs a newer OS (ABI)
    NV_STR_STORE_SOURCE,       // label: Source
    NV_STR_STORE_REGION,       // label: Region
    NV_STR_STORE_NO_SD,        // empty state: insert SD to install
    NV_STR_STORE_SEARCH_HINT,  // search field placeholder
    NV_STR_STORE_BY_FMT,       // "by %s" (author)
    NV_STR_STORE_LICENSE,      // label: License
    NV_STR_STORE_WEBPAGE,      // label: the app's web page (credits)
    NV_STR_STORE_GUIDE,        // label: the app's guide (QR to <store>/docs/<id>.html)
    NV_STR_STORE_GUIDE_SCAN,   // hint next to the guide QR: scan it with a phone
    NV_STR_STORE_TERMINAL,     // detail note: a terminal program has no window, runs in the Terminal
    NV_STR_STORE_UNINSTALL,    // button: Uninstall
    NV_STR_STORE_CONFIRM_DEL,  // armed uninstall: tap again
    NV_STR_STORE_UNINSTALLED,  // toast: Uninstalled
    NV_STR_STORE_NO_RESULTS,   // search / filter matched nothing
    NV_STR_STORE_COUNT_FMT,    // "%d installed"
    NV_STR_STORE_NONE,         // Installed tab empty state
    NV_STR_STORE_UNREACHABLE,  // catalog fetch failed
    NV_STR_STORE_OFFLINE,      // catalog fetch failed: no Wi-Fi link
    NV_STR_STORE_FAILED,       // toast: install failed
    NV_STR_STORE_DONE_FMT,     // notification: "%s: installed" (Store screen closed meanwhile)
    NV_STR_STORE_FAIL_FMT,     // notification: "%s: install failed" (Store screen closed meanwhile)
    NV_STR_PPA_RETIRED,        // notification: the 2D accelerator (PPA) stopped, restart to recover
    NV_STR_STORE_IS_INSTALLED, // status: Installed (one app)
    NV_STR_STORE_PERMS,        // label: Permissions
    NV_STR_PERM_GFX,           // permission names
    NV_STR_PERM_UI,
    NV_STR_PERM_LOG,
    NV_STR_PERM_NET,
    NV_STR_PERM_FS,
    NV_STR_PERM_HOME,
    NV_STR_PERM_NONE,
    // ---- file associations (nv_open) + Files + wallpaper ----
    NV_STR_OPEN_WITH,          // chooser title / button: "Open with"
    NV_STR_OPEN_WITH_FMT,      // primary button: "Open with %s"
    NV_STR_REMEMBER_CHOICE,    // chooser switch
    NV_STR_NO_APP_FOR_FILE,    // no handler for this type
    NV_STR_FILE_NOT_FOUND,
    NV_STR_FILE_PROTECTED,     // a file that holds keys (nv_sealed): not opened, copied or renamed
    NV_STR_OPEN_FAILED,
    NV_STR_DEFAULT_TAG,        // chooser badge on the current default
    NV_STR_ASK_EVERY_TIME,     // default-app picker: no default
    NV_STR_SET_DEFAULT_APPS,   // settings category: Default apps
    NV_STR_DEFAULT_APPS_HINT,
    NV_STR_RESET_DEFAULTS,
    NV_STR_PREVIEW,            // Files read-only viewer (handler label)
    NV_STR_PREVIEW_TRUNC_FMT,  // "Preview limited to the first %u KB"
    NV_STR_DETAILS,            // Files: file details page / button
    NV_STR_TYPE,
    NV_STR_SIZE,
    NV_STR_MODIFIED,
    NV_STR_LOCATION,
    NV_STR_KIND_FOLDER,        // file kinds (nv_open_kind_label)
    NV_STR_KIND_TEXT,
    NV_STR_KIND_IMAGE,
    NV_STR_KIND_AUDIO,
    NV_STR_KIND_VIDEO,
    NV_STR_KIND_APP,
    NV_STR_KIND_ARCHIVE,
    NV_STR_KIND_FILE,
    NV_STR_WALLPAPER,          // settings row label
    NV_STR_SET_WALLPAPER,      // action: Set as wallpaper
    NV_STR_WALLPAPER_BUSY,
    NV_STR_WALLPAPER_DONE,
    NV_STR_WALLPAPER_FAILED,
    NV_STR_WALLPAPER_REMOVE,
    NV_STR_WALLPAPER_DEFAULT,  // settings: no custom wallpaper (theme gradient)
    NV_STR_PLACES,            // places root (Files)
    NV_STR_USB_DRIVE,         // generic USB volume name
    NV_STR_USB_NO_MEDIA,      // reader slot without a card
    NV_STR_USB_EJECTED,
    NV_STR_USB_UNFORMATTED,
    NV_STR_USB_UNREADABLE,
    NV_STR_EJECT,
    NV_STR_EJECT_BUSY,
    NV_STR_FORMAT,
    NV_STR_FORMAT_CONFIRM,    // two-step format
    NV_STR_FORMAT_BUSY,
    NV_STR_FORMAT_DONE,
    NV_STR_FORMAT_FAILED,
    NV_STR_FORMAT_FAT32,      // format choice
    NV_STR_FORMAT_EXFAT,      // format choice
    NV_STR_COPY,
    NV_STR_MOVE,
    NV_STR_PASTE_HERE_FMT,    // %s = item name
    NV_STR_COPYING_FMT,       // %u = percent, %s = file
    NV_STR_MOVING_FMT,        // %u = percent, %s = file
    NV_STR_COPY_DONE,
    NV_STR_MOVE_DONE,
    NV_STR_FILEOP_FAILED,
    NV_STR_FILEOP_CANCELLED,
    NV_STR_FILEOP_BUSY,
    NV_STR_FILEOP_INTO_SELF,
    NV_STR_USB_READY_FMT,     // notification, %s = volume name
    NV_STR_USB_REMOVED,
    NV_STR_READ_ONLY,
    NV_STR_STORAGE_USB,       // settings section
    NV_STR_USB_HINT,          // settings hint
    NV_STR_USB_PC_MODE,
    NV_STR_USB_TO_ACCESSORIES,
    NV_STR_FREE_OF_FMT,       // %s free of %s (pre-formatted sizes)
    NV_STR_USB_DEVICES,
    NV_STR_MEASURING,         // free space being computed
    NV_STR_USB_NEEDS_DIRECT,  // device behind a hub that needs the port
    NV_STR_DEP_SYSTEM_FMT,     // run/install refused: "Needs %s %s - update the system" (component, version)
    NV_STR_DEP_PACKAGE_FMT,    // run refused: "Needs %s %s - install it from the Store"
    NV_STR_DEP_IS_LIBRARY,     // a library package can't be opened
    NV_STR_STORE_REQUIRES,     // detail label: Requires
    NV_STR_STORE_DEP_READY,    // dependency status: already there
    NV_STR_STORE_DEP_INSTALL,  // dependency status: installed together with the app
    NV_STR_STORE_DEP_SYSTEM,   // dependency status: needs a system update
    NV_STR_STORE_COMPONENT,    // badge: a component (library), not an app
    NV_STR_STORE_USED_BY_FMT,  // uninstall refused: "Used by %s"
    NV_STR_STORE_DEP_INST_FMT, // progress: "Installing %s..."
    NV_STR_WEB_PAIR_TITLE,     // web pairing prompt: title
    NV_STR_WEB_PAIR_HINT,      // web pairing prompt: what to do with the code
    NV_STR_WEB_PAIR_FROM_FMT,  // web pairing prompt: %s = requester address
    NV_STR_WEB_PAIR_LEFT_FMT,  // web pairing prompt: %d:%02d = minutes:seconds left
    NV_STR_WEB_ACCESS,         // security page: web access section
    NV_STR_WEB_ACCESS_HINT,    // security page: how pairing works
    NV_STR_WEB_PAIRED_NONE,    // security page: empty paired-device list
    NV_STR_WEB_REVOKE,         // security page: revoke one paired device
    NV_STR_WEB_REVOKE_ALL,     // security page: revoke every paired device
    NV_STR_KEYDECK_SECTION,    // security page: remote keyboard section
    NV_STR_KEYDECK_ENABLE,     // security page: KeyDeck on/off (LAN keyboard, port 5588)
    NV_STR_SS_ALWAYS,          // security page: Second Screen ready from power-on (listens on LAN/USB)
    NV_STR_SET_HOME,           // settings rail: Home Assistant / MQTT page
    NV_STR_HA_SECTION,         // home page: section title
    NV_STR_HA_HINT,            // home page: what the integration does
    NV_STR_HA_ENABLE,          // home page: connect switch
    NV_STR_HA_HOST,            // home page: broker host placeholder
    NV_STR_HA_PORT,            // home page: port placeholder
    NV_STR_HA_USER,            // home page: username placeholder
    NV_STR_HA_PASS,            // home page: password placeholder (none saved)
    NV_STR_HA_PASS_KEEP,       // home page: password placeholder (one is saved)
    NV_STR_HA_SAVE,            // home page: save + reconnect button
    NV_STR_HA_REPUBLISH,       // home page: re-send discovery button
    NV_STR_HA_STATUS,          // home page: status row label
    NV_STR_HA_DEVICE_ID,       // home page: node id row label
    NV_STR_HA_ST_OFF,          // status: disabled
    NV_STR_HA_ST_NO_BROKER,    // status: no broker configured
    NV_STR_HA_ST_WAIT_NET,     // status: waiting for network
    NV_STR_HA_ST_CONNECTING,   // status: connecting
    NV_STR_HA_ST_CONNECTED,    // status: connected
    NV_STR_HA_ST_ERROR,        // status: connection failed (detail appended)
    NV_STR_PERM_TITLE,         // store detail: sensitive permissions heading
    NV_STR_PERMD_NET,           // permission: Internet
    NV_STR_PERMD_LAN,           // permission: home network devices
    NV_STR_PERMD_WS,            // permission: live connections
    NV_STR_PERMD_MQTT,          // permission: MQTT broker
    NV_STR_PERMD_HA,            // permission: Home Assistant
    NV_STR_PERMD_FS,            // permission: files on the SD card
    NV_STR_PERMD_CAMERA,        // permission: camera
    NV_STR_PERMD_MIC,           // permission: microphone
    NV_STR_PERM_ACCEPT,        // store: install button once permissions are shown
    NV_STR_PERM_REVIEW,        // store: status line asking to review permissions
    NV_STR_PERM_NEW,           // store: an update asks for new permissions
    NV_STR_PERM_APPS,          // settings security: app permissions section
    NV_STR_PERM_APPS_NONE,     // settings security: no app with sensitive permissions
    NV_STR_STORE_UNSIGNED,     // settings security: developer switch for unsigned store apps
    NV_STR_HA_API_SECTION,     // home page: Home Assistant API section (apps)
    NV_STR_HA_API_HINT,        // home page: what the URL + token are for
    NV_STR_HA_API_URL,         // home page: Home Assistant URL placeholder
    NV_STR_HA_API_TOKEN,       // home page: token placeholder (none saved)
    NV_STR_HA_API_TOKEN_KEEP,  // home page: token placeholder (one is saved)
    NV_STR_SET_BLUETOOTH,         // settings category: Bluetooth (devices + game controllers)
    NV_STR_BT,                    // bluetooth page: on/off switch
    NV_STR_BT_OFF,                // bluetooth state: off
    NV_STR_BT_STARTING,           // bluetooth state: starting
    NV_STR_BT_READY,              // bluetooth state: ready
    NV_STR_BT_SCANNING,           // bluetooth state: scanning
    NV_STR_BT_CONNECTING_FMT,     // bluetooth state: %s = device being paired
    NV_STR_BT_ERROR,              // bluetooth state: error (details follow)
    NV_STR_BT_HINT,               // bluetooth page: which pads work wirelessly
    NV_STR_BT_SCAN,               // bluetooth page: start discovery
    NV_STR_BT_STOP,               // bluetooth page: stop discovery
    NV_STR_BT_FOUND,              // bluetooth page: scan results section
    NV_STR_BT_NONE_FOUND,         // bluetooth page: empty scan results
    NV_STR_BT_PAIRED,             // bluetooth page: bonded devices section
    NV_STR_BT_FORGET,             // bluetooth page: delete a bond
    NV_STR_BT_N_CONNECTED_FMT,    // rail subtitle: %d = controllers connected
    NV_STR_PADS,                  // bluetooth page: connected controllers section
    NV_STR_PADS_NONE,             // bluetooth page: no controller connected
    NV_STR_PAD_MAPPED,            // controller row: layout from the mapping database
    NV_STR_PAD_GENERIC,           // controller row: guessed layout
    NV_STR_PAD_TEST_HINT,         // bluetooth page: how to open the tester
    NV_STR_PAD_RUMBLE,            // controller tester: vibration test button
    NV_STR_BT_IS_PAIRED,          // scan result caption: already paired
    NV_STR_BT_OWN_ADDR_FMT,       // bluetooth page: %s = this board's BLE address
    NV_STR_BT_KIND_UNKNOWN,       // device kind (nv_bt_kind_t order, keep in lockstep): unknown / nameless
    NV_STR_BT_KIND_GAMEPAD,       // device kind: gamepad
    NV_STR_BT_KIND_KEYBOARD,      // device kind: keyboard
    NV_STR_BT_KIND_MOUSE,         // device kind: mouse / touchpad
    NV_STR_BT_KIND_HID,           // device kind: other input device
    NV_STR_BT_KIND_PHONE,         // device kind: phone
    NV_STR_BT_KIND_COMPUTER,      // device kind: computer / tablet
    NV_STR_BT_KIND_WATCH,         // device kind: watch / wearable
    NV_STR_BT_KIND_AUDIO,         // device kind: headphones / speaker
    NV_STR_BT_KIND_TV,            // device kind: TV / display
    NV_STR_BT_KIND_TAG,           // device kind: tracker tag / beacon
    NV_STR_BT_KIND_SENSOR,        // device kind: sensor / appliance
    NV_STR_BT_CONNECTABLE,        // scan result caption: accepts connections
    NV_STR_BT_ONLY_HID,           // toast: tapped a device that isn't a keyboard / mouse / controller
    NV_STR_BT_NOT_CONNECTABLE,    // toast: tapped a device that doesn't accept connections
    NV_STR_BT_MORE_FMT,           // bluetooth page: %d = scan results not listed
    NV_STR_BT_NOT_CONNECTED,      // paired row caption: not connected now
    NV_STR_STORE_DISCOVER,    // store chip / home view: Discover
    NV_STR_STORE_TOP,         // store shelf + chip: most downloaded apps
    NV_STR_STORE_NEW,         // store shelf + chip: newest apps
    NV_STR_STORE_RECENT,      // store shelf: recently updated apps
    NV_STR_STORE_SEE_ALL,     // store shelf header button
    NV_STR_STORE_DL_FMT,      // store card/detail: %u = install count
    NV_STR_STORE_ADDED,       // store detail: release date label
    NV_STR_STORE_UPDATED_ON,  // store detail/card: last update date label
    NV_STR_STORE_WHATS_NEW,   // store detail: what's new in this version
    NV_STR_STORE_NEW_BADGE,   // store card badge for an app released in the last 14 days
    NV_STR_STORE_SIZE,        // store detail: download size
    NV_STR_STORE_VERSION,     // store detail: version
    NV_STR_STORE_CATEGORY,    // store detail: category
    NV_STR_STORE_FILES_FMT,   // store detail: %u = number of asset files in the package
    NV_STR_STORE_STATS_ENABLE, // security page: anonymous install counter on/off
    NV_STR_STORE_SYSTEM_BADGE, // store: app the OS relies on, installed by the system
    NV_STR_STORE_SYSTEM_LOCKED,// uninstall refused: it is a system app
    NV_STR_SETUP_WELCOME,         // setup wizard: first page title
    NV_STR_SETUP_LANG_SUB,        // setup: language page subtitle
    NV_STR_SETUP_STEP_FMT,        // setup: %d = step, %d = steps
    NV_STR_SETUP_NEXT,            // setup: next button
    NV_STR_SETUP_SKIP,            // setup: skip an optional step
    NV_STR_SETUP_START,           // setup: last button
    NV_STR_SETUP_WIFI_T,          // setup: Wi-Fi page title
    NV_STR_SETUP_WIFI_SUB,        // setup: Wi-Fi page subtitle
    NV_STR_SETUP_WIFI_NORADIO,    // setup: board without Wi-Fi
    NV_STR_SETUP_WIFI_OK_FMT,     // setup: %s = network name
    NV_STR_SETUP_TIME_T,          // setup: date/time page title
    NV_STR_SETUP_TIME_SUB,        // setup: date/time page subtitle
    NV_STR_SETUP_SYNCED,          // setup: clock synced
    NV_STR_SETUP_NOT_SYNCED,      // setup: clock not synced yet
    NV_STR_SETUP_SEC_T,           // setup: security page title
    NV_STR_SETUP_SEC_SUB,         // setup: security page subtitle
    NV_STR_SETUP_PIN_OK,          // setup: a PIN is set
    NV_STR_SETUP_STATS_T,         // setup: statistics page title
    NV_STR_SETUP_STATS_SUB,       // setup: statistics page subtitle
    NV_STR_SETUP_STATS_SENT,      // setup: what is sent
    NV_STR_SETUP_STATS_NEVER,     // setup: what is never sent
    NV_STR_SETUP_STATS_QR,        // setup: QR caption for the privacy notice
    NV_STR_SETUP_STATS_YES,       // setup: consent button (equal weight to the no button)
    NV_STR_SETUP_STATS_NO,        // setup: refuse button
    NV_STR_SETUP_DONE_T,          // setup: last page title
    NV_STR_SETUP_DONE_SUB,        // setup: last page subtitle
    NV_STR_SETUP_TIP_HOME,        // setup tip: bottom edge
    NV_STR_SETUP_TIP_SHADE,       // setup tip: top edge
    NV_STR_SETUP_TIP_BACK,        // setup tip: left edge
    NV_STR_SETUP_TIP_STORE,       // setup tip: the store
    NV_STR_TELEMETRY_ENABLE,
    NV_STR_SETUP_AGAIN,           // about page: run the setup wizard again      // security page: the one statistics consent switch
    NV_STR_STORE_CATEGORIES,      // store: Categories page + chip
    NV_STR_STORE_CAT_BROWSE,      // store Discover: section title
    NV_STR_STORE_APPS_FMT,        // store: %d = number of apps
    NV_STR_STORE_CATS_SUB_FMT,    // store: %d categories, %d apps
    NV_STR_STORE_CONSOLES,        // store: emulated platforms hub (chip, page, Discover shelf)
    NV_STR_STORE_CONSOLES_SUB_FMT,// store: %d platforms, %d games
    NV_STR_STORE_PART_FMT,        // store: a platform's part %d of %d
    NV_STR_STORE_PLAT_HITS_FMT,   // store search: "%s: %d found" in a platform not loaded
    NV_STR_KBD_LAYOUT,        // language page: physical keyboard layout section
    NV_STR_KBD_LAYOUT_AUTO,   // layout pill: follow the UI language
    NV_STR_UI_SECTION,        // settings: interface section
    NV_STR_UI_CLASSIC,        // settings: classic desktop switch
    NV_STR_UI_CLASSIC_AUTO,   // settings: classic when mouse + keyboard are connected
    NV_STR_UI_CLASSIC_NOTE,   // settings: what the classic desktop is
    NV_STR_UI_DEVICES_FMT,    // settings: %s mouse, %s keyboard (yes/no)
    NV_STR_YES,               // generic yes
    NV_STR_NO,                // generic no
    NV_STR_START,             // classic: Start button
    NV_STR_PROGRAMS,          // classic: Start > all programs
    NV_STR_SCREEN_OFF,        // classic: Start > turn the screen off
    NV_STR_DESK_ADD,          // classic: add an app icon to the desktop
    NV_STR_DESK_REMOVE,       // classic: remove an app icon from the desktop
    NV_STR_DESK_ARRANGE,      // classic: arrange desktop icons by name
    NV_STR_DESK_RESET,        // classic: default desktop icons
    NV_STR_SHOW_DESKTOP,      // classic: taskbar menu, go to the desktop
    NV_STR_DISPLAY_SETTINGS,  // classic: desktop menu, open display settings
    NV_STR_MOST_USED,        // classic: Start menu, most used apps
    NV_STR_MINIMIZE,         // classic: window title bar, minimize
    NV_STR_PINNED,            // classic Start: pinned apps
    NV_STR_ALL_APPS,          // classic Start: all apps link / title
    NV_STR_RECOMMENDED,       // classic Start: recent + most used
    NV_STR_APPS_SECTION,      // classic Start search: apps
    NV_STR_FILES_SECTION,     // classic Start search: files
    NV_STR_INDEXING,          // classic Start search: file index being built
    NV_STR_SEARCH_HINT,       // classic Start: search field placeholder
    NV_STR_PIN_START,         // classic: context menu, pin to Start
    NV_STR_UNPIN_START,       // classic: context menu, unpin from Start
    NV_STR_NET_SETTINGS,     // classic: Wi-Fi tray popup, open network settings
    NV_STR_SET_MOUSE,
    NV_STR_MOUSE_SPEED,
    NV_STR_MOUSE_WHEEL,
    NV_STR_MOUSE_INVERT,
    NV_STR_MOUSE_LEFT,
    NV_STR_MOUSE_CONNECTED,
    NV_STR_MOUSE_NONE,
    NV_STR_DESK_COLORS,
    NV_STR_PAL_NUCLEO,
    NV_STR_PAL_CYBER,
    NV_STR_PAL_AMBER,
    NV_STR_PAL_TEAL,
    NV_STR_ICONS,
    NV_STR_ICONS_ORIG,
    NV_STR_ICONS_TINT,
    NV_STR_ICONS_LINE,
    NV_STR_CUT,
    NV_STR_PASTE,
    NV_STR_SELECT_ALL,
    NV_STR_TOUCH_UI,
    NV_STR_SIGNAL,
    NV_STR_SIG_EXCELLENT,
    NV_STR_SIG_GOOD,
    NV_STR_SIG_FAIR,
    NV_STR_SIG_WEAK,
    NV_STR_WIFI_NOT_CONNECTED,
    NV_STR_DEL_N_FMT,
    NV_STR_REFRESH,
    NV_STR_N_SELECTED_FMT,
    NV_STR_SM_USED,
    NV_STR_SM_FREE,
    NV_STR_GAMES,
    NV_STR_SHOW_ALL,
    NV_STR_SET_CONTENT,                 // rail: system content packs
    NV_STR_CONTENT_T,                   // setup: content step title
    NV_STR_CONTENT_SUB,                 // setup: content step subtitle
    NV_STR_CONTENT_DOWNLOAD_FMT,        // button: download %s (size)
    NV_STR_CONTENT_CUSTOMIZE,           // setup: choose packs one by one
    NV_STR_CONTENT_ALL_OK,              // all recommended content installed
    NV_STR_CONTENT_MISSING_FMT,         // %d packs missing
    NV_STR_CONTENT_BACKGROUND,          // download continues in background
    NV_STR_CONTENT_PROGRESS_FMT,        // downloading %s %d%%
    NV_STR_CONTENT_WAIT_LIST,           // looking for the content list
    NV_STR_CONTENT_WAIT_NET,            // no network
    NV_STR_CONTENT_WAIT_SD,             // no SD card
    NV_STR_CONTENT_WAIT_STORE,          // content server unreachable
    NV_STR_CONTENT_WAIT_SPACE,          // not enough room on the SD
    NV_STR_CONTENT_WAIT_OTA,            // waiting for the system update check
    NV_STR_CONTENT_RETRY,               // button: retry
    NV_STR_CONTENT_ST_OK,               // pack state
    NV_STR_CONTENT_ST_MISSING,          // pack state
    NV_STR_CONTENT_ST_UPDATE,           // pack state
    NV_STR_CONTENT_ST_QUEUED,           // pack state
    NV_STR_CONTENT_ST_DAMAGED,          // pack state
    NV_STR_CONTENT_INSTALL,             // button
    NV_STR_CONTENT_UPDATE,              // button
    NV_STR_CONTENT_REPAIR,              // button
    NV_STR_CONTENT_VERIFY,              // button
    NV_STR_CONTENT_CANCEL,              // button
    NV_STR_CONTENT_GET_ALL_FMT,         // button: download every recommended pack (%s size)
    NV_STR_CONTENT_CHECK_ALL,           // button: verify every installed pack
    NV_STR_CONTENT_RECOMMENDED,         // badge
    NV_STR_CONTENT_WEB_LOCAL,           // web changed on the device
    NV_STR_CONTENT_NOTE_MISSING,        // notification
    NV_STR_CONTENT_NOTE_DONE,           // notification
    NV_STR_SD_UNRELIABLE,               // notification + Storage page: the microSD keeps failing
    NV_STR_APP_DMD,                     // launcher: the DMD Pinball app
    NV_STR_DMD_WAITING,
    NV_STR_DMD_SETUP_FMT,               // DMD idle page: dmdext setup (%s = ws:// URL)
    NV_STR_DMD_NO_WIFI,
    NV_STR_DMD_PORT_FAIL_FMT,
    NV_STR_DMD_HOLD_HINT,
    NV_STR_DMD_TOO_BIG_FMT,
    NV_STR_DMD_ST_ADDRESS,
    NV_STR_DMD_ST_PC,
    NV_STR_DMD_ST_NONE,
    NV_STR_DMD_ST_GAME,
    NV_STR_DMD_ST_SIZE,
    NV_STR_DMD_ST_FPS,
    NV_STR_DMD_COLOR,
    NV_STR_DMD_COLORS,                  // DMD colour pills, newline-separated (first = the PC's colour)
    NV_STR_DMD_BRIGHT,
    NV_STR_DMD_SHAPE,
    NV_STR_DMD_SHAPES,                  // DMD dot shape pills, newline-separated
    NV_STR_DMD_THEME,                   // DMD: the Popper menu's look (Minimal / DMD)
    NV_STR_DMD_THEMES,                  // its pills, newline-separated
    NV_STR_DMDM_STATS1_FMT,             // DMD menu: the stats line for exactly one game ("%s" = time)
    NV_STR_DMDQ_TABLES,
    NV_STR_DMDQ_QUIT,
    NV_STR_DMDQ_SETTINGS,
    NV_STR_DMDQ_FIT,
    NV_STR_DMDQ_FIT_ALL,
    NV_STR_DMDQ_FIT_NAMES,
    NV_STR_DMDQ_FIT_TIP_FMT,
    NV_STR_DMDQ_RB_ON,
    NV_STR_DMDQ_RB_OFF,
    NV_STR_DMDC_TITLE,
    NV_STR_DMDC_S2,
    NV_STR_DMDC_PANEL,
    NV_STR_DMDC_S2_NAMES,
    NV_STR_DMDC_DOTS,
    NV_STR_DMDC_DOTS_FIT,
    NV_STR_DMDC_DOTS_ORIG,
    NV_STR_DMDC_MARGIN,
    NV_STR_DMDC_RESTART,
    NV_STR_DMDC_NEXT,
    NV_STR_DMDC_SAVED,
    NV_STR_DMDC_FAIL_FMT,
    NV_STR_DMDC_NO_S2,
    NV_STR_DMDC_NONE,
    NV_STR_DMDQ_REPLACE_FMT,
    NV_STR_DMDQ_REPLACE_OK,
    NV_STR_DMDQ_QUITTING,
    NV_STR_DMDQ_NO_PC,
    NV_STR_DMDS_BACKGLASS,
    NV_STR_DMDS_INFO,
    NV_STR_DMDS_HELP,
    NV_STR_DMDS_DMD,
    NV_STR_DMDS_TOPPER,
    NV_STR_DMDS_HINT,
    NV_STR_DMDN_BACK,       // Popper's selection on a menu entry, not a table: "Go Back"
    NV_STR_DMDN_EXIT,       // ... "Exit"
    NV_STR_DMDN_PLAYLIST,   // ... a playlist
    NV_STR_DMDN_MENU,       // ... any other entry
    NV_STR_DMDN_ON_FMT,     // "On Popper: Go Back" (%s: Popper's own label)
    NV_STR_DMDF_TITLE,
    NV_STR_DMDF_ALL,
    NV_STR_DMDF_EMPTY,
    NV_STR_DMDM_EMPTY_FAV,
    NV_STR_DMDQ_PLAYING_FMT,
    NV_STR_DMD_GLOW,
    NV_STR_DMD_ROTATION,
    NV_STR_DMD_PORT,
    NV_STR_DMD_BOOT,
    NV_STR_DMD_RESUME,
    NV_STR_DMD_EXIT,
    NV_STR_DMD_FIT,
    NV_STR_DMD_FITS,
    NV_STR_DMD_CLOCK,
    NV_STR_DMD_TEST,
    NV_STR_DMDC_FIT_DESCS,
    NV_STR_DMDC_ALL_DESC_FMT,
    NV_STR_DMDC_ALL_TABLES,
    NV_STR_DMDC_LENS,
    NV_STR_DMD_SEC_SCREEN,
    NV_STR_DMD_SEC_DOTS,
    NV_STR_DMD_SEC_MENU,
    NV_STR_DMD_SEC_SYSTEM,
    NV_STR_DMD_LAYOUT,
    NV_STR_DMD_LAYOUT_PICK,
    NV_STR_DMD_LAYOUT_TABLE_FMT,
    NV_STR_DMDM_SCREENS,
    NV_STR_DMDC_S2_DESCS,
    NV_STR_DMDC_IMAGES_FMT,
    NV_STR_DMDC_IMG_NAMES,
    NV_STR_DMDC_LOADING,
    NV_STR_DMDC_S2_DMD,
    NV_STR_DMDC_NOYES,
    NV_STR_DMDC_DUAL,
    NV_STR_DMDC_DUAL_NAMES,
    NV_STR_DMDC_DUAL_NOTE,
    NV_STR_DMDC_S2_PER_TABLE,
    NV_STR_DMDC_S2_ALL,
    NV_STR_DMDC_S2_ALL_NAMES,
    NV_STR_DMDC_S2_ALL_OLD,
    NV_STR_DMDC_S2_FOLLOW,
    NV_STR_DMDC_S2_FOLLOW_FMT,
    NV_STR_DMDC_NO_B2S,
    NV_STR_DMDC_FP,
    NV_STR_DMDC_FP_NAMES,
    NV_STR_DMDC_FP_DESCS,
    NV_STR_DMDM_TITLE,
    NV_STR_DMDM_RECENT,
    NV_STR_DMDM_NEW,
    NV_STR_DMDM_TOP,
    NV_STR_DMDM_FAV,
    NV_STR_DMDM_ALL,
    NV_STR_DMDM_RANDOM,
    NV_STR_DMDM_PLAY,
    NV_STR_DMDM_HELP,
    NV_STR_DMDM_BACK,
    NV_STR_DMDM_EMPTY,
    NV_STR_DMDM_LOADING,
    NV_STR_DMDM_STATS_FMT,
    NV_STR_DMDM_LAST_FMT,
    NV_STR_DMDM_NEVER,
    NV_STR_DMDM_SCORES,
    NV_STR_DMDM_LAUNCHING_FMT,
    NV_STR_DMDM_LAUNCH_FAIL_FMT,
    NV_STR_DMDM_INGAME_FMT,
    NV_STR_DMDM_TODAY,
    NV_STR_DMDM_YESTERDAY,
    NV_STR_DMDM_DAYS_FMT,
    NV_STR_DMDM_PLAYS_FMT,
    NV_STR_DMDM_ADDED_FMT,
    NV_STR_DMDM_ANOTHER,
    NV_STR_DMDM_STARTING,
    NV_STR_DMDM_TIMEOUT,
    NV_STR_DMDM_FAVOURITE,
    NV_STR_DMDM_TOUCH,
    NV_STR_DMDM_LAST_REL_FMT,
    NV_STR_DMDM_SEND_FAIL,      // DMD menu: a request could not go over the cable (busy / no bridge)
    NV_STR_DMDM_LIST_FAIL,      // ... the PC could not give the table list
    NV_STR_DMDM_LAUNCH_FAIL,    // ... the PC refused to start the table
    NV_STR_DMDM_NO_HELP,        // ... no instructions for this table
    NV_STR_DMDQ_QUIT_FAIL,      // ... the PC could not close the game
    NV_STR_DMDM_CATS,           // ... the bridge's game categories, newline-separated (shooter maze platform sport arcade pc)
    NV_STR_DMDX_PORT_RANGE,
    NV_STR_DMDX_NO_ADDR,
    NV_STR_DMDX_SHADES_FMT,
    NV_STR_DMDX_COLOURS_FMT,
    NV_STR_DMDX_FMT_CLOCK,
    NV_STR_DMDX_FMT_SCORE,
    NV_STR_DMDX_ROT_CLASSIC,
    NV_STR_DMDX_AUTO_LATER,
    NV_STR_DMDX_S2_DMD_KEEP,
    NV_STR_DMDX_DOT_SIZE,
    NV_STR_DMDX_LEAVE_TITLE,
    NV_STR_DMDX_LEAVE_GAME,
    NV_STR_DMDX_LEAVE_IDLE,
    NV_STR_DMDX_STAY,
    NV_STR_DMDX_LEAVE_OK,
    NV_STR_DMDM_AFTER_GAME,
    NV_STR_DMDM_HELP_FAIL,
    NV_STR_DMDM_CRASHED_FMT,
    NV_STR_DMDX_INFO_FAIL,
    NV_STR_DMDX_BRIDGE,
    NV_STR_DMDX_POPPER_OK,
    NV_STR_DMDX_POPPER_NO,
    NV_STR_APP_SHEETS,                  // the spreadsheet app (Fogli)
    NV_STR_KIND_SHEET,                  // file kind: spreadsheet
    NV_STR_SHEETS_NEW,                  // Files: new spreadsheet in this folder
    NV_STR_SHEETS_ANALYZE,              // file action: open in Fogli with ANIMA
    NV_STR_DL_TITLE,                    // notification title: the system downloader (nv_dl)
    NV_STR_DL_DONE_FMT,                 // notification: %s = what was downloaded
    NV_STR_DL_FAILED_FMT,               // notification: %s = what failed (details in the app)
    NV_STR_VID_PLAYER,                  // video settings panel title
    NV_STR_VID_REPEAT,                  // video settings: repeat mode
    NV_STR_VID_REP_OFF,                 // repeat: off
    NV_STR_VID_REP_ALL,                 // repeat: every video
    NV_STR_VID_REP_ONE,                 // repeat: this video
    NV_STR_VID_ASPECT,                  // video settings: aspect ratio
    NV_STR_VID_FIT,                     // aspect: fit inside the screen
    NV_STR_VID_STRETCH,                 // aspect: stretch to the screen
    NV_STR_VID_ZOOM,                    // aspect: zoom to fill
    NV_STR_VID_AWAKE,                   // video settings: keep the screen on while playing
    NV_STR_VID_FPS,                     // video settings: show the codec/fps badge
    NV_STR_VID_LIST,                    // video: the clip list panel title
    NV_STR_VID_UNSUPPORTED,             // video: the file's format cannot be played
    NV_STR_COUNT
} nv_str_id_t;

// Load the saved language from nv_config ("lang", default NV_LANG_EN), clamped to range.
void nv_i18n_init(void);

// Set the active language. No-op if unchanged; otherwise persists it and publishes
// NV_EV_LANG_CHANGED (payload: const nv_lang_t*).
void nv_i18n_set_lang(nv_lang_t l);

// The active language.
nv_lang_t nv_i18n_get_lang(void);

// Translated string for `id` in the active language. Falls back to English when the cell
// is missing/empty; returns "" for an out-of-range id. Never returns NULL.
const char *nv_tr(nv_str_id_t id);

// Native display name of a language ("English", "Italiano", ...). "" if out of range.
const char *nv_lang_native_name(nv_lang_t l);

// Localized short calendar names in the active language (ASCII-safe; falls back to English).
// wday: 0=Sunday..6=Saturday (struct tm.tm_wday). mon: 0=January..11=December (tm.tm_mon).
// Static storage — never free.
const char *nv_i18n_wday_short(int wday);
const char *nv_i18n_month_short(int mon);

#ifdef __cplusplus
}
#endif
