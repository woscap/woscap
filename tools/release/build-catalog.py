#!/usr/bin/env python3
"""Build a static Homebrew Channel repo.json from the latest public release."""
import json
import os
from pathlib import Path
import sys
import urllib.error
import urllib.request

if len(sys.argv) != 2:
    raise SystemExit("usage: build-catalog.py OUTPUT")
output = Path(sys.argv[1])
request = urllib.request.Request(
    "https://api.github.com/repos/woscap/woscap/releases/latest",
    headers={"Accept": "application/vnd.github+json", "User-Agent": "woscap-pages"},
)
if token := os.environ.get("GH_TOKEN"):
    request.add_header("Authorization", "Bearer " + token)
try:
    with urllib.request.urlopen(request, timeout=15) as response:
        release = json.load(response)
except urllib.error.HTTPError as error:
    if error.code != 404:
        raise
    release = None
packages = []
if release is not None:
    assets = {asset["name"] for asset in release.get("assets", [])}
    if "org.webosbrew.woscap.manifest.json" not in assets or not any(name.endswith(".ipk") for name in assets):
        raise SystemExit("latest published release lacks the manifest or IPK")
    packages.append({
        "id": "org.webosbrew.woscap",
        "title": "woscap",
        "iconUri": "https://woscap.github.io/icon.png",
        "manifestUrl": "https://github.com/woscap/woscap/releases/latest/download/org.webosbrew.woscap.manifest.json",
    })
catalog = {
    "paging": {"page": 1, "count": len(packages), "maxPage": 1, "itemsTotal": len(packages)},
    "packages": packages,
}
output.write_text(json.dumps(catalog, indent=2) + "\n")
