"""Long gameplay soak on a hardware console over XBDM (test only).

Start with the title already in gameplay (e.g. `xbdm.py boot` followed by
`xemu_pad.py "pressuntil A jpb_XboxSessionStats >= 1 300"`). For each level
the runner attacks in place on both pads (no movement) for --minutes, sampling frame
time, free memory, heap and texture caches every --sample seconds and a
screenshot every --shot-every samples, then completes the level through the
game's own nextLevel owner and confirms the results screen. It repeats for
--levels hand-offs. If the console stops answering or a different title is
running (gpu_fault.c reboots to the dashboard on a GPU fault), it pulls
F:\\OpenJPB\\OpenJPB-gpufault.txt (written beside the XBE) and stops.

Writes --out/soak.jsonl (one record per sample/event) and screenshots.
"""
import argparse
import json
import os
import random
import sys
import time
from pathlib import Path
from types import SimpleNamespace

TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
import xbdm  # noqa: E402
import xemu_pad  # noqa: E402

REPO = TOOLS.parents[1]

p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
p.add_argument('--host', default=os.environ.get('XBOX_HOST'))
p.add_argument('--levels', type=int, default=14, help='level hand-offs to run')
p.add_argument('--minutes', type=float, default=1, help='play time per level')
p.add_argument('--sample', type=float, default=20, help='seconds between samples')
p.add_argument('--shot-every', type=int, default=3, help='samples between screenshots')
p.add_argument('--seed', type=int, default=1)
p.add_argument('--first', type=int, default=1, help='resume at this hand-off (its level already loading)')
p.add_argument('--out', type=Path, default=REPO / 'xbox/test-artifacts/hw/soak')
a = p.parse_args()
if not a.host:
    sys.exit('no console address: pass --host or set XBOX_HOST')
a.out.mkdir(parents=True, exist_ok=True)
log = open(a.out / 'soak.jsonl', 'a')
rng = random.Random(a.seed)
started = time.time()


def emit(record):
    record['t'] = round(time.time() - started, 1)
    line = json.dumps(record)
    log.write(line + '\n')
    log.flush()
    print(line, flush=True)


def session():
    args = SimpleNamespace(map=REPO / 'xbox/build/OpenJPB.map', out=a.out, xbox=a.host,
                           port=None, gdb_port=None, pid=None)
    return xemu_pad.Session(args)


def title_running():
    try:
        x = xbdm.Xbdm(a.host, timeout=5)
        try:
            _, lines = x.command('xbeinfo running')
        finally:
            x.close()
        return 'openjpb' in ' '.join(lines).lower()
    except (OSError, RuntimeError):
        return False


def collect_fault():
    deadline = time.time() + 180
    while time.time() < deadline:
        try:
            x = xbdm.Xbdm(a.host, timeout=5)
            try:
                path = a.out / 'gpufault.txt'
                x.get('F:\\OpenJPB\\OpenJPB-gpufault.txt', str(path))
                return path.read_text(errors='replace')
            finally:
                x.close()
        except (OSError, RuntimeError) as error:
            last = str(error)
            time.sleep(5)
    return 'no fault report (%s)' % last


def words(s, name, count=1):
    values = s.monitor.words(s.symbol(name), count)
    return values if count > 1 else values[0]


def sample(s, level_index, n):
    record = dict(kind='sample', order=level_index, n=n,
                  level=words(s, 'jpb_XboxSessionStats+8'),
                  frame=words(s, 'jpb_XboxSmokeFrame'),
                  frame_ms=words(s, 'jpb_XboxFrameMs'),
                  free_pages=words(s, 'jpb_XboxFreePages'),
                  heap_kib=words(s, 'jpb_XboxHeapKiB', 4),
                  texture_cache_kib=words(s, 'jpb_XboxTextureCacheKiB', 5),
                  gpu_fault=words(s, 'jpb_XboxGpuFault', 2))
    if n % a.shot_every == 0:
        record['shot'] = str(s.shot(f'soak{level_index:02d}-{n:03d}'))
    emit(record)


def play(s, seconds):
    """Attacks in place on both pads, no movement. Walking separates the
    players: the game kills a player left off screen (playerOffScreenArrow,
    a few seconds) and a dead co-op player stays down until the survivor
    reaches a checkpoint, which the soak never does. Standing and attacking
    keeps both on screen and still clears nearby enemies."""
    end = time.time() + seconds
    while time.time() < end:
        pad = rng.choice(['', 'p2 '])
        s.step(pad + 'press ' + rng.choice(['Y', 'B', 'Y,B', 'B,B']))


def confirm_results(s, target, timeout=300):
    """Each player confirms their own results page in two-player games:
    press A on both pads until the next level starts."""
    deadline = time.time() + timeout
    while words(s, 'jpb_XboxSessionStats') < target:
        if time.time() > deadline:
            raise TimeoutError(f'next level ({target}) did not start')
        # hold/release, not press: the frame counter stops while levels
        # unload and load, and press waits on it.
        s.step('hold A'); s.step('p2 hold A')
        time.sleep(0.2)
        s.step('release'); s.step('p2 release')
        time.sleep(1.0)


def main():
    s = session()
    s.step('poke jpb_XboxBossKeepAlive 1')
    for index in range(a.first, a.levels + 1):
        try:
            s.step(f'until jpb_XboxSessionStats >= {index} 240')
            s.step('pressuntil A jpb_XboxStartupPhase == 8 300')
            # StartupPhase stays 8 from the previous level; the per-level
            # gameplay frame counter only runs once the intro panel is gone.
            s.step('pressuntil A jpb_XboxSmokeFrame >= 150 300')
            emit(dict(kind='level-start', order=index, level=words(s, 'jpb_XboxSessionStats+8')))
            samples = max(1, int(a.minutes * 60 / a.sample))
            for n in range(samples):
                play(s, a.sample)
                s.step('release'); s.step('p2 release')
                sample(s, index, n)
            if index < a.levels:
                s.step('poke nextLevel 2 1')
                s.step(f'until jpb_XboxSessionStats+4 >= {index} 120')
                confirm_results(s, index + 1)
        except Exception as error:  # noqa: BLE001 - report every failure
            try:
                s.monitor.close()
            except Exception:  # noqa: BLE001
                pass
            if title_running():
                emit(dict(kind='error', order=index, error=f'{type(error).__name__}: {error}',
                          shot=str(session().shot(f'error{index:02d}'))))
            else:
                emit(dict(kind='title-lost', order=index, error=f'{type(error).__name__}: {error}',
                          fault_report=collect_fault()))
            return 1
    emit(dict(kind='done', minutes=round((time.time() - started) / 60, 1)))
    return 0


def hand_back():
    """A remote pad left on locks out the real controllers."""
    try:
        s = session()
        try:
            s.hand_back()
        finally:
            s.monitor.close()
    except Exception as error:  # noqa: BLE001
        print(f'could not turn the remote pads off: {error}', file=sys.stderr)


if __name__ == '__main__':
    try:
        sys.exit(main())
    finally:
        if title_running():
            hand_back()
