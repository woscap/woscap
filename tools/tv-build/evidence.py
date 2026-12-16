"""Record the identities of a locally verified package and its runtime files."""
import hashlib
import io
import json
from pathlib import Path
import subprocess
import sys
import tarfile

ipk = Path(sys.argv[1])
info = json.loads(Path("apps/tv/webos-app/appinfo.json").read_text())
status = subprocess.check_output(
    ["git", "status", "--porcelain", "--untracked-files=normal"], text=True
)
revision = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
data = subprocess.check_output(["ar", "p", ipk, "data.tar.gz"])
components = {}
with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as archive:
    for member in archive:
        name = member.name.lstrip("./")
        if member.isfile() and ("/bin/" in name or "/services/" in name):
            components[name] = hashlib.sha256(archive.extractfile(member).read()).hexdigest()
evidence = {
    "revision": revision,
    "working_tree_dirty": bool(status),
    "version": info["version"],
    "package": ipk.name,
    "sha256": hashlib.sha256(ipk.read_bytes()).hexdigest(),
    "components_sha256": components,
    "validation": {"package_layout": "passed", "hardware": "pending"},
}
output = ipk.with_suffix(".ipk.build.json")
temporary = output.with_suffix(".json.new")
temporary.write_text(json.dumps(evidence, sort_keys=True, indent=2) + "\n")
temporary.replace(output)
