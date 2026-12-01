"""Minimal Xbox Debug Monitor (XBDM, TCP 731) client for a hardware console.

Usage (paths are console paths, e.g. E:\\dxt\\fdrive.dxt):
  python xbox/tools/xbdm.py drives
  python xbox/tools/xbdm.py ls <console dir>
  python xbox/tools/xbdm.py df <drive letter>
  python xbox/tools/xbdm.py put <local file> <console file>
  python xbox/tools/xbdm.py get <console file> <local file>
  python xbox/tools/xbdm.py mkdir <console dir>
  python xbox/tools/xbdm.py sync <local dir> <console dir>   (sends new/changed files)
  python xbox/tools/xbdm.py boot <console xbe> [local xbe]   (xbreboot + wait for it)
  python xbox/tools/xbdm.py launch <console xbe>   (raw magicboot; avoid, see boot)
  python xbox/tools/xbdm.py shot <local png>
  python xbox/tools/xbdm.py reboot
  python xbox/tools/xbdm.py cmd "<raw command>"

The console address comes from --host or the XBOX_HOST environment variable.
`sync` keeps a host-side record of what it sent (sha256 per file) under
xbox/test-artifacts/xbdm-sync-<host>.json and skips files whose hash and
console size are unchanged. It never deletes anything on the console.
"""
import argparse
import hashlib
import json
import os
import socket
import struct
import sys
import time

PORT = 731
FATX_NAME_MAX = 42
REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


