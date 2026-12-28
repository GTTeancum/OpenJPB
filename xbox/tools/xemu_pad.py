"""Drive the OpenJPB Xbox build in XEMU through its test-only remote pad.

The guest's jpb_XboxRemotePad record is written straight into the running
XEMU process, without pausing it. Guest counters are read through the XEMU monitor and
screenshots use XEMU's own screenshot facility. Never sends host input.

Steps (each argument is one step):
  press A[,B...] [frames]   hold the buttons for frames (default 4), then release
  hold A[,B...]             hold until the next release/press/hold
  release                   release every button and centre the stick
  stick X Y [frames]        left stick, -1..1 (Y negative = up); frames > 0 recentres
  trig L R [frames]         analog triggers 0..1
  wait N                    wait for N guest frames
  sleep S                   wall-clock seconds
  shot NAME                 native screenshot copied to --out/NAME.png
  read SYMBOL [COUNT]       print guest words at a map symbol
  until SYMBOL OP VALUE [TIMEOUT]   poll a guest word (OP: == != >= <=)
  pressuntil BTN SYMBOL OP VALUE [TIMEOUT]  press BTN until a guest word matches
  poke SYMBOL[+OFF] VALUE [BYTES]  write guest memory (test fixtures only)
  hmp COMMAND               raw XEMU monitor command (e.g. system_reset)
  p2 STEP                   apply a pad step to controller port 2
  off                       disable the remote pad (real controller resumes)
  keep                      leave the remote pads on when this run ends

On a hardware console every run ends by turning both remote pads off, because
a remote pad left on locks out the real controllers. Pass `keep` to carry held
buttons into a later run.

With --xbox HOST (or XBOX_HOST set) the same steps drive a hardware console
through its debug monitor (XBDM): reads use getmem2, writes setmem, and shot
copies the scanned-out frame. Launch the title first with the XDK's xbreboot.
"""
import argparse
import ctypes
import json
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess
import sys
import time

MAGIC = 0x5242504A
BUTTONS = dict(A=0, B=1, X=2, Y=3, BACK=4, START=6, LS=7, RS=8, WHITE=9,
               LB=9, BLACK=10, RB=10, UP=11, DOWN=12, LEFT=13, RIGHT=14)
REPO = Path(__file__).resolve().parents[2]


class Monitor:
    def __init__(self, port):
        self.sock = socket.create_connection(('127.0.0.1', port), timeout=5)
        self.sock.settimeout(5)
        self.response()

    def response(self):
        data = b''
        while not data.endswith(b'(qemu) '):
            part = self.sock.recv(65536)
            if not part:
                raise RuntimeError('XEMU monitor closed')
            data += part
        return data.decode(errors='replace')

    def words(self, address, count=1):
        self.sock.sendall(f'x /{count}wx 0x{address:x}\n'.encode())
        values = []
        for line in self.response().splitlines():
            if re.match(r'^\s*[\da-fA-F]+:', line):
                values += [int(v, 16) for v in re.findall(r'0x([\da-fA-F]+)', line.split(':', 1)[1])]
        # Before the XBE is mapped (BIOS boot) the read fails.
        return values[:count] if len(values) >= count else [None] * count


