#!/usr/bin/env python3
"""Build a static Homebrew Channel repo.json for a published tag."""
import json
from pathlib import Path
import re
import sys
import urllib.error
import urllib.request

if len(sys.argv) != 3:
    raise SystemExit("usage: build-catalog.py TAG OUTPUT")
tag, output_path = sys.argv[1:]
if not re.fullmatch(r"v(?:0|[1-9][0-9]*)(?:\.(?:0|[1-9][0-9]*)){2}", tag):
    raise SystemExit("expected a version tag such as v0.2.15")

request = urllib.request.Request(
    f"https://api.github.com/repos/woscap/woscap/releases/tags/{tag}",
    headers={"Accept": "application/vnd.github+json", "User-Agent": "woscap-pages"},
)
try:
    # The unauthenticated request checks the release that download users can see.
    with urllib.request.urlopen(request, timeout=15) as response:
        release = json.load(response)
except urllib.error.HTTPError as error:
    if error.code != 404:
        raise
    raise SystemExit(f"{tag} has no public GitHub Release") from error

if release["tag_name"] != tag or release["draft"] or not release["published_at"]:
    raise SystemExit(f"{tag} has no public GitHub Release")
assets = {asset["name"] for asset in release["assets"] if asset["state"] == "uploaded"}
manifest = "org.webosbrew.woscap.manifest.json"
ipk_prefix = f"org.webosbrew.woscap_{tag[1:]}_"
if manifest not in assets or not any(name.startswith(ipk_prefix) and name.endswith(".ipk") for name in assets):
    raise SystemExit(f"{tag} lacks the Homebrew manifest or matching IPK")

catalog = {
    "paging": {"page": 1, "count": 1, "maxPage": 1, "itemsTotal": 1},
    "packages": [{
        "id": "org.webosbrew.woscap",
        "title": "woscap",
        "iconUri": "https://woscap.github.io/icon.png",
        "manifestUrl": f"https://github.com/woscap/woscap/releases/download/{tag}/{manifest}",
        # The app page shows this, not the manifest's appDescription.
        "shortDescription": "woscap lets you stream your TV's video and audio to your computer and control "
                            "your TV. It's like a better capture card built into your TV!",
    }],
}
Path(output_path).write_text(json.dumps(catalog, indent=2) + "\n")
