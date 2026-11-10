"""One GPU job at a time, always inside VRAM: shared by every script that talks to the local
ComfyUI (qwen_assets.py, ace_music.py, IndexHubPlay scripts/pittura.py and whoever imports them).

The user's rules (10 Nov 2026), on the shared 8 GB card:
- never leave the card's memory: at most MAX_PIXEL pixels per Qwen-Image generation (bigger =
  generate smaller and upscale with 4x-UltraSharp); on cards under 12 GB the Q5_K_M model, which
  fits whole (the Q8 is streamed from RAM every step, and switching between the two reloads the GPU);
- never generations in parallel: a job is sent to ComfyUI only while holding a machine-wide lock
  (a file in %LOCALAPPDATA%, released by the OS even if the process dies), and the lock is kept
  until the job is finished. Different scripts and sessions take turns instead of flooding the queue.

    with gpu_lock.lock():
        pid = post("/prompt", ...)   # send
        ...wait for /history/pid...  # and wait, still holding the lock
"""
import os
import time

MAX_PIXEL = 1536 * 1024  # ~1.57 MP: above it an 8 GB card spills out of VRAM and times triple
SMALL_UNET = "qwen-image-2.1-Q5_K_M.gguf"
LOCK_FILE = os.environ.get("GPU_LOCK_FILE") or os.path.join(
    os.environ.get("LOCALAPPDATA") or os.path.expanduser("~"), "comfyui-gpu.lock")


class _Lock:
    """Exclusive inter-process lock on LOCK_FILE (waits without limit, checks every 2 s).
    Re-entrant inside one process: a nested `with lock()` does not wait for itself."""

    _held = 0

    def __enter__(self):
        if _Lock._held:
            _Lock._held += 1
            self.f = None
            return self
        self.f = open(LOCK_FILE, "a+")
        while True:
            try:
                if os.name == "nt":
                    import msvcrt
                    self.f.seek(0)
                    msvcrt.locking(self.f.fileno(), msvcrt.LK_NBLCK, 1)
                else:
                    import fcntl
                    fcntl.flock(self.f, fcntl.LOCK_EX | fcntl.LOCK_NB)
                _Lock._held = 1
                return self
            except OSError:
                time.sleep(2)

    def __exit__(self, *exc):
        _Lock._held -= 1
        if self.f is None:
            return
        if os.name == "nt":
            import msvcrt
            self.f.seek(0)
            msvcrt.locking(self.f.fileno(), msvcrt.LK_UNLCK, 1)
        self.f.close()


def lock():
    """`with gpu_lock.lock():` around send + wait of one ComfyUI job."""
    return _Lock()


def check_size(w, h):
    """Refuse a Qwen-Image size that would leave VRAM."""
    if w * h > MAX_PIXEL:
        raise ValueError(f"{w}x{h} leaves VRAM (max {MAX_PIXEL} pixels): generate smaller and upscale")


def unet(host_get, default):
    """Q5_K_M on cards under 12 GB (if installed), else `default`; QWEN_UNET forces a file.
    `host_get(path)` returns the decoded JSON of a ComfyUI GET."""
    if os.environ.get("QWEN_UNET"):
        return os.environ["QWEN_UNET"]
    try:
        names = host_get("/object_info/UnetLoaderGGUF")["UnetLoaderGGUF"]["input"]["required"]["unet_name"][0]
        vram = host_get("/system_stats")["devices"][0]["vram_total"]
        if vram < 12 * 1024 ** 3 and SMALL_UNET in names:
            return SMALL_UNET
    except Exception:
        pass
    return default