class HostMemory:
    """Writes guest memory from outside the running emulator.

    The GDB stub can only write while the whole machine is stopped, and every
    stop cut the sound for ~90 ms. The monitor gives the host address of a
    guest page, so the write goes there while the game keeps running."""

    def __init__(self, monitor, pid):
        self.monitor = monitor
        self.kernel = ctypes.WinDLL('kernel32', use_last_error=True)
        self.kernel.OpenProcess.restype = ctypes.c_void_p
        # PROCESS_QUERY_LIMITED_INFORMATION | VM_WRITE | VM_OPERATION
        self.process = self.kernel.OpenProcess(0x1000 | 0x20 | 0x8, False, pid)
        if not self.process:
            raise OSError(ctypes.get_last_error(), 'cannot open the XEMU process')
        name = ctypes.create_unicode_buffer(1024)
        size = ctypes.c_uint32(len(name))
        if (not self.kernel.QueryFullProcessImageNameW(
                ctypes.c_void_p(self.process), 0, name, ctypes.byref(size))
                or Path(name.value).name.lower() != 'xemu.exe'):
            self.close()
            raise RuntimeError(f'process {pid} is not XEMU')
        self.pages = {}

    def ask(self, command, pattern):
        self.monitor.sock.sendall(f'{command}\n'.encode())
        reply = self.monitor.response()
        found = re.search(pattern, reply)
        if not found:
            raise RuntimeError(f'{command}: {reply.strip()}')
        return int(found[1], 16)

    def host(self, page):
        if page not in self.pages:
            physical = self.ask(f'gva2gpa 0x{page:x}', r'gpa:\s*(?:0x)?([\da-fA-F]+)')
            self.pages[page] = self.ask(f'gpa2hva 0x{physical:x}', r' is (?:0x)?([\da-fA-F]+)')
        return self.pages[page]

    def write(self, address, data):
        while data:
            part = data[:0x1000 - (address & 0xfff)]
            done = ctypes.c_size_t()
            if (not self.kernel.WriteProcessMemory(
                    ctypes.c_void_p(self.process),
                    ctypes.c_void_p(self.host(address & ~0xfff) + (address & 0xfff)),
                    part, ctypes.c_size_t(len(part)), ctypes.byref(done))
                    or done.value != len(part)):
                raise OSError(ctypes.get_last_error(), f'write to 0x{address:x} failed')
            address += len(part)
            data = data[len(part):]

    def close(self):
        if self.process:
            self.kernel.CloseHandle(ctypes.c_void_p(self.process))
            self.process = None


class Console:
    """Hardware backend: the same reads/writes over the console's debug
    monitor (XBDM, tools/xbdm.py). Selected with --xbox HOST or XBOX_HOST.
    Plays both the Monitor (words) and Gdb (write) roles."""

    def __init__(self, host):
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        import xbdm
        self.xbdm = xbdm
        self.conn = xbdm.Xbdm(host)

    def words(self, address, count=1):
        try:
            data = self.xbdm.read_memory(self.conn, address, 4 * count)
        except RuntimeError:
            return [None] * count
        return [int.from_bytes(data[i:i + 4], 'little') for i in range(0, 4 * count, 4)]

    def write(self, address, data):
        status = self.conn.send(f'setmem addr=0x{address:x} data={data.hex()}')
        if not status.startswith('200'):
            raise RuntimeError(f'setmem 0x{address:x}: {status}')

    def shot(self, path, size=(720, 480)):
        self.xbdm.screenshot(self.conn, str(path), size[0], size[1])
        return path

    def close(self):
        self.conn.close()


