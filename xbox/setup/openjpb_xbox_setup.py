"""OpenJPB Xbox Setup: build the Xbox game folder from the player's own PC game.

Runs the staging tools in xbox/tools in the order xbox/README.md gives and
adds default.xbe last. The PC game is only read. tools/package_release.py
freezes this file with PyInstaller; the frozen program runs the bundled tool
scripts by starting itself with the script as its first argument, so the tools
need no installed Python.

    openjpb_xbox_setup.py                         window
    openjpb_xbox_setup.py --game DIR --output DIR [--no-mods]    no window
"""
import os
from pathlib import Path
import queue
import runpy
import shutil
import subprocess
import sys
import tempfile
import threading

FROZEN = getattr(sys, 'frozen', False)
HERE = Path(sys.executable if FROZEN else __file__).resolve().parent
REPO = Path(sys._MEIPASS) if FROZEN else HERE.parents[1]
TOOLS = REPO / 'xbox' / 'tools'
XBE = HERE / 'default.xbe' if FROZEN else REPO / 'xbox/build/release/default.xbe'
EXPORTER = (REPO / 'jpb_xbox_export_level.exe' if FROZEN
            else REPO / 'build/Release/jpb_xbox_export_level.exe')
NO_WINDOW = getattr(subprocess, 'CREATE_NO_WINDOW', 0)
NEEDED_BYTES = 1300 * 1024 * 1024
REQUIRED = ('res/MODEL/tga', 'res/level/jpx', 'res/sound', 'res/front',
            'res/movies/1080/flipped/English1920Vertical_converted.ogg')


def run_tool_script():
    """Child process: run one bundled tool script as if by python.exe."""
    original = subprocess.Popen.__init__

    def quiet(self, *args, **kwargs):
        kwargs['creationflags'] = kwargs.get('creationflags', 0) | NO_WINDOW
        original(self, *args, **kwargs)

    subprocess.Popen.__init__ = quiet
    sys.argv = sys.argv[1:]
    sys.path.insert(0, str(Path(sys.argv[0]).resolve().parent))
    runpy.run_path(sys.argv[0], run_name='__main__')


def is_game(folder):
    return all((folder / path).exists() for path in REQUIRED)


def find_game():
    """The installed GOG or Steam copy, or None."""
    import re
    import winreg
    places = []

    def registry(key, value):
        for view in (winreg.KEY_WOW64_32KEY, winreg.KEY_WOW64_64KEY):
            try:
                with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, key, 0,
                                    winreg.KEY_READ | view) as handle:
                    return Path(winreg.QueryValueEx(handle, value)[0])
            except OSError:
                pass
        return None

    gog = registry(r'SOFTWARE\GOG.com\Games\2099316746', 'path')
    if gog:
        places.append(gog)
    steam = registry(r'SOFTWARE\Valve\Steam', 'InstallPath')
    if steam:
        libraries = [steam]
        try:
            text = (steam / 'steamapps/libraryfolders.vdf').read_text(encoding='utf-8')
            libraries += [Path(p.replace('\\\\', '\\'))
                          for p in re.findall(r'"path"\s+"([^"]+)"', text)]
        except OSError:
            pass
        for library in libraries:
            places += (library / 'steamapps/common').glob('*Jedi Power Battles*')
    return next((place for place in places if is_game(place)), None)


def has_mods(game):
    return any((game / 'mods').glob('*/mod.json'))


def problem(game, output):
    """Why these folders cannot be used, or None."""
    if not is_game(game):
        return ('That is not a complete copy of the PC game. Choose the folder that '
                'holds game.exe and the "res" folder.')
    if not XBE.is_file():
        return 'default.xbe is missing. Keep every extracted file together.'
    game, output = game.resolve(), output.resolve()
    if game == output or game in output.parents or output in game.parents:
        return 'Choose an Xbox folder outside the PC game folder.'
    if output.exists() and (not output.is_dir() or any(output.iterdir())):
        return 'The Xbox folder must be new or empty.'
    parent = next(p for p in (output, *output.parents) if p.exists())
    if shutil.disk_usage(parent).free < NEEDED_BYTES:
        return 'That drive needs about 1.3 GB free.'
    return None


def build(game, output, mods, log):
    """Create the Xbox folder. log(text) receives progress lines."""
    output.mkdir(parents=True, exist_ok=True)
    environment = dict(os.environ, PYTHONUNBUFFERED='1', PYTHONIOENCODING='utf-8',
                       PATH=str(REPO) + os.pathsep + os.environ['PATH'])
    with tempfile.TemporaryDirectory(prefix='openjpb-setup-') as scratch:
        scratch = Path(scratch)
        manifest = scratch / 'assets.json'
        res = output / 'res'
        steps = [
            ('Converting textures, sounds and models', 'stage_assets.py',
             ['--game-root', game, '--destination', output, '--manifest', manifest,
              '--ui-selection', REPO / 'xbox/ui-texture-quality.json']),
            ('Sharpening selected textures', 'upgrade_textures.py',
             ['--game-root', game, '--destination', output, '--manifest', manifest,
              '--selection', REPO / 'xbox/texture-quality.json']),
            ('Recording artwork sizes', 'write_image_sizes.py',
             ['--manifest', manifest, '--staged', output]),
            ('Shrinking spare texture copies', 'shrink_cpu_textures.py',
             ['--staged', output, '--manifest', manifest]),
            ('Building level geometry', 'build_levels.py',
             ['--game-root', game, '--staged', output, '--exporter', EXPORTER,
              '--work', scratch / 'levels']),
            ('Converting movies', 'stage_movies.py',
             ['--game-root', game, '--destination', output, '--set', 'all',
              '--manifest', scratch / 'movies.json']),
        ]
        if mods and has_mods(game):
            steps.append(('Converting character mods', 'stage_mods.py',
                          ['--mods', game / 'mods', '--game-root', game,
                           '--destination', output / 'mods',
                           '--ui-selection', REPO / 'xbox/ui-texture-quality.json']))
        for number, (title, script, arguments) in enumerate(steps, 1):
            log(f'Step {number} of {len(steps)}: {title}...')
            process = subprocess.Popen(
                [sys.executable, str(TOOLS / script), *map(str, arguments)],
                stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT, text=True, encoding='utf-8',
                errors='replace', env=environment, cwd=scratch,
                creationflags=NO_WINDOW)
            tail = []
            for line in process.stdout:
                tail = (tail + [line.rstrip()])[-15:]
                if line.startswith('progress '):
                    log('    ' + line[9:].rstrip())
            if process.wait() != 0:
                raise RuntimeError(f'{title} failed:\n' + '\n'.join(tail))
        if not (res / 'xbox-image-sizes.txt').is_file():
            raise RuntimeError('The converted game folder is incomplete.')
        # Last, so an interrupted folder cannot be mistaken for a finished one.
        shutil.copyfile(XBE, output / 'default.xbe')
    log(f'Finished. Copy this whole folder to your Xbox:\n{output}')


