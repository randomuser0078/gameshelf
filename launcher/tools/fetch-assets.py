#!/usr/bin/env python3
"""Downloads the CC0 Poly Haven assets the room is built from.

    fetch-assets.py <dir>

Models and textures come as .blend files with their textures beside them, at
2k; the HDRI at 2k. Already downloaded files are kept.
"""
import json
import sys
import urllib.request
from pathlib import Path

MODELS = ["potted_plant_02", "potted_plant_04", "hanging_picture_frame_02", "ceramic_vase_01",
          "standing_picture_frame_02"]
TEXTURES = ["oak_veneer_01", "white_plaster_02"]
HDRI = "small_empty_room_1"
UA = {"User-Agent": "gameshelf-asset-fetch"}


def get(url):
    with urllib.request.urlopen(urllib.request.Request(url, headers=UA)) as r:
        return r.read()


def save(url, path):
    if path.exists() and path.stat().st_size > 0:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(get(url))
    print("  ", path)


def blend_with_textures(asset, out):
    files = json.loads(get("https://api.polyhaven.com/files/" + asset))
    entry = files["blend"]["2k"]["blend"]
    base = out / asset
    save(entry["url"], base / (asset + ".blend"))
    for rel, info in entry.get("include", {}).items():
        save(info["url"], base / rel)


def main():
    out = Path(sys.argv[1])
    for asset in MODELS + TEXTURES:
        print(asset)
        blend_with_textures(asset, out)
    print(HDRI)
    files = json.loads(get("https://api.polyhaven.com/files/" + HDRI))
    save(files["hdri"]["2k"]["hdr"]["url"], out / (HDRI + ".hdr"))


if __name__ == "__main__":
    main()
