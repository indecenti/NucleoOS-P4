# NucleoOS Anima ??? top-level project (ESP-IDF)
cmake_minimum_required(VERSION 3.16)
# WAMR (WebAssembly Micro Runtime) ships its ESP-IDF component inside the cloned reference tree;
# register it as an extra component dir so nv_wasm can REQUIRE `wamr`.
set(EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_SOURCE_DIR}/reference/wasm-micro-runtime/build-scripts/esp-idf/wamr")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Rev 3.x builds (sdkconfig.defaults.rev3, ESP-IDF 5.5.6+) keep their own component lock, so building one
# never rewrites the dependencies.lock that rev 0.x/1.x releases are built from (ESP-IDF 5.5.2).
set(_nv_idf "${IDF_VERSION_MAJOR}.${IDF_VERSION_MINOR}.${IDF_VERSION_PATCH}")
if(SDKCONFIG_DEFAULTS MATCHES "sdkconfig[.]defaults[.]rev3")
    idf_build_set_property(DEPENDENCIES_LOCK "${CMAKE_CURRENT_LIST_DIR}/dependencies.rev3.lock")
    if(_nv_idf VERSION_LESS 5.5.6)
        message(FATAL_ERROR "chip rev 3.x builds need ESP-IDF 5.5.6 or newer (5.5.2 fails to cold-boot rev 3.2); this is ${_nv_idf}")
    endif()
elseif(NOT _nv_idf VERSION_EQUAL 5.5.2)
    message(FATAL_ERROR "rev 0.x/1.x builds use ESP-IDF 5.5.2, the version every release and dependencies.lock are built with; this is ${_nv_idf}. For chip rev 3.x use tools/build_rev3.ps1")
endif()

# Demote GCC's stringop-truncation from error to warning project-wide (must be set BEFORE project()
# so it reaches every component's compile). Every nv_* site that trips it uses the safe
# `strncpy(dst, src, sizeof dst - 1); dst[sizeof dst - 1] = 0;` idiom (explicit NUL), so the
# diagnostic is a false positive. Matches the repo's existing per-component -Wno-error demotions.
idf_build_set_property(COMPILE_OPTIONS "-Wno-error=stringop-truncation" APPEND)
# Same rationale for misleading-indentation: a purely stylistic diagnostic the repo already demotes
# per-component (nv_anima). A forced clean rebuild surfaces it in several files; demote globally.
idf_build_set_property(COMPILE_OPTIONS "-Wno-error=misleading-indentation" APPEND)

# VERSION feeds the app descriptor (esp_app_get_description()->version) the OTA updater compares
# against and the About page shows. Bump on each release (the ota-release skill rewrites this line).
# Test builds of the update paths (docs/OTA.md "Testing") pass -DNV_TEST_VERSION=x.y.z together with
# -DNV_FWUP_PUBKEY=<test key> and optionally -DNV_OTA_FAULT=boot|late|ui|net, in their own build dir.
if(NV_TEST_VERSION)
    project(nucleos-anima VERSION ${NV_TEST_VERSION})
else()
project(nucleos-anima VERSION 1.2.197)
endif()

# sdkconfig drift guard: IDF applies sdkconfig.defaults* only to options an existing sdkconfig lacks,
# so a stale hand-edited sdkconfig silently overrides the committed defaults (it once built with NVS
# encryption on, which burns eFuse KEY5 on first boot). Stop the build instead; see the script.
idf_build_get_property(_nv_sdkconfig SDKCONFIG)
idf_build_get_property(_nv_defaults SDKCONFIG_DEFAULTS)
idf_build_get_property(_nv_python PYTHON)
if(NOT _nv_defaults)
    set(_nv_defaults "${CMAKE_CURRENT_SOURCE_DIR}/sdkconfig.defaults")
