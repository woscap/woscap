#!/usr/bin/env python3
"""Relay UDP ports from host loopback to the Beanjar VM, for browser tests.

Beanjar forwards only TCP, but the browser player's WebTransport uses UDP
45821 (control) and 45823 (media). This listens on the host at 10.0.2.15, the
guest's own NAT address (beanjar.sh adds it to the host's loopback), so the
address the TV app shows works on the host. It carries each datagram, framed, through `podman exec` to a copy of this script
inside the VM's network namespace, which sends it to the guest from one
socket per client. Frame: port u16, client u32, length u16, then the datagram.

    beanjar-relay.py PORT...        relay these UDP ports (run by beanjar.sh)
    beanjar-relay.py --tcp PORT     connect stdin and stdout to the guest's
                                    TCP PORT (socat runs this per connection)
"""
import os
import socket
import struct
import subprocess
import sys
import threading

CONTAINER = os.environ.get("WOSCAP_BEANJAR_CONTAINER", "woscap-beanjar-lab")
GUEST = "10.0.2.15"
BIND = os.environ.get("WOSCAP_BEANJAR_BIND", GUEST)
VM = os.environ.get("WOSCAP_BEANJAR_VM", "")
HEAD = struct.Struct(">HIH")
# QEMU and the relay share the guest's network namespace. Use the named QEMU
# process for matrix runs where several guests are active.
IN_VM = """
vm=$1
shift
if [ -n "$vm" ]; then
    pid=$(beanjar show "$vm" | sed -n 's/^pid: //p')
else
    pid=$(pgrep -f '(^|/)beanjar-relay unix:' | head -n 1)
fi
case $pid in ''|*[!0-9]*) exit 1;; esac
exec nsenter -t "$pid" -U -n --preserve-credentials "$@"
"""


def read_exact(stream, n):
    data = b""
    while len(data) < n:
        chunk = stream.read(n - len(data))
        if not chunk:
            raise EOFError
        data += chunk
    return data


def guest_side():
    out, lock, sockets = sys.stdout.buffer, threading.Lock(), {}

    def replies(sock, port, client):
        while True:
            data = sock.recv(65535)
            with lock:
                out.write(HEAD.pack(port, client, len(data)) + data)
                out.flush()

    while True:
        port, client, n = HEAD.unpack(read_exact(sys.stdin.buffer, HEAD.size))
        data = read_exact(sys.stdin.buffer, n)
        sock = sockets.get((port, client))
        if sock is None:
            sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            sock.connect((GUEST, port))
            sockets[(port, client)] = sock
            threading.Thread(target=replies, args=(sock, port, client), daemon=True).start()
        try:
            sock.send(data)
        except OSError:
            pass  # the guest port is closed: as on a real network, drop it


def host_side(ports):
    source = open(__file__, encoding="utf-8").read()
    inner = subprocess.Popen(
        ["podman", "exec", "-i", CONTAINER, "sh", "-c", IN_VM, "sh", VM,
         "python3", "-u", "-c", "import sys; exec(compile(sys.argv[1], 'relay', 'exec'))", source, "--guest"],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    listeners, clients, addresses, lock = {}, {}, {}, threading.Lock()
    for port in ports:
        listeners[port] = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        listeners[port].bind((BIND, port))

    def forward(port, listener):
        while True:
            data, address = listener.recvfrom(65535)
            with lock:
                client = clients.setdefault((port, address), len(clients) + 1)
                addresses[client] = address
                inner.stdin.write(HEAD.pack(port, client, len(data)) + data)
                inner.stdin.flush()

    for port, listener in listeners.items():
        threading.Thread(target=forward, args=(port, listener), daemon=True).start()
    # Ends when the VM stops; beanjar.sh starts the relay again next time.
    while True:
        port, client, n = HEAD.unpack(read_exact(inner.stdout, HEAD.size))
        listeners[port].sendto(read_exact(inner.stdout, n), addresses[client])


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--tcp":
        port = str(int(sys.argv[2]))
        os.execvp("podman", ["podman", "exec", "-i", CONTAINER, "sh", "-c", IN_VM, "sh", VM,
                             "busybox", "nc", GUEST, port])
    elif sys.argv[-1] == "--guest":
        guest_side()
    elif len(sys.argv) > 1:
        try:
            host_side([int(port) for port in sys.argv[1:]])
        except EOFError:
            sys.exit("beanjar-relay: the VM side closed")
    else:
        sys.exit(__doc__)
