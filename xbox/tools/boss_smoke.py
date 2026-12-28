"""Fight each boss in XEMU (test only).

For every boss of the PC boss smoke (tools/smoke_bosses.ps1) this boots the
Xbox build straight into the level with the player at the PC spawn point and
the boss placement activated (xbox-boss.txt), keeps player one alive, walks
toward the boss and attacks through the remote pad, and records the boss's
energy over time with screenshots. Results go to --out/<boss>/ and
--out/bosses.json.
"""
import argparse
import json
import math
from pathlib import Path
import subprocess
import sys
import time

REPO = Path(__file__).resolve().parents[2]
PAD = REPO / 'xbox/tools/xemu_pad.py'
ACTIVE = REPO / 'xbox/test-config/active'

# Name, level, spawn, placement: the PC boss smoke matrix.
BOSSES = [
    ('fed-droid-fighter', 'fed', (-22656, 5376, -9856), 128),
    ('marsh-mtt', 'marsh', (21287, 4416, -12416), 78),
    ('theed-tank', 'theed', (-3200, 3328, -20007), 53),
    ('tato-maul', 'tato', (-20467, 9984, 12173), 92),
    ('core-maul', 'core', (31284, 2560, -17242), 11),
    ('corus1-thug', 'corus1', (-29056, 10752, -19968), 153),
    ('mini2-kadu', 'mini2', (21504, 4608, 24320), 0),
    ('mini3-boss-nass', 'mini3', (12800, 13824, -14093), 4),
]

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('names', nargs='*', help='boss names (default: all)')
p.add_argument('--out', type=Path, default=REPO / 'xbox/test-artifacts/pad/bosses')
p.add_argument('--rounds', type=int, default=60)
p.add_argument('--finish', action='store_true',
               help='after the fight rounds, set the boss to 1 energy and finish it')
p.add_argument('--hit', action='store_true',
               help='with --finish: kill through one real hit at 1 energy (death reaction and level scripts)')
p.add_argument('--counter', nargs=2, type=int, metavar=('INDEX', 'VALUE'),
               help='after the fight rounds, set one boss script counter and watch the scripted ending '
                    '(tato-maul: 0 9 skips to his last round)')
p.add_argument('--drain', type=int, default=0, metavar='STEP',
               help='each fight round, lower the boss energy by STEP (never below 1) so its own '
                    'health-threshold scripts run; --finish --hit then lands the last hit')
p.add_argument('--watch', type=int, default=0, metavar='STEPS',
               help='after the ending, trace the boss script and level flags for STEPS x 50 frames')
p.add_argument('--attack', default='Y,Y,B', help='attack button(s), comma separated (Y and B attack; X uses an item)')
a = p.parse_args()


def pad(out, *steps):
    result = subprocess.run([sys.executable, str(PAD), '--out', str(out), *steps],
                            capture_output=True, text=True, cwd=REPO)
    if result.returncode:
        raise RuntimeError((result.stderr or 'pad failed').strip().splitlines()[-1])
    return [json.loads(l) for l in result.stdout.splitlines() if l.startswith('{')]


def words(out, symbol, count, signed=False, as_float=False):
    import struct
    values = [int(v, 16) for v in pad(out, f'read {symbol} {count}')[0]['result']]
    if as_float:
        return [struct.unpack('<f', struct.pack('<I', v))[0] for v in values]
    if signed:
        return [v - (1 << 32) if v & 0x80000000 else v for v in values]
    return values


def boot(level, spawn, placement):
    ACTIVE.mkdir(parents=True, exist_ok=True)
    (ACTIVE / 'xbox-skip-frontend.txt').write_text('1')
    (ACTIVE / 'xbox-start-level.txt').write_text(level)
    (ACTIVE / 'xbox-boss.txt').write_text(f'{spawn[0]} {spawn[1]} {spawn[2]} {placement}\n')
    subprocess.run(['powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File',
                    str(REPO / 'xbox/tools/boot_xemu.ps1')],
                   stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                   stderr=subprocess.DEVNULL, check=True)
    time.sleep(15)  # XEMU boots the BIOS before the guest map is readable.


def dismiss_briefing(out):
    """Smoke frames also count behind the level briefing, so press A until
    GameState drops its paused flag."""
    for _ in range(20):
        if not words(out, 'jpb_XboxGameDebug', 8)[3] & 0x02000000:
            return
        pad(out, 'press A 4', 'wait 20')
    raise RuntimeError('level briefing was not dismissed')


def stick_toward(player, boss, camera):
    """Camera-relative stick (x right, y negative = away from camera)."""
    fx, fz = player[0] - camera[0], player[2] - camera[2]
    length = math.hypot(fx, fz) or 1
    fx, fz = fx / length, fz / length
    rx, rz = fz, -fx
    dx, dz = boss[0] - player[0], boss[2] - player[2]
    distance = math.hypot(dx, dz) or 1
    dx, dz = dx / distance, dz / distance
    return dx * rx + dz * rz, -(dx * fx + dz * fz), distance


