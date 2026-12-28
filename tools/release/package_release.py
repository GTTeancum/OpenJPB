"""Build the release downloads into out/release-<version>/.

    python tools/release/package_release.py --version 0.9.5 --ffmpeg DIR

Build OpenJPB.exe, jpb_xbox_export_level.exe and default.xbe first (see
README.md and xbox/README.md). --ffmpeg is an extracted FFmpeg build (bin/ffmpeg.exe, LICENSE, README.txt).
Needs PyInstaller and the staging tools' Python packages. The packages hold no
original game data; check_clean() refuses anything outside the expected list.
"""
import argparse
import hashlib
from importlib import metadata
from pathlib import Path
import re
import shutil
import subprocess
import sys
import zipfile

REPO = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
TOOL_SCRIPTS = ['bc1', 'build_levels', 'index_level', 'shrink_cpu_textures',
                'stage_assets', 'stage_mods', 'stage_movies', 'tile_bc1_level',
                'upgrade_textures', 'write_image_sizes', 'xbox_formats']
p = argparse.ArgumentParser(description=__doc__,
                            formatter_class=argparse.RawDescriptionHelpFormatter)
p.add_argument('--version', required=True)
p.add_argument('--ffmpeg', type=Path, required=True)
p.add_argument('--nxdk', type=Path, default=Path('C:/nxdk'))
a = p.parse_args()
out = REPO / 'out' / f'release-{a.version}'
work = REPO / 'out' / 'release-work'
shutil.rmtree(work, ignore_errors=True)
work.mkdir(parents=True)
out.mkdir(parents=True, exist_ok=True)

exe = REPO / 'build/Release/OpenJPB.exe'
xbe = REPO / 'xbox/build/release/default.xbe'
exporter = REPO / 'build/Release/jpb_xbox_export_level.exe'
home = Path.home().name.encode()
for binary in (exe, xbe, exporter):
    if re.search(rb'(?i)users[\\/]' + re.escape(home), binary.read_bytes()):
        sys.exit(f'{binary} contains the builder\'s home folder')


def text(target, body):
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_bytes(body.replace('\r\n', '\n').replace('\n', '\r\n').encode('utf-8'))


def read(path):
    return Path(path).read_text(encoding='utf-8', errors='replace')


def tail(path, marker):
    body = read(path)
    return body[body.rindex(marker):].rstrip().removesuffix('*/')


def licences(folder, xbox):
    video = REPO / 'xbox/third_party/jpb-video'
    items = {
        'libogg.txt': read(video / 'ogg/COPYING'),
        'libvorbis.txt': read(video / 'vorbis/COPYING'),
        'libtheora.txt': read(video / 'theora/COPYING') + '\n' + read(video / 'theora/LICENSE'),
        'stb_truetype.txt': tail(REPO / 'third_party/stb/stb_truetype.h',
                                 'This software is available under 2 licenses'),
        'ufbx.txt': read(HERE / 'ufbx-LICENSE.txt'),
    }
    if xbox:
        lib = a.nxdk / 'lib'
        items.update({
            'nxdk-MIT.txt': read(a.nxdk / 'LICENSES/MIT.txt'),
            'nxdk-Apache-2.0.txt': read(a.nxdk / 'LICENSES/Apache-2.0.txt'),
            'nxdk-NCSA.txt': read(a.nxdk / 'LICENSES/NCSA.txt'),
            'nxdk-audio-MIT.txt': read(REPO / 'xbox/licenses/nxdk-audio-MIT.txt'),
            'pdclib-CC0.txt': read(lib / 'pdclib/COPYING.CC0'),
            'libcxx.txt': read(lib / 'libcxx/LICENSE.TXT'),
            'SDL2.txt': read(lib / 'sdl/SDL2/COPYING.txt'),
            'SDL2_image.txt': read(lib / 'sdl/SDL2_image/COPYING.txt'),
            'SDL_ttf.txt': read(lib / 'sdl/SDL_ttf/COPYING.txt'),
            'FreeType.txt': read(lib / 'sdl/SDL_ttf/external/freetype-2.4.12/docs/FTL.TXT'),
            'libjpeg-turbo.txt': read(lib / 'libjpeg/libjpeg-turbo/LICENSE.md'),
            'libpng.txt': read(lib / 'libpng/libpng/LICENSE'),
            'zlib.txt': read(lib / 'zlib/zlib/LICENSE'),
            'Python.txt': read(Path(sys.base_prefix) / 'LICENSE.txt'),
            'FFmpeg.txt': ('ffmpeg.exe is an unmodified separate program, used only to convert '
                           'the movies.\nIts build notes, with the source code address, '
                           'come first; the licence follows.\n\n' +
                           read(a.ffmpeg / 'README.txt') + '\n\n' + read(a.ffmpeg / 'LICENSE')),
        })
        for name in ('numpy', 'scipy', 'pillow', 'soundfile', 'cffi'):
            found = [f for f in metadata.files(name) if 'dist-info' in str(f) and
                     f.name.upper().startswith('LICENSE')]
            items[f'{name}.txt'] = '\n'.join(read(f.locate()) for f in found)
        import _soundfile_data
        items['libsndfile.txt'] = read(Path(_soundfile_data.__path__[0]) / 'COPYING')
    for name, body in items.items():
        if len(body) < 200:
            sys.exit(f'Licence text missing: {name}')
        text(folder / 'licenses' / name, body)


