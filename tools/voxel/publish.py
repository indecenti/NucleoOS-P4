#!/usr/bin/env python3
"""Describe the VoxelSpace worlds for the store: server/appstore/data_packs.json, rows "voxel-<world>".

    python tools/voxel/publish.py [--src D:\\VoxelSpaceNG\\out] [--tag voxel-2026.12] [--repo indecenti/nucleoos-p4-store]

A world (.vsw, 8 MB and more) is too big for an app's own assets (4 MB a file), so VoxelSpace NG and
Sky Ranger don't carry it: it comes as a data pack that lands in /sdcard/data/voxel/ (dest "voxel"), where
vs_open looks when the app's data/ folder has no copy. One pack per world: the world file and the sky it
is flown under, under the names the apps ask vs_open for (vs_open("alps", "day") -> alps.vsw + day.vss).

For each world in WORLDS it checks the baked files (voxelspace tools/bake.py output) the way the firmware
does (components/voxel/voxel_nv.c voxel_open), copies them under the names the device will use into
tools/voxel/.cache/<tag>/, and writes the pack: names and descriptions in five languages, sha256, size and
the URL each file will have as an asset of the GitHub release <tag>. Nothing is uploaded or published: the
commands to do it are printed at the end, for the owner to run.

Then: python server/appstore/export_static.py --out <store checkout> signs data/<id>/pack.sig with the
store key and adds the rows to the catalogs (kind "data2": dest "voxel" is data level 2, nv_store_pkg.h).
"""
import argparse
import datetime
import hashlib
import json
import os
import shutil
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
CACHE = os.path.join(HERE, ".cache")
OUT = os.path.join(ROOT, "server", "appstore", "data_packs.json")
sys.path.insert(0, os.path.join(ROOT, "tools"))
import store_sign  # noqa: E402  data_pack_text: the same rules the device parses

PAL_N = 128                      # components/voxel/core/vsng.h VS_PAL_N
DEST = "voxel"

# world id -> what goes in the pack. "files": (name on the device, baked file in --src).
WORLDS = {
    "alps": {
        "version": "1.0",
        "files": [("alps.vsw", "alps.vsw"), ("day.vss", "sky_day.vss")],
        "names": {"it": "Mondo VoxelSpace: Alpi", "en": "VoxelSpace world: Alps", "es": "Mundo VoxelSpace: Alpes",
                  "fr": "Monde VoxelSpace : Alpes", "de": "VoxelSpace-Welt: Alpen"},
        "descriptions": {
            "it": "Le Alpi di VoxelSpace NG e Sky Ranger: valli, laghi e vette su 2048x2048 celle, con il cielo "
                  "di giorno. Serve a giocare a quelle due app. {mb} MB sulla SD.",
            "en": "The Alps of VoxelSpace NG and Sky Ranger: valleys, lakes and peaks over 2048x2048 cells, with "
                  "the daytime sky. Needed to play those two apps. {mb} MB on the SD.",
            "es": "Los Alpes de VoxelSpace NG y Sky Ranger: valles, lagos y cumbres en 2048x2048 celdas, con el "
                  "cielo de día. Necesario para jugar a esas dos apps. {mb} MB en la SD.",
            "fr": "Les Alpes de VoxelSpace NG et Sky Ranger : vallées, lacs et sommets sur 2048x2048 cases, avec "
                  "le ciel de jour. Nécessaire pour jouer à ces deux apps. {mb} Mo sur la carte SD.",
            "de": "Die Alpen von VoxelSpace NG und Sky Ranger: Täler, Seen und Gipfel auf 2048x2048 Zellen, mit "
                  "dem Taghimmel. Nötig, um diese beiden Apps zu spielen. {mb} MB auf der SD-Karte.",
        },
    },
}


