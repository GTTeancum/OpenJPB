# OpenJPB

[![Star Wars Episode I: Jedi Power Battles Original Xbox box art: full back, spine and front sleeve](docs/artwork/xbox-full-sleeve.jpg)](docs/artwork/xbox-full-sleeve.jpg)

[Print-ready sleeve and disc, editable files, and XBMC4Gamers artwork](docs/artwork/)

OpenJPB is a dependency-light replacement engine for the Windows release of
*Star Wars: Episode I: Jedi Power Battles*.

The current target is full PC behavior parity. The project reconstructs the
game-owned code and data structures from the retail executable and PDB, then
keeps that work testable in portable source. Original game assets, binaries,
and symbols are external inputs only and are not redistributed here.

Users provide their own legally owned Steam or GOG installation. OpenJPB is
intended to sit alongside that install as a replacement executable/engine,
loading the user's local retail data while making the game easier to preserve,
debug, and mod.

## Download and play

Get the latest version from the
[releases page](https://github.com/GTTeancum/OpenJPB/releases).

- **Windows:** copy `OpenJPB.exe` into the game folder, beside `game.exe` and
  `res`, and run it.
- **Original Xbox:** extract the ZIP and run `OpenJPB Xbox Setup.exe`. It
  converts your PC copy into a folder to copy to the console.
- **Artwork (optional):** a printable sleeve and disc label, editable files and
  XBMC4Gamers dashboard art.

## Screenshots

<table>
  <tr>
    <td align="center" width="50%">
      <img src="docs/assets/openjpb-main-menu.png" alt="OpenJPB main menu"><br>
      <strong>Main Menu</strong>
    </td>
    <td align="center" width="50%">
      <img src="docs/assets/openjpb-level-select.png" alt="OpenJPB level select"><br>
      <strong>Level Select</strong>
    </td>
  </tr>
  <tr>
    <td align="center" width="50%">
      <img src="docs/assets/openjpb-hud.png" alt="Battle droids outside the gas-filled room on the Trade Federation Battleship"><br>
      <strong>Trade Federation Battleship</strong>
    </td>
    <td align="center" width="50%">
      <img src="docs/assets/openjpb-palace.png" alt="Battle droids inside the Theed Palace"><br>
      <strong>Theed Palace</strong>
    </td>
  </tr>
  <tr>
    <td align="center" width="50%">
      <img src="docs/assets/openjpb-naboo-ruins.png" alt="Naboo Ruins forest gameplay"><br>
      <strong>Naboo Ruins</strong>
    </td>
    <td align="center" width="50%">
      <img src="docs/assets/openjpb-reactor-core.png" alt="Darth Maul in the Theed reactor core"><br>
      <strong>Theed Reactor Core</strong>
    </td>
  </tr>
</table>

## Status

The repository currently contains:

- Reconstructed and reviewed game modules under `src/reconstructed/`.
- A Win32 PC host under `src/port/`.
- Unit and real-asset regression tests under `tests/`.
- PDB/Ghidra inventory tooling under `tools/` and `ghidra_scripts/`.
- Reconstruction notes and review evidence under `docs/`.

PC and original Xbox (nxdk) builds are both maintained from the same gameplay
source; Xbox-only code lives under `xbox/` (see [xbox/README.md](xbox/README.md)).

See:

- [Project status](STATUS.md)
- [Reconstruction notes](docs/RECONSTRUCTION.md)
- [HUD review evidence](docs/HUD_REVIEW_EVIDENCE.md)
- [Menu and HUD review evidence](docs/MENU_HUD_REVIEW_EVIDENCE.md)

## Requirements

- Windows
- CMake
- Visual Studio Build Tools or another supported C/C++ toolchain
- Python 3 for inventory/test helper scripts
- A legally owned Steam or GOG installed copy of the game for real-asset runs
- Optional: LLVM `llvm-pdbutil` for PDB inventory regeneration
- Optional: ufbx 0.6.1 source for FBX level import builds

## Build

```powershell
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

For real installed-game asset gates:

```powershell
cmake -S . -B build `
  -DJPB_GAME_DATA_DIR="C:\Games\Star Wars Jedi Power Battles" `
  -DJPB_UFBX_SOURCE_DIR="C:\path\to\ufbx-0.6.1"

cmake --build build --config Release
ctest --test-dir build -C Release -L real_assets --output-on-failure
```

Tests named `jpb_pc_*` launch the game itself; the rest are quick unit tests.
To run one game at a time, split them:

```powershell
ctest --test-dir build -C Release -j8 -E "^jpb_pc_"
ctest --test-dir build -C Release -j1 -R "^jpb_pc_"
```

Scripted front-end tests must include every confirmation the game asks for: a
story level needs one press to skip its movie and another to dismiss the mission
briefing, and in two-player character select each player confirms on their own
device.

## Package a release

```powershell
python tools/release/package_release.py --version 0.9.5 --ffmpeg C:\path\to\ffmpeg
```

This packs the built `OpenJPB.exe`, `default.xbe` and the Xbox setup program
into `out/release-<version>/`. It needs PyInstaller and an FFmpeg build folder.

## Run

Place `OpenJPB.exe` in the installed Steam or GOG game directory beside
`res`, then run:

```powershell
& "C:\Games\Star Wars Jedi Power Battles\OpenJPB.exe"
```

For deterministic map inspection:

```powershell
& "C:\Games\Star Wars Jedi Power Battles\OpenJPB.exe" --quickload fed
```

Headless validation and framebuffer capture are also supported:

```powershell
& "C:\Games\Star Wars Jedi Power Battles\OpenJPB.exe" `
  --headless --quickload fed --frames 360 --framebuffer-size 1920 1080 `
  --output frame.ppm
```

## Repository Layout

```text
docs/              Reconstruction notes, status, and review evidence
ghidra_scripts/    Ghidra helper scripts used for source-backed review
include/jpb/       Public headers for reconstructed and portable code
inventory/         Generated PDB inventory metadata safe to version
src/port/          PC host, probes, and platform adapters
src/reconstructed/ Reconstructed original modules and portable runtime code
tests/             Unit, source-provenance, and real-asset tests
tools/             Inventory and support scripts
third_party/       Small vendored support headers
```

Generated build trees, raw exports, local Ghidra projects, and visual review
artifacts are intentionally ignored.

## Reconstruction Rules

This project favors source-backed reconstruction over approximation:

- Prefer PDB names, layouts, and executable behavior when available.
- Keep original game assets outside the repository.
- Preserve retail quirks when tests show they are observable behavior.
- Keep platform services behind narrow interfaces.
- Add focused tests before broad rewrites.

## Legal

This repository does not include original game assets, original executables, or
PDB files. You need a legally owned Steam or GOG copy of the game to run the
replacement engine against retail data.

OpenJPB is meant to load local user-provided files and to provide a cleaner
engine boundary for preservation, debugging, and mods. It is not a substitute
for owning the game.

Star Wars and Jedi Power Battles are trademarks and/or copyrighted works of
their respective owners. This project is an independent reconstruction effort
and is not affiliated with or endorsed by those owners.