class Session:
    def __init__(self, args):
        self.args = args
        self.symbols = {}
        for match in re.finditer(r'(?m)^\s+\d{4}:[\da-fA-F]+\s+_(\w+)\s+([\da-fA-F]{8,16})\b',
                                 args.map.read_text()):
            self.symbols.setdefault(match[1], int(match[2], 16))
        if args.xbox:
            self.monitor = self.memory = Console(args.xbox)
        else:
            self.monitor = Monitor(args.port)
            self.memory = HostMemory(self.monitor, args.pid)
        self.pad = self.symbol('jpb_XboxRemotePad')
        self.player = 0
        self.state = [dict(buttons=0, stick=(0, 0), triggers=(0, 0)) for _ in range(2)]
        if not args.xbox:
            config = (REPO / 'xbox/build/xemu/xemu.toml').read_text()
            self.capture_dir = Path(re.search(r"(?m)^screenshot_dir\s*=\s*['\"]([^'\"]+)", config)[1])

    def symbol(self, name):
        name, _, offset = name.partition('+')
        if offset:
            return self.symbol(name) + int(offset, 0)
        if re.fullmatch(r'0x[\da-fA-F]+', name):
            return int(name, 16)
        if name not in self.symbols:
            raise KeyError(f'{name} is not in {self.args.map}')
        return self.symbols[name]

    def frame(self):
        return self.monitor.words(self.symbol('jpb_XboxSmokeFrame'))[0]

    # Steps act on the current player's record (prefix a step with p2).
    buttons = property(lambda self: self.state[self.player]['buttons'],
                       lambda self, v: self.state[self.player].__setitem__('buttons', v))
    stick = property(lambda self: self.state[self.player]['stick'],
                     lambda self, v: self.state[self.player].__setitem__('stick', v))
    triggers = property(lambda self: self.state[self.player]['triggers'],
                        lambda self, v: self.state[self.player].__setitem__('triggers', v))

    keep = False

    def hand_back(self):
        """Turns both remote pads off so the real controllers work again."""
        saved = self.player
        for self.player in range(len(self.state)):
            self.buttons, self.stick, self.triggers = 0, (0, 0), (0, 0)
            self.publish(0)
        self.player = saved

    def publish(self, magic=MAGIC):
        x, y = (int(max(-1, min(1, v)) * 32767) & 0xffff for v in self.stick)
        lt, rt = (int(max(0, min(1, v)) * 255) for v in self.triggers)
        record = [magic, self.buttons, x | (y << 16), lt | (rt << 16)]
        self.memory.write(self.pad + 16 * self.player,
                       b''.join(v.to_bytes(4, 'little') for v in record))

    def wait(self, frames):
        start = self.frame()
        # The frame counter pauses while films play and levels load/unload;
        # on hardware (HDD reads, full-length films) that takes far longer.
        deadline = time.monotonic() + max(120 if self.args.xbox else 10, frames / 5)
        while start is None:
            time.sleep(0.25)
            start = self.frame()
        while ((self.frame() or start) - start) & 0xffffffff < frames:
            if time.monotonic() > deadline:
                raise TimeoutError(f'guest did not advance {frames} frames (stuck at {self.frame()})')
            time.sleep(0.02)

    def mask(self, names):
        value = 0
        for name in names.upper().split(','):
            value |= 1 << BUTTONS[name]
        return value

    def video_size(self):
        """The title's video mode (main.c jpb_XboxVideoSize), else
        XBOX_SHOT_SIZE (e.g. 1280x720), else 720x480."""
        try:
            width, height = self.monitor.words(self.symbol('jpb_XboxVideoSize'), 2)
            if width and height:
                return width, height
        except Exception:  # noqa: BLE001 - older builds lack the symbol
            pass
        size = os.environ.get('XBOX_SHOT_SIZE', '720x480').lower().split('x')
        return int(size[0]), int(size[1])

    def shot(self, name):
        if self.args.xbox:
            self.args.out.mkdir(parents=True, exist_ok=True)
            return self.memory.shot(self.args.out / f'{name}.png', self.video_size())
        for attempt in range(3):
            result = subprocess.run([sys.executable, str(self.args.helper), '--pid', str(self.args.pid),
                                     '--xemu-exe', str(self.args.exe), '--screenshot-dir',
                                     str(self.capture_dir), '--timeout', '8'],
                                    capture_output=True, text=True)
            if result.returncode == 0:
                capture = json.loads(result.stdout.strip())
                if capture.get('ok'):
                    self.args.out.mkdir(parents=True, exist_ok=True)
                    saved = self.args.out / f'{name}.png'
                    shutil.move(capture['path'], saved)
                    return saved
            time.sleep(1)
        raise RuntimeError(f'screenshot failed: {result.stdout} {result.stderr}')

    def step(self, text):
        self.player = 0
        if text.lower().startswith('p2 '):
            self.player = 1
            text = text[3:]
        words = text.split()
        op = words[0].lower()
        if op == 'press':
            self.buttons = self.mask(words[1])
            self.publish()
            self.wait(int(words[2]) if len(words) > 2 else 4)
            self.buttons = 0
            self.publish()
            self.wait(2)
        elif op == 'hold':
            self.buttons = self.mask(words[1])
            self.publish()
        elif op == 'release':
            self.buttons, self.stick, self.triggers = 0, (0, 0), (0, 0)
            self.publish()
        elif op == 'stick':
            self.stick = (float(words[1]), float(words[2]))
            self.publish()
            if len(words) > 3:
                self.wait(int(words[3]))
                self.stick = (0, 0)
                self.publish()
        elif op == 'trig':
            self.triggers = (float(words[1]), float(words[2]))
            self.publish()
            if len(words) > 3:
                self.wait(int(words[3]))
                self.triggers = (0, 0)
                self.publish()
        elif op == 'wait':
            self.wait(int(words[1]))
        elif op == 'sleep':
            time.sleep(float(words[1]))
        elif op == 'shot':
            return str(self.shot(words[1]))
        elif op == 'read':
            count = int(words[2]) if len(words) > 2 else 1
            return [f'0x{v:08x}' for v in self.monitor.words(self.symbol(words[1]), count)]
        elif op == 'until':
            address = self.symbol(words[1])
            target = int(words[3], 0)
            timeout = float(words[4]) if len(words) > 4 else 60
            test = {'==': lambda v: v == target, '!=': lambda v: v != target,
                    '>=': lambda v: v >= target, '<=': lambda v: v <= target}[words[2]]
            deadline = time.monotonic() + timeout
            while True:
                value = self.monitor.words(address)[0]
                if value is not None and test(value):
                    return f'0x{value:08x}'
                if time.monotonic() > deadline:
                    raise TimeoutError(f'{words[1]} = {value} after {timeout}s')
                time.sleep(0.1)
        elif op == 'pressuntil':
            # pressuntil BUTTON SYMBOL OP VALUE [TIMEOUT]: press every ~1.5 s
            address = self.symbol(words[2])
            target = int(words[4], 0)
            test = {'==': lambda v: v == target, '!=': lambda v: v != target,
                    '>=': lambda v: v >= target, '<=': lambda v: v <= target}[words[3]]
            deadline = time.monotonic() + (float(words[5]) if len(words) > 5 else 60)
            while True:
                value = self.monitor.words(address)[0]
                if value is not None and test(value):
                    return f'0x{value:08x}'
                if time.monotonic() > deadline:
                    raise TimeoutError(f'{words[2]} = {value}')
                self.buttons = self.mask(words[1])
                self.publish()
                time.sleep(0.15)
                self.buttons = 0
                self.publish()
                time.sleep(1.5)
        elif op == 'poke':
            # poke SYMBOL[+OFFSET] VALUE [BYTES]: test-only guest memory write
            address = self.symbol(words[1])
            size = int(words[3]) if len(words) > 3 else 4
            self.memory.write(address, (int(words[2], 0) & ((1 << (8 * size)) - 1)).to_bytes(size, 'little'))
        elif op == 'hmp':
            if self.args.xbox:
                raise ValueError('hmp is XEMU only')
            self.monitor.sock.sendall((text.split(None, 1)[1] + "\n").encode())
            return self.monitor.response().strip()
        elif op == 'off':
            self.buttons, self.stick, self.triggers = 0, (0, 0), (0, 0)
            self.publish(0)
        elif op == 'keep':
            self.keep = True
        else:
            raise ValueError(f'unknown step: {text}')
        return None


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--pid', type=int, help='XEMU process (default: build/xemu/pid.txt)')
    p.add_argument('--port', type=int, default=9247)
    p.add_argument('--map', type=Path, default=REPO / 'xbox/build/OpenJPB.map')
    p.add_argument('--out', type=Path, default=REPO / 'xbox/test-artifacts/pad')
    p.add_argument('--helper', type=Path,
                   default=Path(__file__).resolve().with_name('xemu_native_screenshot.py'))
    p.add_argument('--exe', type=Path, default=Path('C:/Games/Emulators/Xemu/xemu.exe'))
    p.add_argument('--xbox', default=os.environ.get('XBOX_HOST'),
                   help='drive a hardware console over XBDM at this address instead of XEMU '
                        '(default: XBOX_HOST)')
    p.add_argument('steps', nargs='+')
    args = p.parse_args()
    if args.pid is None and not args.xbox:
        args.pid = int((REPO / 'xbox/build/xemu/pid.txt').read_text().strip())
    session = Session(args)
    try:
        for step in args.steps:
            result = session.step(step)
            print(json.dumps(dict(step=step, frame=session.frame(), result=result)), flush=True)
    finally:
        try:
            if args.xbox and not session.keep:
                session.hand_back()
        finally:
            session.memory.close()


if __name__ == '__main__':
    main()
