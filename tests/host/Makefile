# tests/host â€” PC-side unit tests and libFuzzer fuzzers for the firmware code that parses untrusted
# input (media files that reach the SD over the LAN, web API query strings and paths, auth headers, OTA manifests). Linux/WSL with
# clang >= 14 (libFuzzer) and gcc-multilib (the 32-bit builds: the P4 is RV32, and pointer/size_t
# overflows only show up at 32 bits). No ESP-IDF needed.
#
#   make                              unit tests, 64- and 32-bit, ASan + UBSan
#   make fuzz                         build every fuzzer, 64- and 32-bit
#   make fuzz-run F=avi A=x86 S=60    run one fuzzer for S seconds (seeds: corpus/F, finds: out/F)
#   make ci                           unit tests + every fuzzer for CI_SECS seconds on both arches
#   make clean
#
# From Windows:  wsl make -C /mnt/d/NucleoV2/tests/host ci

ROOT     := ../..
VP       := $(ROOT)/components/nv_vplayer
WEB      := $(ROOT)/components/nv_web
AUTH     := $(ROOT)/components/nv_auth
OTA      := $(ROOT)/components/nv_fwup
MQTT     := $(ROOT)/components/nv_mqtt
STORE    := $(ROOT)/components/nv_appstore
WASM     := $(ROOT)/components/nv_wasm
CC       := clang
CXX      := clang++
SAN      := -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
WARN     := -Wall -Wextra -Wno-unused-parameter
INC      := -I$(VP) -I$(WEB) -I$(AUTH)/include -I$(OTA)/include -I$(MQTT) -I$(STORE)/include -I$(WASM) -Iinclude -Iunit
CFLAGS   := -O1 -g $(SAN) $(WARN) $(INC) -D_GNU_SOURCE
CXXFLAGS := $(CFLAGS) -std=c++17
ARCHES   := x64 x86
m_x64    := -m64
m_x86    := -m32
CI_SECS  ?= 30
FUZZERS  := avi mp4 mpeg1 web auth ota fwup ha pkg netpol content nvzim nvhtml dmd dl jpeg cast
UNITS    := avi mp4 web auth ota fwup ha pkg netpol wasiro anima anima_nl anima_kb anima_agent wake date launcher content nvzim nvhtml vault sealed recwav dmd dl blitgeom jpeg cast sdbus

# firmware code under test (+ host stubs) per target
SRC_avi   := $(VP)/vp_avi.c
SRC_date  := $(ROOT)/components/nv_apps/nv_date_rel.c
# launcher: which installed packages get a home icon (header-only rule in nv_wasm.h)
FLAGS_launcher := -I$(WASM)/include
FLAGS_date := -I$(ROOT)/components/nv_apps
SRC_mp4   := $(VP)/vp_mp4.c
SRC_web   := $(WEB)/nv_web_util.cpp stub/nv_usb_stub.c
SRC_mpeg1 := stub/pl_mpeg_impl.c
SRC_auth  := $(AUTH)/nv_auth_core.cpp
SRC_ota   := $(OTA)/nv_ota_manifest.cpp
# fwup: the update safety net (policy decisions, journal / LKG records, the deflated safety copy) over
# the vendored miniz (the device uses the same API from the ESP32-P4 ROM)
SRC_fwup  := $(OTA)/nv_fwup_policy.cpp $(OTA)/nv_fwup_codec.cpp anima/third_party/miniz.c
FLAGS_fwup := -Ianima/third_party
SRC_ha    := $(MQTT)/nv_ha_proto.c
# dmd: the DMD app's WebSocket server side, dmdext networkstream decoder and dot renderer
SRC_dmd   := $(ROOT)/components/nv_dmd/dmd_core.c anima/third_party/miniz.c
FLAGS_dmd := -I$(ROOT)/components/nv_dmd -Ianima/third_party
SRC_pkg   := $(STORE)/nv_store_pkg.cpp
# content: system content packs - pack.sig v2, tree index, ustar reader, swap recovery
SRC_content := $(STORE)/nv_store_pkg.cpp $(STORE)/nv_store_tree.cpp $(ROOT)/components/nv_content/nv_content_plan.cpp
FLAGS_content := -I$(ROOT)/components/nv_content/include
SRC_netpol := $(ROOT)/components/nv_kernel/nv_net_policy.c $(MQTT)/nv_mqtt_topic.c
FLAGS_netpol := -I$(ROOT)/components/nv_kernel/include
# cast: NucleoCast (Second Screen) input from the LAN before pairing - request head, WebSocket frame
# headers, the sender's "hi", the trust list
SS        := $(ROOT)/components/nv_secondscreen
SRC_cast  := $(SS)/ss_parse.cpp anima/third_party/cJSON.c
FLAGS_cast := -I$(SS) -Ianima/third_party
# dl: the system downloader's pure parts - Metalink 4, the job record it resumes from, parts, app paths
SRC_dl   := $(ROOT)/components/nv_dl/nv_dl_core.c
FLAGS_dl := -I$(ROOT)/components/nv_dl/include -I$(ROOT)/components/nv_kernel/include
# nvzim: the ZIM reader of the Biblioteca app (ports/zim/nvzim) with its zstd and XZ Embedded
# decoders, fetched (pinned, sha256-checked) by ports/zim/fetch.sh into ports/zim/_src
ZIMP     := $(ROOT)/ports/zim
ZSTD_D   := $(ZIMP)/_src/zstd-1.5.7/lib
XZ_D     := $(ZIMP)/_src/xz-embedded-20240322
SRC_nvzim := $(ZIMP)/nvzim/nvzim.c $(ZIMP)/nvzim/nvzim_md5.c \
    $(addprefix $(ZSTD_D)/common/,debug.c entropy_common.c error_private.c fse_decompress.c pool.c threading.c xxhash.c zstd_common.c) \
    $(addprefix $(ZSTD_D)/decompress/,huf_decompress.c zstd_ddict.c zstd_decompress.c zstd_decompress_block.c) \
    $(addprefix $(XZ_D)/linux/lib/xz/,xz_crc32.c xz_crc64.c xz_dec_stream.c xz_dec_lzma2.c)
