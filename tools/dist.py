#!/usr/bin/env python3
"""Publish to the NucleoOS-P4 distribution repo (GitHub Pages): the app store and the firmware.

    python tools/dist.py store [-m "message"] [--apps-dir DIR ...]
    python tools/dist.py firmware [--version 1.1.106] [--bin build/nucleos-anima.bin] [--notes "..."] [--gate]
    python tools/dist.py rollout 50 | promote --rollout 10 --gate | gate on|off   [--channel beta] [--rev3]
    python tools/dist.py main-release [--bin build/nucleos-anima.bin] [--notes "..."] [--replace]
    python tools/dist.py status

The repo is indecenti/nucleoos-p4-store, checked out at D:\\nucleoos-p4-store (--dist or
NUCLEO_DIST to change it; cloned on first use). Pages serves it at
https://indecenti.github.io/nucleoos-p4-store: the device's default store and OTA URLs from 1.1.106.

store      server/appstore/export_static.py into the checkout (per-language catalogs + app files,
           default sources: the repo's apps/ then D:\\w4store), then commit and push.
firmware   the image goes into a GitHub Release (v<version>, asset nucleos-anima.bin) and the channel
           manifest points at the copy the Pages workflow puts in ota/, checked against the sha256
           written here. The version is read from the image itself. The channel follows the flash
           layout the image was built for (build/flash_args): layout v2 (recovery + system, docs/OTA.md)
           -> ota/v2/manifest.json + ota/v2/<version>.json; layout v1 -> ota/manifest.json (frozen).
           Then (unless --no-main-release) the same image as a release of indecenti/NucleoOS-P4:
           factory image for 0x0, separate parts, the SD web pack, SHA256SUMS, install notes;
           tagged on the commit the image was built from, which must already be on origin/main.
           Also writes the web flasher's parts into flash/ (see flash_parts).
           A rollout above 0 needs --gate (server/ota_gate): boards with an exFAT card and an old recovery would
           otherwise download, restart and never install, for ever (docs/OTA.md, "Boards that cannot install").
gate       puts what a channel serves now behind that gate, or straight on Pages again.
main-release  only that second release, e.g. after pushing the "chore: release" commit.
status     what Pages serves right now.

Pages deploys about a minute after a push; store and firmware wait until the live site shows the
change (--no-wait to skip). Several sessions publish from this PC: every command pulls first and
refuses a checkout with uncommitted changes.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ota_sign  # noqa: E402  the manifest signature the firmware requires (release key on this PC)
import store_sign  # noqa: E402  store key: content pack signatures are checked before publishing

REPO = "indecenti/nucleoos-p4-store"
MAIN_REPO = "indecenti/NucleoOS-P4"
PAGES = "https://indecenti.github.io/nucleoos-p4-store"
GATE = "https://nucleoos.indexhub.it/ota"      # update gate: server/ota_gate
ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
BIN_NAME = "nucleos-anima.bin"
APP_DESC_MAGIC = 0xABCD5432   # esp_app_desc_t, right after the image + first segment headers


def run(cmd, cwd=None, check=True, capture=False):
    r = subprocess.run(cmd, cwd=cwd, text=True, encoding="utf-8", capture_output=capture)
    if check and r.returncode:
        if capture:
            sys.stderr.write((r.stdout or "") + (r.stderr or ""))
        sys.exit(f"error: '{' '.join(cmd)}' failed (exit {r.returncode})")
    return r


def checkout(dist):
    """Clone on first use, refuse local edits, then catch up with what others pushed."""
    if not os.path.isdir(os.path.join(dist, ".git")):
        run(["gh", "repo", "clone", REPO, dist])
    if run(["git", "status", "--porcelain"], cwd=dist, capture=True).stdout.strip():
        sys.exit(f"error: {dist} has uncommitted changes (another publish half-done?) - look first")
    if run(["git", "ls-remote", "--heads", "origin", "main"], cwd=dist, capture=True).stdout.strip():
        run(["git", "pull", "--rebase", "--quiet", "origin", "main"], cwd=dist)


def commit_push(dist, message):
    """Commit everything in the checkout and push. Returns False when there was nothing to commit."""
    run(["git", "add", "-A"], cwd=dist)
    if run(["git", "diff", "--cached", "--quiet"], cwd=dist, check=False).returncode == 0:
        return False
    run(["git", "commit", "--quiet", "-m", message], cwd=dist)
    for _ in range(3):   # another session may have pushed in between
        if run(["git", "push", "--quiet", "origin", "HEAD:main"], cwd=dist, check=False).returncode == 0:
            return True
        run(["git", "pull", "--rebase", "--quiet", "origin", "main"], cwd=dist)
    sys.exit("error: push rejected three times")


def fetch(url, method="GET"):
    """(status, body) of a URL, bypassing the Pages CDN cache (it keys on the query string)."""
    sep = "&" if "?" in url else "?"
    req = urllib.request.Request(f"{url}{sep}nocache={time.time_ns()}", method=method)
    try:
        with urllib.request.urlopen(req, timeout=20) as r:
            return r.status, (r.read() if method == "GET" else b""), dict(r.headers)
    except urllib.error.HTTPError as e:
        return e.code, b"", {}
    except OSError:
        return 0, b"", {}


def wait_live(what, check, timeout_s=420):
    """Poll until check() is true — Pages takes a minute or so after a push."""
    t0 = time.time()
    while time.time() - t0 < timeout_s:
        if check():
            print(f"live: {what} ({int(time.time() - t0)} s)")
            return True
        time.sleep(10)
    print(f"WARN: {what} not live after {timeout_s} s - check the Actions tab of {REPO}")
    return False


def image_version(path):
    with open(path, "rb") as f:
        head = f.read(0x60)
    if len(head) < 0x60 or head[0] != 0xE9 or int.from_bytes(head[0x20:0x24], "little") != APP_DESC_MAGIC:
        sys.exit(f"error: {path} is not an ESP-IDF app image")
    return head[0x30:0x50].split(b"\0")[0].decode("ascii")


def layout_v2(build):
    """True when build/flash_args writes the recovery app: flash layout v2 (partitions.csv)."""
    try:
        with open(os.path.join(build, "flash_args"), encoding="utf-8") as f:
            return "nucleo-recovery.bin" in f.read()
    except OSError:
        return False


def sync_pages_workflow(dist):
    """The Pages workflow is versioned with the firmware (tools/dist_pages.yml): it must know the channels."""
    dst = os.path.join(dist, ".github", "workflows", "pages.yml")
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.copyfile(os.path.join(ROOT, "tools", "dist_pages.yml"), dst)


def flash_parts(build, dist, rev3=False):
    """Copy what the web flasher writes besides the app (bootloader, partition table, otadata) into
    flash/ (flash/rev3/ for a chip revision 3.x build: its bootloader and recovery differ), with their
    offsets in parts.json; the Pages workflow adds the app and writes the ESP Web Tools manifest.
    Taken from build/flash_args, so a new partition table follows along."""
    args = os.path.join(build, "flash_args")
    if not os.path.isfile(args):
        print(f"flash: no {args}, web flasher parts left as they are")
        return
    parts, app = [], None
    out = os.path.join(dist, "flash", "rev3") if rev3 else os.path.join(dist, "flash")
    os.makedirs(out, exist_ok=True)
    shutil.copyfile(os.path.join(ROOT, "server", "appstore", "flash", "index.html"),
                    os.path.join(dist, "flash", "index.html"))
    with open(args, encoding="utf-8") as f:
        for line in f:
            off, _, rel = line.strip().partition(" ")
            if not off.startswith("0x"):
                continue
            if os.path.basename(rel) == BIN_NAME:
                app = int(off, 16)
                continue
            name = os.path.basename(rel)
            shutil.copyfile(os.path.join(build, rel), os.path.join(out, name))
            parts.append({"path": name, "offset": int(off, 16)})
    with open(os.path.join(out, "parts.json"), "w", encoding="utf-8", newline="\n") as f:
        f.write(json.dumps({"app_offset": app, "parts": sorted(parts, key=lambda p: p["offset"])}) + "\n")


def chip_revs(path):
    """(min, max) ESP32-P4 chip revision the image accepts, as "v1.99" strings."""
    with open(path, "rb") as f:
        h = f.read(0x13)
    lo, hi = int.from_bytes(h[15:17], "little"), int.from_bytes(h[17:19], "little")
    return f"v{lo // 100}.{lo % 100}", f"v{hi // 100}.{hi % 100}"


def is_rev3(path):
    """The image is an ESP32-P4 chip revision 3.x build (sdkconfig.defaults.rev3): its own update
    channel (ota/v2-rev3), release asset (nucleos-anima-rev3.bin) and web flasher (flash/rev3)."""
    with open(path, "rb") as f:
        h = f.read(0x13)
    return int.from_bytes(h[15:17], "little") >= 300


def flavor_bin(rev3):
    """The release asset an image of this flavor is published as."""
    return "nucleos-anima-rev3.bin" if rev3 else BIN_NAME


def release_assets(repo, tag):
    """Asset names of release `tag`, or None when the release does not exist."""
    r = run(["gh", "release", "view", tag, "--repo", repo, "--json", "assets"], check=False, capture=True)
    if r.returncode:
        return None
    return {x["name"] for x in json.loads(r.stdout or "{}").get("assets", [])}


def idf_python():
    """A Python that can run esptool (merge_bin): this one, $IDF_PYTHON_ENV_PATH, or the D:\\esp env."""
    cands = [sys.executable]
    if os.environ.get("IDF_PYTHON_ENV_PATH"):
        cands.append(os.path.join(os.environ["IDF_PYTHON_ENV_PATH"], "Scripts", "python.exe"))
        cands.append(os.path.join(os.environ["IDF_PYTHON_ENV_PATH"], "bin", "python"))
    envs = os.path.join(os.environ.get("IDF_TOOLS_PATH", r"D:\esp\tools"), "python_env")
    if os.path.isdir(envs):
        cands += [os.path.join(envs, d, "Scripts", "python.exe") for d in sorted(os.listdir(envs), reverse=True)]
    for py in cands:
        if os.path.isfile(py) and run([py, "-m", "esptool", "version"], check=False, capture=True).returncode == 0:
            return py
    return None


MAIN_NOTES = """Custom firmware / OS for the **Guition JC1060P470C** (JC1060P470C_I_W): ESP32-P4 + ESP32-C6, 7" 1024×600 MIPI-DSI touchscreen.

