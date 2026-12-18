"""Check the installed layout and mixed ARM ABIs without unpacking the IPK."""
import io
import json
import re
from pathlib import Path
import subprocess
import sys
import tarfile


def require(ok, message):
    if not ok:
        raise SystemExit(f"Invalid TV package: {message}")


def archive(name):
    data = subprocess.check_output(["ar", "p", sys.argv[1], name + ".tar.gz"])
    return tarfile.open(fileobj=io.BytesIO(data), mode="r:gz")


# webOS 3 and 4 reject (error -5) an archive whose members are not regular files
# by mode, which is how `ar` writes them in its reproducible mode.
raw = Path(sys.argv[1]).read_bytes()
require(raw.startswith(b"!<arch>\n"), "archive format")
offset, members = 8, []
while offset < len(raw):
    header = raw[offset:offset + 60]
    require(header[40:48].strip() == b"100644" and header[58:] == b"`\n", "archive member mode")
    members.append(header[:16].strip().rstrip(b"/").decode())
    size = int(header[48:58])
    offset += 60 + size + size % 2
require(members == ["debian-binary", "control.tar.gz", "data.tar.gz"], "archive members")

info = json.loads(Path("apps/tv/webos-app/appinfo.json").read_text())
app_id = info["id"]
service_id = app_id + ".service"
app = f"usr/palm/applications/{app_id}/"
service = f"usr/palm/services/{service_id}/"
with archive("control") as control:
    fields = control.extractfile("control").read().decode().splitlines()
    require(f"Package: {app_id}" in fields, "control ID")
    require(f"Version: {info['version']}" in fields, "control version")

with archive("data") as data:
    def read(path, executable=False):
        member = data.getmember(path)
        require(member.isfile() and member.size, path)
        if executable:
            require(member.mode & 0o111 == 0o111, f"{path} permissions")
        return data.extractfile(member).read()

    pkg = json.loads(read(f"usr/palm/packages/{app_id}/packageinfo.json"))
    require(pkg["app"] == app_id and pkg["version"] == info["version"]
            and pkg["services"] == [service_id], "packageinfo.json")
    require(json.loads(read(app + "appinfo.json")) == info, "appinfo.json")
    manifest = json.loads(read(service + "services.json"))
    require(manifest["id"] == service_id and manifest["engine"] == "native"
            and manifest["executable"] == "woscapd", "native service")
    read(app + info["main"])
    for key in ("icon", "largeIcon", "splashBackground"):
        require(read(app + info[key]).startswith(b"\x89PNG\r\n\x1a\n"), key)
    for script in ("startup.sh", "manage.sh", "bin/woscap-probe"):
        read(app + script, True)

    def elf(path, bits):
        header = read(path, not path.endswith(".so"))[:20]
        elf_class, machine = {32: (1, 40), 64: (2, 183)}[bits]
        require(header[:4] == b"\x7fELF" and header[4] == elf_class and header[5] == 1
                and int.from_bytes(header[18:20], "little") == machine, f"{path} ARM{bits}")

    def runs_on_old_firmware(path):
        """webOS 3 has glibc 2.19 and an older libstdc++ than the SDK's."""
        contents = data.extractfile(path).read()
        needed = [tuple(map(int, v.split(b"."))) for v in re.findall(rb"GLIBC_(2\.[0-9.]*[0-9])\0", contents)]
        require(max(needed, default=(2, 0)) <= (2, 19), f"{path} needs glibc {max(needed, default=0)}")
        require(b"libstdc++.so" not in contents and b"libgcc_s.so" not in contents, f"{path} needs a C++ runtime")

    read(app + "licenses/LICENSE.pyrowave")
    for name in ("gpu-shared", "tv-probe", "pyro-shared", "pyro-1440p"):
        elf(app + "bin/" + name, 32)
    for name in ("woscapd", "capture-1440p.so"):
        elf(service + name, 32)
        runs_on_old_firmware(service + name)
    for name in ("woscap-control", "woscap-worker", "jpeg-shared", "pcm-sender"):
        elf(app + "bin/arm32/" + name, 32)
        if not name.startswith("woscap-"):  # Go programs are static
            runs_on_old_firmware(app + "bin/arm32/" + name)
    for name in ("woscap-control", "woscap-worker", "htj2k-shared", "pcm-sender",
                 "jpeg-shared", "jpeg-1440p", "x264-shared", "x264-1440p"):
        elf(app + "bin/" + name, 64)
