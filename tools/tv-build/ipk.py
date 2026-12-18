"""Write an IPK's outer archive, byte for byte the same every time.

Like `ar rcD`, but with full file modes: webOS 3 and 4 refuse to install an
archive whose members have the mode 644 instead of 100644.
"""
from pathlib import Path
import sys

with open(sys.argv[1], "wb") as out:
    out.write(b"!<arch>\n")
    for name in sys.argv[2:]:
        data = Path(name).read_bytes()
        out.write(f"{name + '/':<16}{0:<12}{0:<6}{0:<6}{'100644':<8}{len(data):<10}`\n".encode())
        out.write(data + b"\n" * (len(data) % 2))