def check_clean(folder, allowed):
    """Refuse anything that is not on the expected list."""
    for file in folder.rglob('*'):
        rel = file.relative_to(folder).as_posix()
        if file.is_file() and not any(re.fullmatch(rule, rel) for rule in allowed):
            sys.exit(f'Unexpected file in the package: {rel}')


def pack(folder, name):
    target = out / name
    with zipfile.ZipFile(target, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        for file in sorted(folder.rglob('*')):
            if file.is_file():
                archive.write(file, file.relative_to(folder.parent))
    with zipfile.ZipFile(target) as archive:
        if archive.testzip() is not None:
            sys.exit(f'{name} is damaged')
    print(f'{target}  {target.stat().st_size / 1048576:.1f} MiB')


# Windows
pc = work / f'OpenJPB-{a.version}-Windows'
pc.mkdir()
shutil.copy2(exe, pc / 'OpenJPB.exe')
text(pc / 'README.txt', read(HERE / 'README-Windows.txt').replace('{version}', a.version))
text(pc / 'NOTICE.txt', read(REPO / 'NOTICE.md'))
licences(pc, False)
check_clean(pc, [r'OpenJPB\.exe', r'README\.txt', r'NOTICE\.txt', r'licenses/[^/]+\.txt'])
pack(pc, f'OpenJPB-{a.version}-Windows.zip')

# Xbox: the setup program, its converter tools and default.xbe
xbox = work / f'OpenJPB-{a.version}-Xbox'
command = [sys.executable, '-m', 'PyInstaller', '--noconfirm', '--clean', '--windowed',
           '--name', 'OpenJPB Xbox Setup', '--contents-directory', 'setup-files',
           '--icon', str(REPO / 'src/port/jpb_pc_game.ico'),
           '--distpath', str(work / 'dist'), '--workpath', str(work / 'pyi'),
           '--specpath', str(work)]
for module in ('numpy', 'PIL.Image', 'soundfile', 'scipy.ndimage', 'scipy.signal'):
    command += ['--hidden-import', module]
for module in ('matplotlib', 'pandas', 'IPython', 'pytest', 'PyQt5', 'PySide6', 'torch'):
    command += ['--exclude-module', module]
for script in TOOL_SCRIPTS:
    command += ['--add-data', f'{REPO / "xbox/tools" / (script + ".py")};xbox/tools']
for settings in ('texture-quality.json', 'ui-texture-quality.json'):
    command += ['--add-data', f'{REPO / "xbox" / settings};xbox']
command += ['--add-binary', f'{exporter};.', '--add-data', f'{a.ffmpeg / "bin/ffmpeg.exe"};.',
            str(REPO / 'xbox/setup/openjpb_xbox_setup.py')]
subprocess.run(command, check=True, stdout=subprocess.DEVNULL,
               stderr=open(work / 'pyinstaller.log', 'w'))
shutil.move(work / 'dist/OpenJPB Xbox Setup', xbox)
shutil.copy2(xbe, xbox / 'default.xbe')
text(xbox / 'README.txt', read(HERE / 'README-Xbox.txt').replace('{version}', a.version))
text(xbox / 'NOTICE.txt', read(REPO / 'NOTICE.md'))
licences(xbox, True)
check_clean(xbox, [r'OpenJPB Xbox Setup\.exe', r'default\.xbe', r'README\.txt', r'NOTICE\.txt',
                   r'licenses/[^/]+\.txt', r'setup-files/.+'])
for file in (xbox / 'setup-files').rglob('*'):
    if file.suffix.lower() in ('.tga', '.fbx', '.jpx', '.bmd', '.cad', '.ogg', '.wav', '.pdb'):
        sys.exit(f'Game or debug data in setup-files: {file}')
pack(xbox, f'OpenJPB-{a.version}-Xbox.zip')

sums = [f'{hashlib.sha256(f.read_bytes()).hexdigest()}  {f.name}' for f in sorted(out.glob('*.zip'))]
(out / 'SHA256SUMS.txt').write_text('\n'.join(sums) + '\n', newline='\n')