class Xbdm:
    def __init__(self, host, timeout=15):
        self.host = host
        self.sock = socket.create_connection((host, PORT), timeout=timeout)
        self.file = self.sock.makefile("rb")
        line = self._line()
        if not line.startswith("201"):
            raise RuntimeError("unexpected greeting: " + line)

    def _line(self):
        raw = self.file.readline()
        if not raw:
            raise RuntimeError("connection closed")
        return raw.decode("latin-1").rstrip("\r\n")

    def send(self, command):
        self.sock.sendall((command + "\r\n").encode("latin-1"))
        return self._line()

    def command(self, command):
        """Returns (status line, list of lines for multiline replies)."""
        status = self.send(command)
        lines = []
        if status.startswith("202"):
            while True:
                line = self._line()
                if line == ".":
                    break
                lines.append(line)
        return status, lines

    def close(self):
        try:
            self.sock.sendall(b"bye\r\n")
        except OSError:
            pass
        self.sock.close()

    # --- helpers -------------------------------------------------------
    @staticmethod
    def fields(line):
        out = {}
        for part in line.split(" "):
            if "=" in part:
                key, value = part.split("=", 1)
                out[key] = value.strip('"')
            elif part:
                out[part] = True
        return out

    def listdir(self, path):
        status, lines = self.command('dirlist name="%s"' % path)
        if not status.startswith("202"):
            raise RuntimeError("dirlist %s: %s" % (path, status))
        entries = []
        for line in lines:
            f = self.fields(line)
            size = (int(f.get("sizehi", "0"), 16) << 32) | int(f.get("sizelo", "0"), 16)
            entries.append((f["name"], size, "directory" in f))
        return entries

    def mkdir(self, path):
        status = self.send('mkdir name="%s"' % path)
        if not (status.startswith("200") or status.startswith("410")):
            raise RuntimeError("mkdir %s: %s" % (path, status))

    def put(self, local, remote):
        size = os.path.getsize(local)
        status = self.send('sendfile name="%s" length=0x%x' % (remote, size))
        if not status.startswith("204"):
            raise RuntimeError("sendfile %s: %s" % (remote, status))
        with open(local, "rb") as src:
            while True:
                chunk = src.read(1 << 16)
                if not chunk:
                    break
                self.sock.sendall(chunk)
        status = self._line()
        if not status.startswith("200"):
            raise RuntimeError("sendfile %s: %s" % (remote, status))
        return size

    def get(self, remote, local):
        status = self.send('getfile name="%s"' % remote)
        if not status.startswith("203"):
            raise RuntimeError("getfile %s: %s" % (remote, status))
        size = struct.unpack("<I", self.file.read(4))[0]
        remaining = size
        with open(local, "wb") as dst:
            while remaining:
                chunk = self.file.read(min(remaining, 1 << 16))
                if not chunk:
                    raise RuntimeError("getfile %s: connection closed" % remote)
                dst.write(chunk)
                remaining -= len(chunk)
        return size


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as src:
        for chunk in iter(lambda: src.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


PCRTC_START = 0xFD600800


def read_memory(x, address, length):
    """Reads guest memory with XBDM 'getmem2' (binary reply)."""
    out = bytearray()
    while len(out) < length:
        count = min(length - len(out), 0x10000)
        status = x.send("getmem2 addr=0x%x length=0x%x" % (address + len(out), count))
        if not status.startswith("203"):
            raise RuntimeError("getmem2 0x%x: %s" % (address + len(out), status))
        got = 0
        while got < count:
            chunk = x.file.read(count - got)
            if not chunk:
                raise RuntimeError("getmem2: connection closed")
            out += chunk
            got += len(chunk)
    return bytes(out)


def screenshot(x, out_path, width=720, height=480, pitch=None):
    """Saves the frame the display is scanning out as PNG.

    XBDM's own 'screenshot' needs the XDK's D3D state, which nxdk titles do
    not have, so this reads PCRTC_START (scan-out address) and copies the
    X8R8G8B8 frame out of memory. Width/height default to the game's
    720x480 mode; pitch defaults to width*4 (pbkit's colour surface pitch).
    """
    # A copy takes about a second; the title recycles its buffers many times
    # in that time. Halt the title's threads (XBDM stop), let the GPU drain,
    # copy the shown buffer, then resume.
    stopped = x.send("stop").startswith("200")
    try:
        if stopped:
            time.sleep(0.1)
        start = struct.unpack("<I", read_memory(x, PCRTC_START, 4))[0] & 0x03FFFFFF
        pitch = pitch or width * 4
        data = read_memory(x, 0x80000000 | start, pitch * height)
    finally:
        if stopped:
            x.send("go")
    from PIL import Image
    image = Image.frombuffer("RGBA", (width, height), data, "raw", "BGRA", pitch, 1)
    image.convert("RGB").save(out_path)
    return "saved %dx%d frame at 0x%08x to %s" % (width, height, start, out_path)


def sync(x, local_root, remote_root):
    record_dir = os.path.join(REPO, "xbox", "test-artifacts")
    os.makedirs(record_dir, exist_ok=True)
    record_path = os.path.join(record_dir, "xbdm-sync-%s.json" % x.host.replace(":", "_"))
    record = {}
    if os.path.exists(record_path):
        with open(record_path) as src:
            record = json.load(src)
    sent = skipped = sent_bytes = 0
    started = time.time()
    x.mkdir(remote_root)
    for directory, dirs, files in os.walk(local_root):
        dirs.sort()
        rel_dir = os.path.relpath(directory, local_root)
        remote_dir = remote_root if rel_dir == "." else remote_root + "\\" + rel_dir.replace("/", "\\").replace(os.sep, "\\")
        if rel_dir != ".":
            x.mkdir(remote_dir)
        try:
            existing = {name.lower(): size for name, size, is_dir in x.listdir(remote_dir) if not is_dir}
        except RuntimeError:
            existing = {}
        for name in sorted(files):
            local = os.path.join(directory, name)
            remote = remote_dir + "\\" + name
            if len(name) > FATX_NAME_MAX:
                print("  skipped (name over %d characters, FATX limit): %s" % (FATX_NAME_MAX, remote))
                continue
            size = os.path.getsize(local)
            digest = sha256(local)
            key = remote.lower()
            if existing.get(name.lower()) == size and record.get(key) == digest:
                skipped += 1
                continue
            x.put(local, remote)
            record[key] = digest
            sent += 1
            sent_bytes += size
            if sent % 50 == 0:
                with open(record_path, "w") as dst:
                    json.dump(record, dst, indent=0, sort_keys=True)
                elapsed = max(time.time() - started, 0.001)
                print("  %d files, %.1f MB, %.1f MB/s" % (sent, sent_bytes / 1e6, sent_bytes / 1e6 / elapsed), flush=True)
    with open(record_path, "w") as dst:
        json.dump(record, dst, indent=0, sort_keys=True)
    elapsed = max(time.time() - started, 0.001)
    print("sent %d files (%.1f MB) in %.0f s, %d unchanged" % (sent, sent_bytes / 1e6, elapsed, skipped))


XBREBOOT = r"C:\XDK\Xbox\Bin\xbreboot.exe"


def boot(host, xbe, local_xbe, timeout=120):
    """Launches a title with the XDK's xbreboot (a raw XBDM magicboot left
    the console off the network) and waits until XBDM reports it running
    with the local build's timestamp."""
    import subprocess
    subprocess.run([XBREBOOT, "/x", host, "x" + xbe], check=True)
    stamp = struct.unpack_from("<I", open(local_xbe, "rb").read(), 0x114)[0]
    deadline = time.time() + timeout
    time.sleep(5)
    while time.time() < deadline:
        try:
            x = Xbdm(host, timeout=4)
            try:
                status, lines = x.command("xbeinfo running")
            finally:
                x.close()
            text = " ".join(lines).lower()
            if xbe.lower() in text and "timestamp=0x%08x" % stamp in text:
                return "running %s (timestamp 0x%08x)" % (xbe, stamp)
        except (OSError, RuntimeError):
            pass
        time.sleep(2)
    raise RuntimeError("%s did not start within %ds" % (xbe, timeout))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--host", default=os.environ.get("XBOX_HOST"))
    parser.add_argument("action")
    parser.add_argument("args", nargs="*")
    a = parser.parse_args()
    if not a.host:
        sys.exit("no console address: pass --host or set XBOX_HOST")
    if a.action == "boot":
        local = a.args[1] if len(a.args) > 1 else os.path.join(REPO, "xbox", "build", "release", "default.xbe")
        print(boot(a.host, a.args[0], local))
        return
    x = Xbdm(a.host)
    try:
        if a.action == "drives":
            print(x.send("drivelist"))
        elif a.action == "ls":
            for name, size, is_dir in x.listdir(a.args[0]):
                print("%-40s %s" % (name, "<dir>" if is_dir else size))
        elif a.action == "df":
            status, lines = x.command('drivefreespace name="%s:\\"' % a.args[0].rstrip(":\\"))
            if not lines:
                sys.exit(status)
            f = x.fields(" ".join(lines))
            free = (int(f["freetocallerhi"], 16) << 32) | int(f["freetocallerlo"], 16)
            total = (int(f["totalbyteshi"], 16) << 32) | int(f["totalbyteslo"], 16)
            print("free %.1f MB of %.1f MB" % (free / 1e6, total / 1e6))
        elif a.action == "put":
            print("sent %d bytes" % x.put(a.args[0], a.args[1]))
        elif a.action == "get":
            print("received %d bytes" % x.get(a.args[0], a.args[1]))
        elif a.action == "mkdir":
            x.mkdir(a.args[0])
        elif a.action == "sync":
            sync(x, a.args[0], a.args[1].rstrip("\\"))
        elif a.action == "launch":
            xbe = a.args[0]
            folder = xbe.rsplit("\\", 1)[0] + "\\"
            print(x.send('magicboot title="%s" directory="%s"' % (xbe, folder)))
        elif a.action == "shot":
            # optional size, e.g. `shot out.png 1280x720` for the 720p mode
            size = (a.args[1] if len(a.args) > 1 else "720x480").lower().split("x")
            print(screenshot(x, a.args[0], int(size[0]), int(size[1])))
        elif a.action == "reboot":
            print(x.send("reboot"))
        elif a.action == "cmd":
            status, lines = x.command(a.args[0])
            print(status)
            for line in lines:
                print("  " + line)
        else:
            sys.exit("unknown action " + a.action)
    finally:
        x.close()


if __name__ == "__main__":
    main()