summary = []
chosen = [b for b in BOSSES if not a.names or b[0] in a.names]
for name, level, spawn, placement in chosen:
    out = a.out / name
    out.mkdir(parents=True, exist_ok=True)
    record = {'boss': name, 'level': level, 'placement': placement}
    try:
        boot(level, spawn, placement)
        pad(out, 'until jpb_XboxSessionStats >= 1 120',
            'pressuntil A jpb_XboxStartupPhase == 8 240',
            'pressuntil A jpb_XboxSmokeFrame >= 120 90')
        dismiss_briefing(out)
        pad(out, 'shot spawn')
        state = words(out, 'jpb_XboxBossTest', 8, signed=True)
        record['fixture'] = state[0]
        record['bossEnergyStart'] = state[2]
        record['bossSlot'] = state[4]
        pad(out, 'poke jpb_XboxBossKeepAlive 1')
        energies = [state[2]]
        attacks = a.attack.split(',')
        for round_index in range(a.rounds):
            state = words(out, 'jpb_XboxBossTest', 8, signed=True)
            world = words(out, 'jpb_XboxWorldDebug', 15, as_float=True)
            energies.append(state[2])
            if state[2] <= 0:
                break
            player, camera = world[0:3], world[12:15]
            boss = state[5:8]
            sx, sy, distance = stick_toward(player, boss, camera)
            steps = []
            if distance > 700:
                steps.append(f'stick {sx:.2f} {sy:.2f} 20')
            else:
                steps.append(f'stick {sx:.2f} {sy:.2f} 3')
                for button in attacks:
                    steps += [f'press {button} 4', 'wait 6']
            if round_index % 10 == 0:
                steps.append(f'shot fight{round_index:03d}')
            pad(out, *steps)
            if a.drain and state[2] > 1:
                pad(out, f'poke jpb_XboxBossSetEnergy {max(1, state[2] - a.drain)}')
        state = words(out, 'jpb_XboxBossTest', 8, signed=True)
        if a.finish and state[2] > 0:
            # Defeat path: set the boss's energy to zero (the scripted
            # attacks seldom land the last hit) and record what follows.
            pad(out, 'poke jpb_XboxBossHit 1' if a.hit else 'poke jpb_XboxBossSetEnergy 0', 'wait 2')
            state = words(out, 'jpb_XboxBossTest', 8, signed=True)
            record['defeated'] = state[2] <= 0
            for index in range(12):
                pad(out, 'wait 100', f'shot defeat{index}')
            record['sessionAfterDefeat'] = words(out, 'jpb_XboxSessionStats', 4)
            record['gameAfterDefeat'] = words(out, 'jpb_XboxGameDebug', 8, signed=True)
            # Level scripts end a story level by setting global flag 1
            # (abGlobalBits[0] bit 1, "flags set 1"); game_checkNextLevel then advances.
            record['globalBitsAfterDefeat'] = [f'{v:08x}' for v in words(out, 'abGlobalBits', 4)]
        if a.counter:
            # Scripted ending: skip the boss's own round counter ahead and
            # let its script play out (no forced damage).
            pad(out, f'poke jpb_XboxBossSetCounter+4 {a.counter[1]}',
                f'poke jpb_XboxBossSetCounter {a.counter[0]}', 'wait 2')
        if a.counter or a.watch:
            trace = []
            for index in range(a.watch or 24):
                attacks = [f'press {b} 4' for b in a.attack.split(',')]
                pad(out, 'wait 50', *attacks, f'shot script{index:02d}')
                ai = words(out, 'jpb_XboxBossAi', 7, signed=True)
                bits = words(out, 'abGlobalBits', 4)
                game = words(out, 'jpb_XboxGameDebug', 8, signed=True)
                energy = words(out, 'jpb_XboxBossTest', 8, signed=True)[2]
                trace.append({'script': ai[0], 'step': ai[1], 'counters': ai[2:], 'energy': energy,
                              'bits': f'{bits[0]:08x}', 'gameMode': game[0], 'levelExit': game[6]})
            record['scriptTrace'] = trace
            record['finishFlagSet'] = any(int(t['bits'], 16) & 2 for t in trace)
            record['leftPlay'] = any(t['gameMode'] != 6 for t in trace)
        pad(out, 'wait 60', 'shot end')
        record['bossEnergyEnd'] = state[2]
        record['bossEnergyMin'] = min(e for e in energies if e >= 0) if any(e >= 0 for e in energies) else None
        record['playerEnergyEnd'] = state[3]
        record['frameMs'] = words(out, 'jpb_XboxFrameMs', 1)[0]
        record['freePages'] = words(out, 'jpb_XboxFreePages', 1)[0]
        record['energyTrace'] = energies
    except Exception as error:  # Keep going: one boss failing must not hide the rest.
        record['error'] = str(error)
    print(json.dumps({k: v for k, v in record.items() if k != 'energyTrace'}), flush=True)
    summary.append(record)
for marker in ('xbox-skip-frontend.txt', 'xbox-start-level.txt', 'xbox-boss.txt'):
    (ACTIVE / marker).unlink(missing_ok=True)
a.out.mkdir(parents=True, exist_ok=True)
(a.out / 'bosses.json').write_text(json.dumps(summary, indent=2) + '\n')
