#!/usr/bin/env python3
"""Create a Homebrew Channel manifest for a verified release IPK."""
import hashlib
import json
from pathlib import Path
import sys

if len(sys.argv) != 4:
    raise SystemExit("usage: make-manifest.py IPK TAG OUTPUT")
ipk = Path(sys.argv[1])
tag = sys.argv[2]
output = Path(sys.argv[3])
info = json.loads((Path(__file__).resolve().parents[2] / "apps/tv/webos-app/appinfo.json").read_text())
if tag != "v" + info["version"]:
    raise SystemExit("release tag must match appinfo.json")
if not ipk.name.startswith(info["id"] + "_" + info["version"] + "_") or not ipk.is_file() or ipk.stat().st_size == 0:
    raise SystemExit("missing IPK")
# Fail before publishing: build-catalog.py applies the same limit afterwards.
if not info["appDescription"] or len(info["appDescription"]) > 80 or "\n" in info["appDescription"]:
    raise SystemExit("appDescription must be one line of at most 80 characters")
digest = hashlib.sha256(ipk.read_bytes()).hexdigest()
manifest = {
    "id": info["id"],
    "version": info["version"],
    "type": info["type"],
    "title": info["title"],
    "appDescription": info["appDescription"],
    "iconUri": "https://woscap.github.io/icon.png",
    "sourceUrl": "https://github.com/woscap/woscap",
    "rootRequired": True,
    "ipkUrl": f"https://github.com/woscap/woscap/releases/download/{tag}/{ipk.name}",
    "ipkHash": {"sha256": digest},
}
output.write_text(json.dumps(manifest, indent=2) + "\n")