def window():
    import tkinter as tk
    from tkinter import filedialog, messagebox, ttk
    root = tk.Tk()
    root.title('OpenJPB Xbox Setup')
    if FROZEN:
        root.iconbitmap(default=sys.executable)
    root.minsize(620, 420)
    frame = ttk.Frame(root, padding=14)
    frame.pack(fill='both', expand=True)
    frame.columnconfigure(0, weight=1)
    frame.rowconfigure(6, weight=1)
    found = find_game()
    game = tk.StringVar(value=str(found or ''))
    output = tk.StringVar(value=str(Path.home() / 'Desktop' / 'Star Wars Jedi Power Battles'))
    mods = tk.BooleanVar(value=True)
    controls = []

    def folder_row(row, label, variable):
        ttk.Label(frame, text=label).grid(row=row, column=0, columnspan=2, sticky='w')
        entry = ttk.Entry(frame, textvariable=variable)
        entry.grid(row=row + 1, column=0, sticky='ew', pady=(2, 10))

        def browse():
            chosen = filedialog.askdirectory(initialdir=variable.get() or None)
            if chosen:
                variable.set(str(Path(chosen)))
        button = ttk.Button(frame, text='Browse...', command=browse)
        button.grid(row=row + 1, column=1, padx=(8, 0), pady=(2, 10))
        controls.extend((entry, button))

    folder_row(0, 'Your PC game folder (Steam or GOG):', game)
    folder_row(2, 'Xbox folder to create (new or empty):', output)
    check = ttk.Checkbutton(frame, text='Include character mods installed in the PC game',
                            variable=mods)
    check.grid(row=4, column=0, columnspan=2, sticky='w')
    start = ttk.Button(frame, text='Create Xbox folder')
    start.grid(row=5, column=0, columnspan=2, pady=10)
    text = tk.Text(frame, height=10, state='disabled', wrap='word')
    text.grid(row=6, column=0, columnspan=2, sticky='nsew')
    controls.extend((check, start))
    messages = queue.Queue()
    busy = [False]

    def show(line):
        text.configure(state='normal')
        text.insert('end', line + '\n')
        text.configure(state='disabled')
        text.see('end')

    def work(source, target, with_mods):
        try:
            build(source, target, with_mods, lambda line: messages.put(('log', line)))
            messages.put(('done', None))
        except Exception as error:  # Shown to the player whatever it was.
            messages.put(('failed', str(error)))

    def begin():
        source, target = Path(game.get().strip()), Path(output.get().strip())
        if not game.get().strip() or not output.get().strip():
            messagebox.showerror(root.title(), 'Choose both folders first.')
            return
        reason = problem(source, target)
        if reason:
            messagebox.showerror(root.title(), reason)
            return
        busy[0] = True
        for control in controls:
            control.state(['disabled'])
        threading.Thread(target=work, args=(source, target, mods.get()), daemon=True).start()

    def poll():
        while not messages.empty():
            kind, value = messages.get()
            if kind == 'log':
                show(value)
                continue
            busy[0] = False
            for control in controls:
                control.state(['!disabled'])
            if kind == 'done':
                messagebox.showinfo(root.title(), 'The Xbox folder is ready.')
            else:
                show(value + '\nThe Xbox folder is not finished. Delete it before trying again.')
                messagebox.showerror(root.title(), 'Setup stopped. The details are in the window.')
        root.after(150, poll)

    def close():
        if not busy[0] or messagebox.askyesno(
                root.title(), 'Setup is still working. Stop and close?'):
            root.destroy()

    start.configure(command=begin)
    root.protocol('WM_DELETE_WINDOW', close)
    poll()
    root.mainloop()


def main():
    if len(sys.argv) > 1 and sys.argv[1].endswith('.py'):
        run_tool_script()
        return 0
    if len(sys.argv) == 1:
        window()
        return 0
    import argparse
    parser = argparse.ArgumentParser(description='Build the OpenJPB Xbox folder.')
    parser.add_argument('--game', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--no-mods', action='store_true')
    args = parser.parse_args()
    reason = problem(args.game, args.output)
    if reason:
        print(reason)
        return 1
    try:
        build(args.game.resolve(), args.output.resolve(), not args.no_mods,
              lambda line: print(line, flush=True))
    except RuntimeError as error:
        print(error)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