FLAGS_nvzim := -I$(ZIMP)/nvzim -I$(ZSTD_D) -I$(XZ_D)/linux/include/linux -I$(XZ_D)/userspace \
    -DZSTD_DISABLE_ASM -DZSTD_LEGACY_SUPPORT=0 -DXZ_USE_CRC64
$(ZIMP)/_src/%:
	bash $(ZIMP)/fetch.sh
# nvhtml: article pages to text for the zim tool and ANIMA (ports/zim/nvhtml)
SRC_nvhtml := $(ZIMP)/nvhtml/nvhtml.c
FLAGS_nvhtml := -I$(ZIMP)/nvhtml
# ANIMA: the whole engine (minus the Wi-Fi shim) over offline stand-ins for ESP-IDF (anima/stub,
# anima/anima_stubs.c) and a vendored cJSON; the SD root is ./anima_sd while the test runs.
ANIMA    := $(ROOT)/components/nv_anima
# anima_nl: the same engine, L0 phrased in natural Italian / English (unit/test_anima_nl.cpp)
SRC_anima_nl   = $(SRC_anima)
FLAGS_anima_nl = $(FLAGS_anima)
# anima_kb: the same engine over a miniature L1 index + deductive graph the test writes (unit/test_anima_kb.cpp)
SRC_anima_kb   = $(SRC_anima)
FLAGS_anima_kb = $(FLAGS_anima)
# anima_agent: LLM mode over a faked LAN Ollama: device-first clock, the env block, tools, inline ACT (unit/test_anima_agent.cpp)
SRC_anima_agent   = $(SRC_anima)
FLAGS_anima_agent = $(FLAGS_anima)
SRC_wake  := $(ROOT)/components/nv_wake/wake_core.c
FLAGS_wake := -I$(ROOT)/components/nv_wake -I$(ROOT)/components/nv_wake/include
SRC_anima := $(filter-out $(ANIMA)/nucleo_setup_shim.c $(ANIMA)/nucleo_anima_scan.c,$(wildcard $(ANIMA)/*.c)) anima/anima_stubs.c anima/third_party/cJSON.c anima/third_party/miniz.c
FLAGS_anima := -DANIMA_HOST -Ianima -DNUCLEO_SD_MOUNT='"anima_sd"' -Ianima/stub -Ianima/third_party -I$(ANIMA) -I$(ANIMA)/include \
               -I$(ROOT)/components/nv_kernel/include \
               -Wno-sign-compare -Wno-misleading-indentation -Wno-format-truncation -Wno-unused-function
# vault: what of teacher.json a page may see, the merge that keeps the stored keys, the relay's
# credential per host (components/nv_anima/nucleo_anima_vault.c, pure cJSON)
SRC_vault   := $(ANIMA)/nucleo_anima_vault.c anima/third_party/cJSON.c
FLAGS_vault := -I$(ANIMA)/include -Ianima/third_party
# sealed: which paths are a secret file to nv_sealed (every FatFs spelling of one, its .tmp copy) and the
# plain write/read path, settings encryption off (components/nv_kernel/nv_sealed.cpp over sealed/stub)
SRC_sealed   := $(ROOT)/components/nv_kernel/nv_sealed.cpp sealed/sealed_stubs.c
FLAGS_sealed := -Isealed/stub -I$(ROOT)/components/nv_kernel/include
# recwav: the voice recorder's mic->SD ring and its 512-byte WAV header (header-only nv_rec_wav.h)
FLAGS_recwav := -I$(ROOT)/components/nv_hal/include -pthread
# blitgeom: where a scaled (and ABI v19 turned) canvas lands on the panel, and touch back (header-only nv_blit_geom.h)
FLAGS_blitgeom := -I$(ROOT)/components/nv_hal/include
# sdbus: when a microSD card counts as unreliable, what a failure of the shared bus to the C6 does (header-only)
FLAGS_sdbus := -I$(ROOT)/components/nv_hal/include -I$(ROOT)/components/nv_hal
# jpeg: the ABI v19 hardware JPEG import's header probe and area-average scaler (header-only nv_jpeg_util.h)
# pl_mpeg loads uint32_t from unaligned addresses and left-shifts negative coefficients on purpose;
# both are well defined on the P4's RV32 (and the player is HW-verified). Keep those two checks off so
# the fuzzer reaches memory bugs.
FLAGS_mpeg1 := -fno-sanitize=alignment -fno-sanitize=shift-base   # no commas: they split $(call) args
# headers the firmware sources and harnesses include (a change rebuilds everything)
HDRS := $(wildcard $(ROOT)/components/nv_anima/*.h $(ROOT)/components/nv_anima/include/*.h $(VP)/*.h $(WEB)/*.h $(AUTH)/include/*.h $(OTA)/include/nv_ota_manifest.h $(OTA)/include/nv_fwup_policy.h $(OTA)/include/nv_fwup_codec.h $(MQTT)/nv_ha_proto.h $(STORE)/include/nv_store_pkg.h $(STORE)/include/nv_store_tree.h $(ROOT)/components/nv_content/include/nv_content_plan.h $(ROOT)/components/nv_kernel/include/nv_net_policy.h $(WASM)/nv_wasi_ro.h $(MQTT)/nv_mqtt_topic.h $(WASM)/include/nv_wasm.h $(WASM)/nv_jpeg_util.h $(ROOT)/ports/zim/nvzim/*.h $(ROOT)/ports/zim/nvhtml/*.h $(ROOT)/components/nv_kernel/include/nv_sealed.h $(ROOT)/components/nv_hal/include/nv_rec_wav.h $(ROOT)/components/nv_hal/include/nv_blit_geom.h $(ROOT)/components/nv_hal/include/nv_sd_judge.h $(ROOT)/components/nv_hal/include/nv_sd.h $(ROOT)/components/nv_hal/nv_sdio_policy.h $(ROOT)/components/nv_dmd/dmd_core.h $(ROOT)/components/nv_dl/include/nv_dl_core.h $(ROOT)/components/nv_secondscreen/ss_parse.h unit/*.h)

# Fuzzer working dirs (seed copy + finds + artifacts). 32-bit programs can't stat() a WSL /mnt/<drive>
# path (64-bit inode numbers -> EOVERFLOW), so on WSL they live under ~/.cache instead of here.
WORK ?= $(if $(filter /mnt/%,$(CURDIR)),$(HOME)/.cache/nucleov2-host,$(CURDIR))

.PHONY: all unit fuzz fuzz-run ci clean
all: unit

# $(1)=arch $(2)=output $(3)=sources $(4)=extra flags. C with $(CC), C++ with $(CXX), link with $(CXX).
define build_bin
	@mkdir -p $(2).obj
	@set -e; objs=""; for s in $(3); do o=$(2).obj/$$(basename $$s).o; \
	  case $$s in *.c) $(CC) $(m_$(1)) $(CFLAGS) $(4) -c $$s -o $$o ;; \
	              *)   $(CXX) $(m_$(1)) $(CXXFLAGS) $(4) -c $$s -o $$o ;; esac; \
	  objs="$$objs $$o"; done; \
	  $(CXX) $(m_$(1)) $(CXXFLAGS) $(4) $$objs -o $(2)
endef

define arch_target
build/$(1)/unit_$(2): unit/test_$(2).cpp $(SRC_$(2)) $(HDRS) Makefile
	$$(call build_bin,$(1),$$@,unit/test_$(2).cpp $(SRC_$(2)),$(FLAGS_$(2)))
endef
define arch_fuzzer
build/$(1)/fuzz_$(2): fuzz/fuzz_$(2).cpp $(SRC_$(2)) $(HDRS) Makefile
	$$(call build_bin,$(1),$$@,fuzz/fuzz_$(2).cpp $(SRC_$(2)),-fsanitize=fuzzer $(FLAGS_$(2)))
endef
$(foreach a,$(ARCHES),$(foreach u,$(UNITS),$(eval $(call arch_target,$(a),$(u)))))
$(foreach a,$(ARCHES),$(foreach f,$(FUZZERS),$(eval $(call arch_fuzzer,$(a),$(f)))))

# The ANIMA tests build their SD in the working directory, and on a WSL /mnt/<drive> checkout a 32-bit
# stat() of it fails (EOVERFLOW, see WORK): there they run from $(WORK)/run. The others read corpus/ here.
RUN_ANIMA := $(if $(filter /mnt/%,$(CURDIR)),$(WORK)/run,$(CURDIR))
unit: $(foreach a,$(ARCHES),$(addprefix build/$(a)/unit_,$(UNITS)))
	@set -e; mkdir -p $(RUN_ANIMA); for a in $(ARCHES); do for u in $(UNITS); do case $$u in \
	    anima*) (cd $(RUN_ANIMA) && $(CURDIR)/build/$$a/unit_$$u) ;; *) build/$$a/unit_$$u ;; esac; done; done
	@echo "UNIT OK"

fuzz: $(foreach a,$(ARCHES),$(addprefix build/$(a)/fuzz_,$(FUZZERS)))

# One fuzzer run: $(1)=target $(2)=arch $(3)=seconds. The committed seeds (corpus/<t>) are copied into
# $(WORK)/seeds; $(WORK)/out/<t> keeps what the fuzzer learned across runs (never committed).
define fuzz_one
	mkdir -p $(WORK)/out/$(1) $(WORK)/seeds && rm -rf $(WORK)/seeds/$(1)-$(2) && cp -r corpus/$(1) $(WORK)/seeds/$(1)-$(2); \
	build/$(2)/fuzz_$(1) -max_total_time=$(3) -timeout=10 -rss_limit_mb=2048 -print_final_stats=1 \
	    -artifact_prefix=$(WORK)/out/$(1)/$(2)- $(WORK)/out/$(1) $(WORK)/seeds/$(1)-$(2) >$(WORK)/out/$(1)/$(2).log 2>&1 || true; \
	grep -E "^#[0-9]+ +DONE|stat::number_of_executed_units|SUMMARY" $(WORK)/out/$(1)/$(2).log || true; \
	if ls $(WORK)/out/$(1)/$(2)-crash-* $(WORK)/out/$(1)/$(2)-leak-* $(WORK)/out/$(1)/$(2)-timeout-* \
	      $(WORK)/out/$(1)/$(2)-oom-* >/dev/null 2>&1; then \
	    echo "FUZZ FAIL: $(1) ($(2)) -- $(WORK)/out/$(1)/$(2).log"; exit 1; fi
endef

F ?= avi
A ?= x64
S ?= 60
fuzz-run: build/$(A)/fuzz_$(F)
	@$(call fuzz_one,$(F),$(A),$(S))

# CI: unit tests, then every fuzzer on both arches; any crash / leak / timeout / oom artifact fails.
ci: unit fuzz
	@set -e; for a in $(ARCHES); do for f in $(FUZZERS); do \
	    echo "== fuzz $$f ($$a, $(CI_SECS) s)"; $(call fuzz_one,$$f,$$a,$(CI_SECS)); done; done
	@echo "CI OK"

clean:
	rm -rf build $(WORK)/out $(WORK)/seeds
