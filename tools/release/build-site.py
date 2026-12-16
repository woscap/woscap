#!/usr/bin/env python3
"""Stage the browser player for GitHub Pages without duplicating its source."""
from pathlib import Path
import json
import shutil
import sys

root = Path(__file__).resolve().parents[2]
source = root / "apps/paired/web"
destination = Path(sys.argv[1]).resolve() if len(sys.argv) == 2 else root / "build/site"
if destination.exists():
    shutil.rmtree(destination)
shutil.copytree(source, destination)
shutil.copytree(root / "licenses/browser", destination / "licenses")
shutil.copy2(root / "LICENSE", destination / "LICENSE.txt")
shutil.copy2(root / "site/coi.js", destination / "coi.js")
shutil.copy2(root / "site/coi-sw.js", destination / "coi-sw.js")
shutil.copy2(root / "site/icon.png", destination / "icon.png")
index = destination / "index.html"
html = index.read_text()
old = '<script type="module" src="main.js"></script>'
assert html.count(old) == 1
html = html.replace(old, '<script type="module" src="coi.js"></script>')
csp = ("default-src 'none'; script-src 'self' 'wasm-unsafe-eval'; "
       "worker-src 'self'; style-src 'self'; img-src 'self' data:; "
       "connect-src 'self' https:; base-uri 'none'; form-action 'none'; object-src 'none'")
html = html.replace('<title>woscap</title>',
                    f'<meta http-equiv="Content-Security-Policy" content="{csp}">\n<title>woscap</title>')
index.write_text(html)
(destination / ".nojekyll").touch()
# The player shows its version; the PC helper serves the same file itself.
appinfo = json.loads((root / "apps/tv/webos-app/appinfo.json").read_text())
(destination / "version.json").write_text(json.dumps({"version": appinfo["version"]}) + "\n")