endif()
set(_nv_all_defaults "")
foreach(_d ${_nv_defaults})
    get_filename_component(_d "${_d}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    list(APPEND _nv_all_defaults "${_d}")
    if(EXISTS "${_d}.${IDF_TARGET}")
        list(APPEND _nv_all_defaults "${_d}.${IDF_TARGET}")
    endif()
endforeach()
execute_process(COMMAND ${_nv_python} "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_sdkconfig.py" "${_nv_sdkconfig}" ${_nv_all_defaults}
                RESULT_VARIABLE _nv_cfg_rc)
if(NOT _nv_cfg_rc EQUAL 0)
    message(FATAL_ERROR "sdkconfig contradicts sdkconfig.defaults* (details above)")
endif()

# Recovery app (flash layout v2, docs/OTA.md): its own small ESP-IDF project in recovery/, built
# alongside the firmware and written to the `recovery` partition by `idf.py flash` (and listed in
# build/flash_args, which tools/dist.py turns into the web flasher's parts).
include(ExternalProject)
idf_build_get_property(rec_python PYTHON)
idf_build_get_property(rec_idf_path IDF_PATH)
set(REC_BUILD_DIR "${CMAKE_BINARY_DIR}/recovery")
# Recovery runs on the same silicon as the firmware: a rev 3.x firmware build (sdkconfig.defaults.rev3)
# gets a rev 3.x recovery.
set(REC_DEFAULTS "${CMAKE_CURRENT_SOURCE_DIR}/recovery/sdkconfig.defaults")
if(NOT CONFIG_ESP32P4_SELECTS_REV_LESS_V3)
    list(APPEND REC_DEFAULTS "${CMAKE_CURRENT_SOURCE_DIR}/recovery/sdkconfig.defaults.rev3")
endif()
string(REPLACE ";" "|" REC_DEFAULTS_ARG "${REC_DEFAULTS}")
externalproject_add(recovery_app
    LIST_SEPARATOR |
    SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/recovery"
    BINARY_DIR "${REC_BUILD_DIR}"
    CMAKE_ARGS -DIDF_TARGET=${IDF_TARGET} -DIDF_PATH=${rec_idf_path}
               -DPYTHON_DEPS_CHECKED=1 -DPYTHON=${rec_python}
               -DSDKCONFIG=${REC_BUILD_DIR}/sdkconfig
               -DSDKCONFIG_DEFAULTS=${REC_DEFAULTS_ARG}
               -DNV_FWUP_PUBKEY=${NV_FWUP_PUBKEY}
    INSTALL_COMMAND ""
    BUILD_ALWAYS 1
    BUILD_BYPRODUCTS "${REC_BUILD_DIR}/nucleo-recovery.bin")
add_dependencies(app recovery_app)
partition_table_get_partition_info(rec_offset "--partition-name recovery" "offset")
esptool_py_flash_target_image(flash recovery "${rec_offset}" "${REC_BUILD_DIR}/nucleo-recovery.bin")
# ... and embedded in the firmware: a confirmed system writes it into the `recovery` slot when the slot
# holds something else (nv_ota sync_recovery), so recovery fixes reach every device over the air.
idf_component_get_property(ota_lib nv_ota COMPONENT_LIB)
target_add_binary_data(${ota_lib} "${REC_BUILD_DIR}/nucleo-recovery.bin" BINARY)
add_dependencies(${ota_lib} recovery_app)

# Relocate LVGL's 192 KB builtin heap pool (a static .bss array) out of scarce internal SRAM into
# PSRAM. LVGL reads CONFIG_LV_ATTRIBUTE_LARGE_RAM_ARRAY as the section attribute for that pool but
# exposes no Kconfig knob in this version, so inject it for the LVGL component only. EXT_RAM_BSS_ATTR
# is reachable in LVGL TUs via lv_conf_kconfig.h (includes esp_attr.h) and needs
# CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y (already set). The panel draw/render buffers are
# allocated separately with DMA caps by esp_lvgl_port; this pool only backs widget/object/style
# allocations, which are safe in cached PSRAM. Frees ~192 KB internal SRAM.
idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
target_compile_definitions(${lvgl_lib} PRIVATE "CONFIG_LV_ATTRIBUTE_LARGE_RAM_ARRAY=EXT_RAM_BSS_ATTR")
# LVGL is the UI's hot path ??? every frame is software-rendered (blend, fill, glyph and image
# draw loops) ??? yet the project builds at -Os. -O2 on this one component speeds rendering for a
# modest flash cost (the OTA slot has headroom); target options land after the global -Os, so they
# win. -O2 also enables deeper flow analysis: keep its extra diagnostics as warnings in third-party
# code rather than failing the build.
target_compile_options(${lvgl_lib} PRIVATE -O2 -Wno-error=maybe-uninitialized -Wno-error=array-bounds
                       -Wno-error=stringop-overflow)
# A failed LVGL assertion used to halt taskLVGL in LVGL's default `while(1);`: the screen froze
# until the board was power-cycled, and the task watchdog only printed the spinning PC. Trap
# instead: the panic stores a core dump in flash (tools/decode-coredump.ps1 shows who called) and
# the board reboots ??? an OTA image that trips it within its first 60 s is rolled back.
target_compile_definitions(${lvgl_lib} PRIVATE "LV_ASSERT_HANDLER=__builtin_trap()\;")

# Same for the WASM engine: WAMR's fast interpreter runs every app that ships no app.aot, and
# nv_wasm's host side holds the ABI v2 gfx primitives (rect/line/circle/tri/blit/text loops) every
# game frame goes through. nv_wasm is our own code, but -O2's deeper analysis still only warns.
foreach(comp wamr nv_wasm)
    idf_component_get_property(comp_lib ${comp} COMPONENT_LIB)
    target_compile_options(${comp_lib} PRIVATE -O2 -Wno-error=maybe-uninitialized
                           -Wno-error=array-bounds -Wno-error=stringop-overflow)
endforeach()

# -fstack-protector-strong on the code that parses what other people send: network services, file
# formats, store packages, WASM guests. The global setting stays -fstack-protector (NORM), which only
# guards char arrays: STRONG everywhere put +3.9 KB of canary code into IRAM (ISRs, flash-safe code)
# and the internal RAM budget had 0.3 KB left. These components keep their hot paths in flash.
foreach(comp wamr nv_wasm nv_web nv_secondscreen nv_media nv_vplayer nv_dmd nv_anima nv_appstore
             nv_ota nv_fwup nv_dl nv_mqtt nv_keydeck nv_apps nv_content nv_auth nv_bt nv_usb)
    idf_component_get_property(comp_lib ${comp} COMPONENT_LIB)
    target_compile_options(${comp_lib} PRIVATE -fstack-protector-strong)
endforeach()
