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

# The short description is the app's tagline. The webOS Brew repo allows one
# line of at most 80 characters.
appinfo = Path(__file__).resolve().parents[2] / "apps/tv/webos-app/appinfo.json"
description = json.loads(appinfo.read_text())["appDescription"]
if not description or len(description) > 80 or "\n" in description:
    raise SystemExit("appDescription must be one line of at most 80 characters")

catalog = {
    "paging": {"page": 1, "count": 1, "maxPage": 1, "itemsTotal": 1},
    "packages": [{
        "id": "org.webosbrew.woscap",
        "title": "woscap",
        "iconUri": "https://woscap.github.io/icon.png",
        "manifestUrl": f"https://github.com/woscap/woscap/releases/download/{tag}/{manifest}",
        "shortDescription": description,
        # Homebrew Channel's install page shows this one. It must start with a
        # block such as <p>: the page's style cuts off the first line otherwise.
        "fullDescriptionUrl": "https://woscap.github.io/description.html",
    }],
}
output = Path(output_path)
output.write_text(json.dumps(catalog, indent=2) + "\n")
(output.parent / "description.html").write_bytes(Path(__file__).with_name("description.html").read_bytes())