## Install

**Easiest: [flash from the browser]({pages}/flash/)** (Chrome or Edge, USB-C cable, nothing to install).

Or with esptool, the single factory image at offset 0 (wipes the board's settings):

```
pip install esptool
esptool.py --chip esp32p4 -b 921600 write_flash 0x0 {factory}
```

Needs an ESP32-P4 chip revision between {rmin} and {rmax}. After the first install the board updates itself over Wi-Fi from GitHub Pages: the update is prepared on the microSD card (FAT32, about 20 MB free) and installed by the built-in recovery, which restores the previous version if the new one does not start.

| File | What |
|---|---|
| `{factory}` | bootloader + partition table + app, write at `0x0` |
{parts_rows}
| `nucleoos-p4-sdcard.zip` | web companion files: unzip to the root of the microSD |
| `nucleos-anima.bin` + `nucleos-anima.json` | offline update: copy both to the root of the microSD, then Settings → Install from SD (the signed `.json` is required). Also repairs a board that no longer starts: recovery installs them on its own |

## What's new in {ver}
{notes}

Every OTA build: [nucleoos-p4-store releases](https://github.com/{store}/releases).

Free for noncommercial use (PolyForm Noncommercial 1.0.0). Commercial licensing: see COMMERCIAL.md.
"""


def main_release(path, ver, notes, replace=False):
    """The same image as a GitHub Release of the source repo, for people who flash by hand: a factory
    image (merge_bin at 0x0), the separate parts, the web-companion SD pack and SHA256SUMS. Tagged on
    the commit checked out where the image was built, which has to be on origin already."""
    build = os.path.dirname(path)
    proj = os.path.dirname(build)
    if not os.path.isdir(os.path.join(proj, ".git")) and not os.path.isfile(os.path.join(proj, ".git")):
        print(f"main release: {proj} is not a git checkout, skipped")
        return
    git = lambda *c, **k: run(["git", *c], cwd=proj, capture=True, **k)
    commit = git("rev-parse", "HEAD").stdout.strip()
    git("fetch", "--quiet", "origin", "main")
    later = f"python tools/dist.py main-release --bin {path}"
    if git("merge-base", "--is-ancestor", commit, "origin/main", check=False).returncode:
        print(f"main release: {commit[:7]} is not on origin/main yet, skipped - push, then: {later}")
        return
    dirty = {l[3:].strip() for l in git("status", "--porcelain", "--untracked-files=no").stdout.splitlines()}
    if dirty - {"CMakeLists.txt"}:   # the version bump release.ps1 makes is fine, other edits aren't
        print(f"main release: uncommitted changes in {proj} ({', '.join(sorted(dirty)[:4])}), so the "
              f"image isn't {commit[:7]}; skipped - commit and push, then: {later}")
        return
    tag = f"v{ver}"
    exists = run(["gh", "release", "view", tag, "--repo", MAIN_REPO], check=False, capture=True).returncode == 0
    if exists and not replace:
        print(f"main release: {tag} already exists, left as it is (--replace to refresh its files)")
        return

    tmp = tempfile.mkdtemp()
    try:
        assets, rows = [], []
        shutil.copyfile(path, os.path.join(tmp, BIN_NAME))
        merge = []
        with open(os.path.join(build, "flash_args"), encoding="utf-8") as f:
            lines = f.read().split("\n")
        flash_opts = lines[0].split()           # --flash_mode dio --flash_freq 80m --flash_size 16MB
        for line in lines[1:]:
            off, _, rel = line.strip().partition(" ")
            if not off.startswith("0x"):
                continue
            name = os.path.basename(rel)
            if name != BIN_NAME:
                shutil.copyfile(os.path.join(build, rel), os.path.join(tmp, name))
            merge += [off, os.path.join(tmp, name)]
            rows.append(f"| `{name}` | write at `{off}` |")
            assets.append(name)
        factory = f"nucleoos-p4-{ver}-jc1060p470c-factory.bin"
        py = idf_python()
        if py:
            run([py, "-m", "esptool", "--chip", "esp32p4", "merge_bin", "-o", os.path.join(tmp, factory),
                 *flash_opts, *merge], capture=True)
            assets.insert(0, factory)
        else:
            print("main release: no Python with esptool found, factory image left out")
        # the signed manifest "Install from SD" requires beside the image (nv_ota sd_manifest)
        with open(path, "rb") as b:
            data = b.read()
        sd_manifest = {"version": ver, "url": BIN_NAME, "notes": notes[:1000]}
        sd_manifest.update(ota_sign.sign_fields(ver, data))
        if ota_sign.verify(sd_manifest, data):
            sys.exit("error: the SD manifest does not verify against ota_signing_pub.pem")
        sd_json = BIN_NAME[:-4] + ".json"
        with open(os.path.join(tmp, sd_json), "w", encoding="utf-8", newline="\n") as f:
            f.write(json.dumps(sd_manifest, ensure_ascii=False, separators=(",", ":")) + "\n")
        assets.append(sd_json)
        sdzip = "nucleoos-p4-sdcard.zip"
        git("archive", "--format=zip", "-o", os.path.join(tmp, sdzip), f"{commit}:sd", "web")
        assets.append(sdzip)
        with open(os.path.join(tmp, "SHA256SUMS.txt"), "w", encoding="utf-8", newline="\n") as f:
            for n in assets:
                with open(os.path.join(tmp, n), "rb") as b:
                    f.write(f"{hashlib.sha256(b.read()).hexdigest()}  {n}\n")
        assets.append("SHA256SUMS.txt")

        rmin, rmax = chip_revs(path)
        body = MAIN_NOTES.format(pages=PAGES, factory=factory, rmin=rmin, rmax=rmax, ver=ver,
                                 parts_rows="\n".join(rows), notes=notes, store=REPO)
        with open(os.path.join(tmp, "notes.md"), "w", encoding="utf-8") as f:
            f.write(body)
        files = [os.path.join(tmp, n) for n in assets]
        if exists:
            run(["gh", "release", "upload", tag, *files, "--clobber", "--repo", MAIN_REPO])
            run(["gh", "release", "edit", tag, "--notes-file", os.path.join(tmp, "notes.md"), "--repo", MAIN_REPO])
        else:
            run(["gh", "release", "create", tag, *files, "--repo", MAIN_REPO, "--target", commit, "--latest",
                 "--title", f"NucleoOS P4 {ver} — firmware for Guition JC1060P470C (ESP32-P4 7\")",
                 "--notes-file", os.path.join(tmp, "notes.md")])
        print(f"main release: https://github.com/{MAIN_REPO}/releases/tag/{tag} ({len(assets)} files)")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


REV3_NOTES = """
## Boards with an ESP32-P4 chip revision 3.x

The late-2026 Guition boards (rev v3.x silicon, new panel batch) need their own build: the files marked
`rev3`. The images above do not start on them, and these do not start on rev v0.x/v1.x.

| File | What |
|---|---|
| `{factory}` | rev 3.x: bootloader + partition table + app, write at `0x0` |
| `nucleoos-p4-rev3-parts.zip` | rev 3.x: the separate parts and their offsets (`flash_args`) |
| `nucleos-anima-rev3.bin` + `nucleos-anima-rev3.json` | rev 3.x offline update from the microSD (Settings → Install from SD) |

Or [flash from the browser]({pages}/flash/) and pick the rev 3.x button. Once installed, a rev 3.x board updates
from its own channel and refuses images built for the other revision.
"""


def main_release_rev3(path, ver, notes, replace=False):
    """Add a chip revision 3.x build to the GitHub Release v<ver> of the source repo, next to the rev
    0.x/1.x files: factory image, parts zip, the SD update pair, and a section in the notes. The
    release itself is made by the rev 0.x/1.x publish (main_release), which comes first."""
    build = os.path.dirname(path)
    tag = f"v{ver}"
    have = release_assets(MAIN_REPO, tag)
    later = f"python tools/dist.py main-release --bin {path}"
    if have is None:
        print(f"main release: {tag} does not exist yet - publish the rev 0.x/1.x build first, then: {later}")
        return
    factory = f"nucleoos-p4-{ver}-jc1060p470c-rev3-factory.bin"
    if factory in have and not replace:
        print(f"main release: {tag} already has the rev 3.x files (--replace to refresh them)")
        return
    tmp = tempfile.mkdtemp()
    try:
        assets, merge, parts = [], [], os.path.join(tmp, "parts")
        os.makedirs(parts)
        with open(os.path.join(build, "flash_args"), encoding="utf-8") as f:
            lines = f.read().split("\n")
        flash_opts = lines[0].split()
        shutil.copyfile(os.path.join(build, "flash_args"), os.path.join(parts, "flash_args"))
        for line in lines[1:]:
            off, _, rel = line.strip().partition(" ")
            if not off.startswith("0x"):
                continue
            os.makedirs(os.path.join(parts, os.path.dirname(rel)), exist_ok=True)
            shutil.copyfile(os.path.join(build, rel), os.path.join(parts, rel))
            merge += [off, os.path.join(parts, rel)]
        py = idf_python()
        if not py:
            sys.exit("error: no Python with esptool found for the rev 3.x factory image")
        run([py, "-m", "esptool", "--chip", "esp32p4", "merge_bin", "-o", os.path.join(tmp, factory),
             *flash_opts, *merge], capture=True)
        assets.append(factory)
        shutil.make_archive(os.path.join(tmp, "nucleoos-p4-rev3-parts"), "zip", parts)
        assets.append("nucleoos-p4-rev3-parts.zip")
        sd_bin = flavor_bin(True)
        shutil.copyfile(path, os.path.join(tmp, sd_bin))
        with open(path, "rb") as b:
            data = b.read()
        sd_manifest = {"version": ver, "url": sd_bin, "notes": notes[:1000]}
        sd_manifest.update(ota_sign.sign_fields(ver, data))
        if ota_sign.verify(sd_manifest, data):
            sys.exit("error: the SD manifest does not verify against ota_signing_pub.pem")
        sd_json = sd_bin[:-4] + ".json"
        with open(os.path.join(tmp, sd_json), "w", encoding="utf-8", newline="\n") as f:
            f.write(json.dumps(sd_manifest, ensure_ascii=False, separators=(",", ":")) + "\n")
        assets += [sd_bin, sd_json]
        with open(os.path.join(tmp, "SHA256SUMS-rev3.txt"), "w", encoding="utf-8", newline="\n") as f:
            for n in assets:
                with open(os.path.join(tmp, n), "rb") as b:
                    f.write(f"{hashlib.sha256(b.read()).hexdigest()}  {n}\n")
        assets.append("SHA256SUMS-rev3.txt")
        run(["gh", "release", "upload", tag, *[os.path.join(tmp, n) for n in assets], "--clobber", "--repo", MAIN_REPO])
        body = run(["gh", "release", "view", tag, "--repo", MAIN_REPO, "--json", "body"], capture=True).stdout
        body = json.loads(body).get("body", "")
        if "chip revision 3.x" not in body:
            with open(os.path.join(tmp, "notes.md"), "w", encoding="utf-8") as f:
                f.write(body.rstrip() + "\n" + REV3_NOTES.format(factory=factory, pages=PAGES))
            run(["gh", "release", "edit", tag, "--notes-file", os.path.join(tmp, "notes.md"), "--repo", MAIN_REPO])
        print(f"main release: rev 3.x files added to https://github.com/{MAIN_REPO}/releases/tag/{tag}")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def cmd_main_release(a):
    path = os.path.abspath(a.bin or os.path.join(ROOT, "build", BIN_NAME))
    ver = image_version(path)
    if a.version and a.version != ver:
        sys.exit(f"error: {path} is version {ver}, not {a.version}")
    (main_release_rev3 if is_rev3(path) else main_release)(path, ver, a.notes or f"release {ver}", replace=a.replace)


# ---- commands --------------------------------------------------------------------------------

def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def restore_aot(dist, apps_dirs):
    """app.aot is gitignored, so a clean checkout has none and the export would drop every
    published one (and re-sign the packages without it). Take each missing app.aot back from the
    published store when that app's app.wasm is byte-identical there."""
    restored = 0
    for base in apps_dirs:
        if not os.path.isdir(base):
            continue
        for app_id in sorted(os.listdir(base)):
            src = os.path.join(base, app_id)
            wasm, aot = os.path.join(src, "app.wasm"), os.path.join(src, "app.aot")
            pub = os.path.join(dist, "apps", app_id)
            pub_wasm, pub_aot = os.path.join(pub, "app.wasm"), os.path.join(pub, "app.aot")
            if (os.path.isfile(wasm) and not os.path.isfile(aot) and os.path.isfile(pub_aot)
                    and os.path.isfile(pub_wasm) and sha256_file(wasm) == sha256_file(pub_wasm)):
                shutil.copyfile(pub_aot, aot)
                restored += 1
    if restored:
        print(f"store: {restored} app.aot taken back from the published store (app.wasm unchanged)")


def cmd_store(a):
    checkout(a.dist)
    restore_aot(a.dist, [os.path.join(ROOT, "apps")] + list(a.apps_dir or []))
    cmd =[sys.executable, os.path.join(ROOT, "server", "appstore", "export_static.py"), "--out", a.dist]
    for d in a.apps_dir or []:
        cmd += ["--apps-dir", d]
    run(cmd)
    if not commit_push(a.dist, a.message or "store: update the catalog and apps"):
        print("store: nothing changed, nothing published")
        return
    head = run(["git", "rev-parse", "--short", "HEAD"], cwd=a.dist, capture=True).stdout.strip()
    print(f"store: pushed {head}")
    if not a.no_wait:
        with open(os.path.join(a.dist, "store-en.json"), "rb") as f:
            want = f.read()
        wait_live("store-en.json", lambda: fetch(f"{PAGES}/store-en.json")[1] == want)
    print(f"STORE {PAGES}")


def channel_dir(v2, channel, rev3=False):
    """Where a channel's manifests live in the distribution repo. Chip revision 3.x builds have their
    own tree (ota/v2-rev3): an image for the other silicon family never boots."""
    if not v2:
        if channel != "stable" or rev3:
            sys.exit("error: layout v1 has only the frozen stable channel, for rev 0.x/1.x boards")
        return "ota"
    base = "ota/v2-rev3" if rev3 else "ota/v2"
    return base if channel == "stable" else base + "/beta"


def check_rollout(pct):
    if not 0 <= pct <= 100:
        sys.exit("error: --rollout is a percentage, 0..100")
    return pct


# ---- the update gate (server/ota_gate, docs/OTA.md "Boards that cannot install") ----
# Systems 1.2.1-1.2.202 read exFAT cards, their recovery does not: served straight from Pages, a hands-free update
# makes those boards download and restart for ever. The gate hands out each image once per address.
def image_name(m):
    return m["url"].rsplit("/", 1)[-1]


def direct_url(m):
    return f"{PAGES}/ota/{image_name(m)}"


def is_gated(m):
    return m["url"].startswith(GATE + "/i/")


def set_gate(m, on):
    """Point a manifest at the gate or straight at Pages. `url` is not signed: the signature stays good."""
    m["url"] = f"{GATE}/i/{image_name(m)}" if on else direct_url(m)
    return m


def gate_alive():
    st, body, _ = fetch(f"{GATE}/gate")
    return st == 200 and (body or b"").startswith(b"nv-ota-gate ")


def check_gate(gated, rollout, ungated=False, halting=False):
    """Refuse what would make boards loop, and a gate that does not answer (nobody could update). A halt always goes."""
    if gated and not halting and not gate_alive():
        sys.exit(f"error: the update gate does not answer at {GATE}/gate: no board could download (server/ota_gate)")
    if not gated and rollout > 0 and not ungated:
        sys.exit("error: hands-free updates without the gate make boards with an exFAT card and a recovery older than "
                 "2.0.3 restart for ever (docs/OTA.md). Use --gate, or --rollout 0, or --ungated if you accept that")


def content_requirements():
    """[(pack id, min version)] the firmware in this tree requires (kRequired, nv_content.cpp)."""
    src = os.path.join(ROOT, "components", "nv_content", "nv_content.cpp")
    if not os.path.isfile(src):
        return []
    text = open(src, encoding="utf-8").read()
    m = re.search(r"kRequired\[\]\s*=\s*\{(.*?)\};", text, re.S)
    return re.findall(r'\{"([A-Za-z0-9_-]+)",\s*"([0-9.]+)"\}', m.group(1)) if m else []


def check_content_requirements():
    """G6 (docs/CONTENT_PACKS_PLAN.md): never publish a firmware that requires a content pack version
    the store doesn't offer - devices would retry forever. A pack the store has never published is only
    a note: no device has it installed, so nothing is required of it yet."""
    def vt(v):
        return tuple(int(x) for x in v.split(".") if x.isdigit())
    for pid, need in content_requirements():
        st, body, _ = fetch(f"{PAGES}/content/{pid}/pack.sig")
        if st == 404:
            print(f"  note: content pack {pid} is not published yet (this firmware wants >= {need} once it is)")
            continue
        if st != 200:
            sys.exit(f"error: cannot read {PAGES}/content/{pid}/pack.sig (HTTP {st}): publish the content first")
        lines = body.decode("ascii", "replace").split("\n")
        have = lines[2] if len(lines) > 2 else ""
        if lines[0] != "nucleoos-data-v2" or vt(have) < vt(need):
            sys.exit(f"error: this firmware requires {pid} >= {need} but the store offers {have or '?'}: "
                     f"publish the content pack first (tools/content/build.py, then dist.py)")
        print(f"  content {pid} {have} >= {need}: ok")


def cmd_content(a):
    """System content packs (docs/CONTENT_PACKS_PLAN.md F4): the files go to the GitHub release <tag>
    (only those not already published elsewhere, see build.py --reuse), then ONLY content/ of the store
    checkout is replaced and pushed - an app-store export would drag other sessions' unpublished apps."""
    out = os.path.abspath(a.out)
    meta = json.load(open(os.path.join(out, "packs.json"), encoding="utf-8"))
    tag = meta["tag"]
    src = os.path.join(out, "store", "content")
    for p in meta["packs"]:
        sig = os.path.join(src, p["id"], "pack.sig")
        if not os.path.isfile(sig):
            sys.exit(f"error: {sig} missing: build with --sign")
        if store_sign.verify_bytes(open(sig, "rb").read()):
            sys.exit(f"error: {sig} does not verify against the store key")
    if not os.path.isfile(os.path.join(src, "index-v1.json")):
        sys.exit("error: index-v1.json missing: rebuild every pack (the index lists them all)")
    assets = sorted({f["asset"] for p in meta["packs"] for f in p["files"] if f.get("asset")})
    files = [os.path.join(out, "assets", x) for x in assets]
    for f in files:
        if not os.path.isfile(f):
            sys.exit(f"error: asset {f} missing")
    checkout(a.dist)
    exists = not files or run(["gh", "release", "view", tag, "--repo", REPO], check=False, capture=True).returncode == 0
    if not exists:                       # every file already published elsewhere (--reuse): no release
        run(["gh", "release", "create", tag, "--repo", REPO, "--latest=false", "--title", f"NucleoOS system content {meta['version']}",
             "--notes", "System content packs (web companion, ANIMA offline data, dictionaries) - installed by the "
                        "device itself (Settings > System content). Licenses inside each pack."])
    for i in range(0, len(files), 8):
        run(["gh", "release", "upload", tag, *files[i:i + 8], "--clobber", "--repo", REPO])
    # each asset answers before the signed list points at it
    for x in assets[:3]:
        st, _, _ = fetch(f"https://github.com/{REPO}/releases/download/{tag}/{x}", method="HEAD")
        if st not in (200, 302):
            sys.exit(f"error: release asset {x} not reachable (HTTP {st})")
    dst = os.path.join(a.dist, "content")
    os.makedirs(dst, exist_ok=True)
    for p in meta["packs"]:
        d = os.path.join(dst, p["id"])
        os.makedirs(d, exist_ok=True)
        shutil.copyfile(os.path.join(src, p["id"], "pack.sig"), os.path.join(d, "pack.sig"))
    shutil.copyfile(os.path.join(src, "index-v1.json"), os.path.join(dst, "index-v1.json"))
    run(["git", "add", "content"], cwd=a.dist)
    if run(["git", "diff", "--cached", "--quiet"], cwd=a.dist, check=False).returncode == 0:
        print("content: nothing changed")
        return
    run(["git", "commit", "--quiet", "-m", f"content {meta['version']}: " + ", ".join(p["id"] for p in meta["packs"])], cwd=a.dist)
    for _ in range(3):
        if run(["git", "push", "--quiet", "origin", "HEAD:main"], cwd=a.dist, check=False).returncode == 0:
            break
        run(["git", "pull", "--rebase", "--quiet", "origin", "main"], cwd=a.dist)
    else:
        sys.exit("error: push rejected three times")
    if not a.no_wait:
        want = open(os.path.join(src, "index-v1.json"), "rb").read()
        wait_live("content/index-v1.json", lambda: fetch(f"{PAGES}/content/index-v1.json")[1] == want)
    print(f"PUBLISHED content {meta['version']} ({len(meta['packs'])} packs, {len(assets)} new files on {tag})")


def cmd_firmware(a):
    path = os.path.abspath(a.bin or os.path.join(ROOT, "build", BIN_NAME))
    check_rollout(a.rollout)
    check_content_requirements()
    ver = image_version(path)
    if a.version and a.version != ver:
        sys.exit(f"error: {path} is version {ver}, not {a.version}")
    with open(path, "rb") as f:
        data = f.read()
    # Sign first: without the release key nothing is published (devices would refuse it anyway).
    signed = ota_sign.sign_fields(ver, data)
    notes = (a.notes or f"release {ver}")[:1000]   # the device reads the manifest into 4 KB
    tag = f"v{ver}"
    build = os.path.dirname(path)
    v2 = layout_v2(build)
    rev3 = is_rev3(path)
    channel = channel_dir(v2, a.channel, rev3)
    stable = a.channel == "stable"
    if v2:
        check_gate(a.gate, a.rollout, a.ungated)
    checkout(a.dist)

    # the image: a release asset named nucleos-anima.bin (nucleos-anima-rev3.bin for a chip rev 3.x
    # build), whatever the local file is called; both flavors of a version share the release v<ver>
    asset_name = flavor_bin(rev3)
    have = release_assets(REPO, tag)
    exists = have is not None
    if exists and asset_name in have and not a.replace:
        sys.exit(f"error: release {tag} already has {asset_name} (--replace swaps it)")
    tmp = tempfile.mkdtemp()
    try:
        asset = os.path.join(tmp, asset_name)
        shutil.copyfile(path, asset)
        if exists:
            run(["gh", "release", "upload", tag, asset, "--clobber", "--repo", REPO])
        else:
            run(["gh", "release", "create", tag, asset, "--repo", REPO,
                 "--title", f"NucleoOS-P4 {ver}", "--notes", notes])
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    # the manifest the device polls (BOM-free: a BOM breaks the device's JSON parser)
    suffix = "-rev3" if rev3 else ""
    manifest = {"version": ver, "url": f"{PAGES}/ota/nucleos-anima-{ver}{suffix}.bin", "notes": notes}
    manifest.update(signed)   # size, sha256, sig
    # Staged rollout (not signed: it only decides WHEN a signed release installs itself, docs/OTA.md).
    manifest["rollout"] = a.rollout
    if v2 and a.gate:
        set_gate(manifest, True)
    if ota_sign.verify(manifest, data):
        sys.exit("error: the signed manifest does not verify against ota_signing_pub.pem")
    os.makedirs(os.path.join(a.dist, channel), exist_ok=True)
    text = json.dumps(manifest, ensure_ascii=False, separators=(",", ":")) + "\n"
    with open(os.path.join(a.dist, channel, "manifest.json"), "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    if v2:   # <ver>.json: rollback copy (nv_ota), always straight from Pages: only a person asks for it
        write_manifest(os.path.join(a.dist, channel, f"{ver}.json"), set_gate(dict(manifest), False))
    sync_pages_workflow(a.dist)
    if v2 and stable:
        flash_parts(build, a.dist, rev3)   # the web flasher installs the newest stable layout-v2 build
    commit_push(a.dist, f"firmware {ver} ({'layout v2' if v2 else 'layout v1'}{', chip rev 3.x' if rev3 else ''}, "
                        f"{a.channel}, rollout {a.rollout}%)")

    live = "skipped"
    if not a.no_wait:
        def ready():
            st, body, _ = fetch(f"{PAGES}/{channel}/manifest.json")
            if st != 200 or json.loads(body or b"{}").get("version") != ver:
                return False
            st, _, hdr = fetch(direct_url(manifest), method="HEAD")
            return st == 200 and int(hdr.get("Content-Length", -1)) == len(data)
        live = "live" if wait_live(f"firmware {ver}", ready) else "NOT LIVE"
    print(f"PUBLISHED {ver}{suffix} | {a.channel} rollout {a.rollout}% | bin={len(data)} | "
          f"manifest={PAGES}/{channel}/manifest.json | pages={live}")
    if stable and not a.no_main_release:
        (main_release_rev3 if rev3 else main_release)(path, ver, notes, replace=a.replace)


def load_channel_manifest(dist, channel, rev3=False):
    p = os.path.join(dist, channel_dir(True, channel, rev3), "manifest.json")
    if not os.path.isfile(p):
        sys.exit(f"error: no {channel} manifest at {p}")
    with open(p, encoding="utf-8") as f:
        return p, json.load(f)


def write_manifest(path, m):
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(json.dumps(m, ensure_ascii=False, separators=(",", ":")) + "\n")


def cmd_rollout(a):
    """Widen, narrow or halt (0) the staged rollout of the release a channel serves now."""
    check_rollout(a.percent)
    checkout(a.dist)
    p, m = load_channel_manifest(a.dist, a.channel, a.rev3)
    if ota_sign.verify(m):
        sys.exit("error: the current manifest does not verify; refusing to touch it")
    check_gate(is_gated(m), a.percent, a.ungated, halting=a.percent == 0)
    old = m.get("rollout", 100)
    m["rollout"] = a.percent
    write_manifest(p, m)
    what = "HALTED" if a.percent == 0 else f"{old}% -> {a.percent}%"
    tag = " rev3" if a.rev3 else ""
    commit_push(a.dist, f"firmware {m['version']}{tag} {a.channel} rollout {what}")
    print(f"ROLLOUT {m['version']}{tag} ({a.channel}): {what}")


def cmd_gate(a):
    """Put the release a channel serves now behind the update gate, or take it out. Image and signature unchanged."""
    checkout(a.dist)
    p, m = load_channel_manifest(a.dist, a.channel, a.rev3)
    if ota_sign.verify(m):
        sys.exit("error: the current manifest does not verify; refusing to touch it")
    on = a.state == "on"
    check_gate(on, m.get("rollout", 100), a.ungated)
    write_manifest(p, set_gate(m, on))
    tag = " rev3" if a.rev3 else ""
    commit_push(a.dist, f"firmware {m['version']}{tag} {a.channel} update gate {a.state}")
    print(f"GATE {a.state} for {m['version']}{tag} ({a.channel}), rollout {m.get('rollout', 100)}%")


def cmd_promote(a):
    """Move the release the beta channel serves to stable (same signed manifest)."""
    check_rollout(a.rollout)
    checkout(a.dist)
    _, m = load_channel_manifest(a.dist, "beta", a.rev3)
    if a.version and m["version"] != a.version:
        sys.exit(f"error: beta serves {m['version']}, not {a.version}")
    if ota_sign.verify(m):
        sys.exit("error: the beta manifest does not verify; refusing to promote it")
    check_gate(a.gate, a.rollout, a.ungated)
    m["rollout"] = a.rollout
    stable = os.path.join(a.dist, channel_dir(True, "stable", a.rev3))
    write_manifest(os.path.join(stable, "manifest.json"), set_gate(m, a.gate))
    write_manifest(os.path.join(stable, f"{m['version']}.json"), set_gate(dict(m), False))
    if a.build:
        flash_parts(os.path.abspath(a.build), a.dist, a.rev3)
    else:
        print("note: web flasher not updated (pass --build <dir of that image's build> to update it)")
    commit_push(a.dist, f"firmware {m['version']} promoted to stable (rollout {a.rollout}%)")
    print(f"PROMOTED {m['version']} to stable, rollout {a.rollout}%")


def cmd_status(a):
    for label, channel in (("layout v2", "ota/v2"), ("v2 beta  ", "ota/v2/beta"), ("v2 rev3  ", "ota/v2-rev3"),
                           ("rev3 beta", "ota/v2-rev3/beta"), ("layout v1", "ota")):
        st, body, _ = fetch(f"{PAGES}/{channel}/manifest.json")
        if st == 200:
            m = json.loads(body)
            bst, _, hdr = fetch(m["url"] if not is_gated(m) else direct_url(m), method="HEAD")
            sig = "signed" if not ota_sign.verify(m) else "SIGNATURE BAD"
            print(f"firmware {label}: {m['version']}  rollout {m.get('rollout', 100)}%{'  gated' if is_gated(m) else ''}  {sig}  "
                  f"image {bst} {hdr.get('Content-Length', '?')} B  notes: {m.get('notes', '')}")
        else:
            print(f"firmware {label}: no manifest ({st})")
    print(f"update gate: {'answers' if gate_alive() else 'does not answer (or is not installed)'}")
    st, body, _ = fetch(f"{PAGES}/store-en.json")
    if st == 200:
        c = json.loads(body)
        print(f"store    {c['count']} apps, generated {c['generated']}")
    else:
        print(f"store: no catalog ({st})")


def main():
    try:
        sys.stdout.reconfigure(encoding="utf-8")
    except Exception:
        pass
    ap = argparse.ArgumentParser(description="publish to the NucleoOS-P4 distribution repo")
    ap.add_argument("--dist", default=os.environ.get("NUCLEO_DIST", r"D:\nucleoos-p4-store"),
                    help="local checkout of the distribution repo")
    sub = ap.add_subparsers(dest="cmd", required=True)

    def gate_options(p, gate=True):
        if gate:
            p.add_argument("--gate", action="store_true", help="download through the update gate (server/ota_gate)")
        p.add_argument("--ungated", action="store_true",
                       help="accept that boards with an exFAT card and an old recovery restart for ever")

    s = sub.add_parser("store", help="export the app store, commit, push")
    s.add_argument("-m", "--message", default="")
    s.add_argument("--apps-dir", action="append", help="apps root (repeat); default apps/ + D:\\w4store")
    s.add_argument("--no-wait", action="store_true")
    s.set_defaults(fn=cmd_store)

    f = sub.add_parser("firmware", help="publish a firmware image")
    f.add_argument("--version", default="", help="must match the image (a guard, not a setting)")
    f.add_argument("--bin", default="", help=f"image (default build/{BIN_NAME})")
    f.add_argument("--notes", default="", help="shown on the device update screen")
    f.add_argument("--replace", action="store_true", help="swap the image of an existing release")
    f.add_argument("--no-wait", action="store_true")
    f.add_argument("--no-main-release", action="store_true", help=f"don't also release it on {MAIN_REPO}")
    f.add_argument("--channel", choices=("stable", "beta"), default="stable",
                   help="beta: only devices on the beta channel see it (no web flasher, no main release)")
    f.add_argument("--rollout", type=int, default=100,
                   help="percent of devices that install it hands-free (widen later with `rollout`)")
    gate_options(f)
    f.set_defaults(fn=cmd_firmware)

    r = sub.add_parser("rollout", help="change the staged rollout of what a channel serves (0 = halt)")
    r.add_argument("percent", type=int)
    r.add_argument("--channel", choices=("stable", "beta"), default="stable")
    r.add_argument("--rev3", action="store_true", help="the chip revision 3.x channels (ota/v2-rev3)")
    gate_options(r, gate=False)
    r.set_defaults(fn=cmd_rollout)

    g = sub.add_parser("gate", help="put what a channel serves now behind the update gate (server/ota_gate), or not")
    g.add_argument("state", choices=("on", "off"))
    g.add_argument("--channel", choices=("stable", "beta"), default="stable")
    g.add_argument("--rev3", action="store_true", help="the chip revision 3.x channels (ota/v2-rev3)")
    gate_options(g, gate=False)
    g.set_defaults(fn=cmd_gate)

    pr = sub.add_parser("promote", help="publish the release the beta channel serves on stable")
    pr.add_argument("--version", default="", help="must match the beta release (a guard)")
    pr.add_argument("--rollout", type=int, default=100)
    pr.add_argument("--build", default="", help="build dir of that image: also refresh the web flasher")
    pr.add_argument("--rev3", action="store_true", help="the chip revision 3.x channels (ota/v2-rev3)")
    gate_options(pr)
    pr.set_defaults(fn=cmd_promote)

    m = sub.add_parser("main-release", help=f"release an image on {MAIN_REPO} (factory image + parts)")
    m.add_argument("--version", default="", help="must match the image (a guard, not a setting)")
    m.add_argument("--bin", default="", help=f"image (default build/{BIN_NAME}); flash_args must sit next to it")
    m.add_argument("--notes", default="", help="the 'what's new' paragraph")
    m.add_argument("--replace", action="store_true", help="refresh the files and notes of an existing release")
    m.set_defaults(fn=cmd_main_release)

    c = sub.add_parser("content", help="publish system content packs built by tools/content/build.py --sign")
    c.add_argument("--out", required=True, help="the build folder (tools/content/out/<version>)")
    c.add_argument("--no-wait", action="store_true")
    c.set_defaults(fn=cmd_content)

    t = sub.add_parser("status", help="what Pages serves now")
    t.set_defaults(fn=cmd_status)

    a = ap.parse_args()
    a.dist = os.path.abspath(a.dist)
    a.fn(a)


if __name__ == "__main__":
    main()
