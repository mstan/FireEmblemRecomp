# Fire Emblem

This private Windows port uses the US cartridge, revision 0 (AE7E).
Open **FireEmblemRecomp.exe**, choose your original game image and press
**Play**. A raw `.gba` file works in every build. Builds with archive support
can also open a ZIP containing that image.

In-game progress lives in `FireEmblem.sav` beside the game configuration.
Keep a backup before importing a 32 KiB save. The original game image is
read-only. You can change input recording under **Mods → Gameplay Diagnostics**.

## Presentation

Both options are under **Mods** and start on.

- **Widescreen** shows more of each chapter map in wide and tall windows.
  Corner windows follow the window edges. Battles, menus, story scenes and
  the world map stay centred at the original aspect ratio. Past a map edge
  is black. Choose **Original** for the cartridge view.
- **Frame interpolation** smooths map scrolling, cursor movement and walking
  units to the display refresh rate, or to a fixed 60 to 360 FPS. Battles,
  menus and story scenes keep their original timing.

## Developer build

Start with the repository's pinned submodules and the Windows MinGW tools
described in [the shared build guide](gbarecomp/docs/SHARED_BUILD.md).
Use Python 3.11 or later. Supply the original `.gba` as the build input.

```powershell
git submodule update --init --recursive
python gbarecomp/tools/build_game.py --project-root . --target FireEmblemRecomp --rom $rom --build-dir $build --profile release --execution-profile hle --jobs 8
```

For archive input, follow [the engine's libarchive recipe](gbarecomp/docs/ROM_IMPORT.md)
and add `--cmake-arg=-DGBARECOMP_ROM_ARCHIVES=ON` and the dependency paths
to the build command. Use the shared `gbarecomp/tools/consumer_package.py`
with `--project-root . --build-dir $build --variant usa` for the Windows archive.
The game image and generated sources stay outside the repository.

Function names and the code/data split come from the
[fe7_us decompilation](https://github.com/Eebit/fe7_us), pinned under
`third_party/fe7_us`. `tools/decomp/import-symbols.sh` rebuilds it under WSL,
checks the result against the cartridge SHA-1 and regenerates `symbols/`.
Reviewed seeds from actual play live in `config/AE7E_reviewed_seeds.toml`.
