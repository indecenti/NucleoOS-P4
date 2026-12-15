# Local patches to third-party trees

`reference/` is git-ignored, so changes made inside the cloned repos there are not versioned by
this project. Each patch below is the full local diff of one of those clones; re-apply it after a
fresh clone or an upstream bump.

## wamr-nucleov2.patch — `reference/wasm-micro-runtime`

Base commit: `5ee03eaf6b7bf93781a9e7717b66dc81d9eefa9f`

```
git -C reference/wasm-micro-runtime checkout 5ee03eaf6b7bf93781a9e7717b66dc81d9eefa9f
git -C reference/wasm-micro-runtime apply ../../tools/patches/wamr-nucleov2.patch
```

What it changes:

- `build-scripts/esp-idf/wamr/CMakeLists.txt` — `WAMR_BUILD_THREAD_MGR` (lets
  `wasm_runtime_terminate()` kill a runaway guest), `WASM_ENABLE_INSTRUCTION_METERING`, and
  `esp_mm` in `REQUIRES` (for `esp_cache_msync`).
- `core/shared/platform/esp-idf/espidf_memmap.c` — ESP32-P4 AOT support: executable memory for
  AOT code comes from PSRAM (with `CONFIG_ESP_SYSTEM_PMP_IDRAM_SPLIT` no heap region has
  `MALLOC_CAP_EXEC`, but PSRAM is instruction-fetchable), cache-line aligned, and
  `os_icache_flush()` writes the D-cache back and invalidates the I-caches after loading.
- `core/iwasm/aot/aot_loader.c` — `load()` sets `module->is_binary_freeable` before loading: the
  data-segment loader reads it to decide whether to copy the segment bytes, but upstream only set it
  after `load()` returned, so with `wasm_binary_freeable` the segments pointed into a buffer the
  caller frees (nv_wasm does, to keep an AOT image in PSRAM once) and `aot_unload()` freed them
  (TLSF assert, 1.1.141).
- `core/shared/platform/esp-idf/espidf_memmap.c` (also) — `os_mmap_set_handoff()`: the embedder
  hands the next large non-executable `os_mmap` (a linear memory) a block it already holds. nv_wasm
  reads an app.aot into a block sized for the app's memory and hands it over after loading, so the
  memory never has to find a fresh contiguous block in fragmented PSRAM (1.1.141). Since 1.2.146 any
  linear memory of 256 KB or more takes it. `os_mmap_set_handoff_keep(true)` (nv_wasm: apps run
  from the UI, whose budget the broker reserved) keeps the whole block, and `os_mremap()` grows in
  place inside it — no second block, no copy; a console run gets it trimmed in place to its start
  size and grows the upstream way. A WASI app such as Biblioteca starts at 1.3 MB of a 12 MB budget;
  before, that start memory had to find room outside the block and failed in a fragmented PSRAM
  ("allocate linear memory failed"). Never `heap_caps_realloc()` to grow: TLSF copies a moved block
  with the heap lock held (interrupts off), and a 12 MB copy trips the interrupt watchdog.
- `core/shared/platform/esp-idf/espidf_memmap.c` (also) — `os_mmap_set_exec_handoff()`: the same
  for the code. nv_wasm places an app.aot's code block and its memory block together at the top end
  of the largest free PSRAM block and hands the code block to the next executable `os_mmap`.
  Left to the loader, the code took the bottom end, small allocations made during a run
  settled next to it, and after a few apps ScummVM's 10.25 MB memory + 6.3 MB code no longer fitted
  in 22 MB free.
- `core/shared/platform/esp-idf/platform_internal.h` — makes `CONFIG_WAMR_ENABLE_LIBC_WASI`
  compile on ESP-IDF: `os_timespec` / `os_poll_file_handle` / `os_nfds_t` were `int`
  placeholders upstream, but libc-wasi uses them as `struct timespec` / `struct pollfd`. The rest
  of the WASI-on-FATFS support (directory fds, the `*at()` calls, `nanosleep`,
  `os_compare_file_handle`) lives in the tracked `components/nv_wasm/nv_wasm_wasi.c`, not here.
- `core/iwasm/libraries/libc-wasi/sandboxed-system-primitives/src/posix.c` — `readlinkat_dup()`
  (run on every path component to detect symlinks) sized its first buffer from `st_size`, i.e. a
  full-file-sized malloc for every open/stat of a regular file: opening a 28 MB WAD failed with
  ENOMEM once the file outgrew the largest free PSRAM block. Only a symlink's size is used now.
- `core/iwasm/common/wasm_runtime_common.c` — `wasm_runtime_call_indirect()` checks the type of
  the table element before calling it: the element index comes from the guest (nv.try_call), and
  the interpreter and AOT paths copy the callee's results into the caller's `argv` and read its
  parameters from it with no type check, so a function returning more cells than `argv` holds wrote
  past it on the host stack. Now the element's parameter cells must equal `argc` and its result
  cells fit in it, or the call raises "indirect call type mismatch".
- `core/iwasm/aot/arch/aot_reloc_riscv.c` — registers `__fixsfdi` / `__fixunssfdi` for rv32f: an
  AOT module converting a float to a 64-bit integer was refused at load and ran interpreted.

After a WAMR bump, also rebuild `wamrc` from the same tree (the AOT file format version must
match the runtime), e.g. in WSL:

```
cmake -S reference/wasm-micro-runtime/wamr-compiler -B /root/wamrc-build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DWAMR_BUILD_WITH_CUSTOM_LLVM=1 \
  -DLLVM_DIR=/usr/lib/llvm-18/lib/cmake/llvm
ninja -C /root/wamrc-build
```

## esp_hosted-2.12.9-sdio-tx-wait.patch — `managed_components/espressif__esp_hosted` (2.12.9)

`managed_components/` is git-ignored and refilled by the component manager: re-apply after a fresh
download or a version bump (it is not upstream yet: espressif/esp-hosted-mcu#271 is open and also
applies to 2.13.x and 3.x).

```
git -C managed_components/espressif__esp_hosted apply --ignore-whitespace ../../tools/patches/esp_hosted-2.12.9-sdio-tx-wait.patch
```

What it changes (`host/drivers/transport/sdio/sdio_drv.c`): when the co-processor has no free RX
buffers, the SDIO write task waited up to ~0.5 s **holding the bus lock** (so the RX task could not
drain the co-processor, which may itself be waiting for the host to read), slept with `usleep()`
(a busy wait below one tick) and then dropped the packet silently. Now the bus lock is released while
sleeping, the sleep is a task delay of 1..10 ms, the wait is bounded at 200 ms, and every drop is
counted per interface (`nv_sdio_tx_drop[]`, `nv_sdio_tx_waits`, `nv_sdio_tx_wait_max_ms`, shown by
`wifi status`) with a warning at most every 5 s. No RPC or protocol change: works with any C6 firmware.