def check_world(path):
    """voxel_open's checks on a .vsw: VSW3, a 2^n x 2^n map (n 4..12), cells + detail all present."""
    with open(path, "rb") as f:
        head = f.read(32)
    size = os.path.getsize(path)
    if len(head) < 32 or head[:4] != b"VSW3":
        sys.exit(f"{path}: not a VSW3 world")
    log2, _water, _maxh, _vs, _zfar, detail, _r = struct.unpack("<7I", head[4:32])
    if not 4 <= log2 <= 12:
        sys.exit(f"{path}: map size 2^{log2} not allowed")
    need = 32 + PAL_N * 2 + (1 << (2 * log2)) * 2 + detail * 4096
    if size < need:
        sys.exit(f"{path}: {size} bytes, the header asks for {need}")
    return 1 << log2


def check_sky(path):
    """voxel_open's checks on a .vss: VSS2, w x h RGB565 pixels all present."""
    with open(path, "rb") as f:
        head = f.read(16)
    if len(head) < 16 or head[:4] != b"VSS2":
        sys.exit(f"{path}: not a VSS2 sky")
    w, h = struct.unpack("<HH", head[4:8])
    if not w or not h or os.path.getsize(path) < 16 + w * h * 2:
        sys.exit(f"{path}: sky {w}x{h} truncated")


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--src", default=r"D:\VoxelSpaceNG\out", help="folder with the baked .vsw / .vss files")
    ap.add_argument("--tag", default="")
    ap.add_argument("--repo", default="indecenti/nucleoos-p4-store")
    a = ap.parse_args()
    tag = a.tag or "voxel-" + datetime.date.today().strftime("%Y.%m")
    stage = os.path.join(CACHE, tag)
    os.makedirs(stage, exist_ok=True)
    packs, uploads = [], []
    for world, w in WORLDS.items():
        files, total = [], 0
        for name, baked in w["files"]:
            src = os.path.join(a.src, baked)
            if not os.path.isfile(src):
                sys.exit(f"{src}: missing (bake it with voxelspace tools/bake.py)")
            if name.endswith(".vsw"):
                side = check_world(src)
                print(f"  {name}: {side}x{side} world, {os.path.getsize(src)} bytes")
            else:
                check_sky(src)
            dst = os.path.join(stage, name)
            shutil.copyfile(src, dst)
            size = os.path.getsize(dst)
            total += size
            files.append({"name": name, "size": size, "sha256": sha256_file(dst),
                          "url": f"https://github.com/{a.repo}/releases/download/{tag}/{name}"})
            uploads.append(dst)
        mb = (total + (1 << 19)) >> 20
        pack = {
            "id": f"voxel-{world}", "version": w["version"], "dest": DEST, "category": "games",
            "author": "NucleoOS", "license": "PolyForm-Noncommercial-1.0.0",
            "source": "https://github.com/indecenti/NucleoOS-P4",
            "names": w["names"],
            "descriptions": {k: v.format(mb=mb) for k, v in w["descriptions"].items()},
            "featured": False, "files": files, "tag": tag,
        }
        store_sign.data_pack_text(pack)            # the device's rules: refuse here, not on the device
        packs.append(pack)

    keep = []                                      # every other pack (wiki-*, dict-*)
    if os.path.exists(OUT):
        with open(OUT, encoding="utf-8") as f:
            keep = [p for p in json.load(f).get("packs", []) if not p.get("id", "").startswith("voxel-")]
    with open(OUT, "w", encoding="utf-8", newline="\n") as f:
        json.dump({"_comment": "Store rows kind=data: wiki-* by tools/kb/publish.py, dict-* by "
                               "tools/dicts/gen_dicts.py publish, voxel-* (kind data2) by tools/voxel/publish.py.",
                   "packs": keep + packs}, f, ensure_ascii=False, indent=2)
        f.write("\n")
    print(f"-> {os.path.relpath(OUT, ROOT)}  ({len(packs)} world pack(s))")
    print("\nTo publish (owner, by hand), upload the files as assets of the release, then export the store:")
    print(f"  gh release create {tag} --repo {a.repo} --title \"VoxelSpace worlds {tag[6:]}\" \\")
    print("     --notes \"VoxelSpace NG worlds (data packs, dest voxel).\" \\")
    for u in uploads:
        print(f"     \"{u}\" \\")
    print("  python server/appstore/export_static.py --out <store checkout>")


if __name__ == "__main__":
    main()
