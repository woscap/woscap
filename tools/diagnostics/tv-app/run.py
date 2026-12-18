#!/usr/bin/env python3
"""Run the TV app's page in the Chromium versions that webOS TVs contain.

  run.py [VERSION...]        Run through `tools/dev/tv.sh test app`.

page.js stands in for the TV's service and drives the page. Keys are real X11
key presses. Screenshots and results go to build/tv-app/.
"""
import concurrent.futures
import functools
import http.server
import json
import os
from pathlib import Path
import queue
import subprocess
import sys
import tempfile
import threading
import urllib.parse

# 38 and 53 were read from LG's firmware (libcbe.so): OLED55B6P 05.70.55.01 and
# OLED55B7P 06.10.65.01 have 38.0.2125, the B9's 05.50.00.01 has 53.0.2785. The
# newer rows are the versions LG documents for web apps.
TVS = {
    "38": "webOS 3.x (2016-2017)",
    "53": "webOS 4.x (2018-2019)",
    "68": "webOS 5 (2020)",
    "79": "webOS 6 (2021)",
    "87": "webOS 22 (2022)",
}
KEYS = {"Up", "Down", "Left", "Right", "Return"}
root = Path(__file__).resolve().parents[3]
app = root / "apps/tv/webos-app"
output = root / "build/tv-app"


class Page(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *args, version, results, env, **kwargs):
        self.version, self.results, self.env = version, results, env
        super().__init__(*args, directory=str(app), **kwargs)

    def log_message(self, *args):
        pass

    def reply(self, body=b"", kind="text/plain"):
        self.send_response(200)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        path, _, query = self.path.partition("?")
        if path == "/":
            # The stand-in has to be there before the page's own script runs.
            page = (app / "index.html").read_text()
            assert page.count("<script>") == 1
            stand_in = (Path(__file__).parent / "page.js").read_text()
            self.reply(page.replace("<script>", f"<script>{stand_in}</script>\n<script>").encode(), "text/html")
        elif path == "/icon.png":
            self.reply((root / "site/icon.png").read_bytes(), "image/png")
        else:
            self.send_error(404)

    def do_POST(self):
        path, _, query = self.path.partition("?")
        name = urllib.parse.unquote(query)
        body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        if path == "/key" and name in KEYS:
            subprocess.run(["xdotool", "key", name], env=self.env, check=True)
        elif path == "/shot" and name.isalnum():
            subprocess.run(["import", "-window", "root", str(output / f"{self.version}-{name}.png")],
                           env=self.env, check=True)
        elif path == "/done":
            self.results.put(json.loads(body))
        self.reply()


def run(version, display):
    results = queue.Queue()
    env = dict(os.environ, DISPLAY=f":{display}")
    screen = subprocess.Popen(["Xvfb", env["DISPLAY"], "-screen", "0", "1920x1080x24", "-nolisten", "tcp"],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    handler = functools.partial(Page, version=version, results=results, env=env)
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    with tempfile.TemporaryDirectory() as profile, open(output / f"{version}.log", "w") as log:
        subprocess.run(["sh", "-c", "for i in $(seq 100); do xdpyinfo >/dev/null 2>&1 && exit; sleep .1; done; exit 1"],
                       env=env, check=True)
        browser = subprocess.Popen(
            [f"/opt/chromium-{version}/chrome-linux/chrome", "--no-sandbox", "--disable-gpu", "--no-first-run",
             "--disable-dev-shm-usage", "--disable-default-apps", "--disable-background-networking", "--disable-sync",
             "--password-store=basic", "--disable-infobars", "--kiosk", "--window-size=1920,1080",
             "--window-position=0,0", f"--user-data-dir={profile}",
             f"http://127.0.0.1:{server.server_address[1]}/"],
            env=env, stdout=log, stderr=log)
        try:
            return results.get(timeout=60)
        except queue.Empty:
            subprocess.run(["import", "-window", "root", str(output / f"{version}-timeout.png")], env=env)
            return {"agent": "", "problems": ["the page did not finish within 60 seconds"]}
        finally:
            browser.terminate()
            try:
                browser.wait(10)
            except subprocess.TimeoutExpired:
                browser.kill()
                browser.wait()
            server.shutdown()
            screen.terminate()
            screen.wait()


output.mkdir(parents=True, exist_ok=True)
failed = False
versions = sys.argv[1:] or list(TVS)
# Each browser has its own display, server and profile, so they run together.
with concurrent.futures.ThreadPoolExecutor() as pool:
    finished = list(pool.map(run, versions, range(90, 90 + len(versions))))
for version, result in zip(versions, finished):
    problems = list(result["problems"])
    if f"Chrome/{version}." not in result["agent"]:
        problems.append(f"ran in the wrong browser: {result['agent'] or 'unknown'}")
    failed = failed or bool(problems)
    print(f"Chromium {version}, {TVS[version]}: {'FAILED' if problems else 'passed'}", flush=True)
    for problem in problems:
        print(f"  {problem}", flush=True)
sys.exit(failed)
