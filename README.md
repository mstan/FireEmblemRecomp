# Fire Emblem Recompiled

> [!WARNING]
> **Early preview — playtesters wanted**
>
> This game boots and appears to run well, but hasn’t been fully tested from start to finish.
>
> Build from source or [join RAID](https://discord.gg/Ad9BwSzctP) to request a playtest build.

Plan your next turn with more of the battlefield in view. Follow Lyn’s campaign on PC with smooth map scrolling and the original framing for combat and story scenes.

| Lyn on the chapter map | Forest terrain and enemy positions |
|:---:|:---:|
| ![Lyn on the chapter map](docs/screenshots/lyn.png) | ![Forest terrain and enemy positions](docs/screenshots/bandit.png) |

| Giving orders | Title screen |
|:---:|:---:|
| ![Giving orders](docs/screenshots/orders.png) | ![Title screen](docs/screenshots/title.png) |

## Features

| Available | Feature | What it adds |
|:---:|---|---|
| ☑ | **Expanded maps** | Wide and tall windows show more terrain. The status panels follow the edges. |
| ☑ | **Frame interpolation** | Smooth out cursor movement, walking and scrolling at your display refresh rate or a fixed 60–360 FPS. |
| ☑ | **Original view** | Choose **Original** in Mods to restore the cartridge framing. |

## Getting started

Build from source with your own game image. Use Git, Python 3.11 or later, CMake, Ninja and MinGW-w64 GCC/G++ on Windows. Keep the checkout and build folder on a non-system drive.

Clone with submodules, then replace the example paths with your own.

```sh
git clone --recurse-submodules https://github.com/mstan/FireEmblemRecomp.git
cd FireEmblemRecomp
python gbarecomp/tools/build_game.py --project-root . --target FireEmblemRecomp --rom "../game.gba" --build-dir ../build-FireEmblemRecomp --profile release --jobs 8
```

Open **FireEmblemRecomp.exe**, select the same game image and press **Play**.

### Which ROM?

US Fire Emblem, revision 0 (`AE7E`). The SHA-1 is `c735fdbb9e8abe19e0c6a44708df19acc962e204`.

In-game progress lives in `FireEmblem.sav` beside the game configuration.
Keep a backup before importing a 32 KiB save. The original game image is
read-only. You can change input recording under **Mods → Gameplay Diagnostics**.

## Controls

Use the arrow keys to move, **X / Z** for A / B, **C / V** for L / R and **Enter / Right Shift** for Start / Select. Change bindings in **Controls**.

## Reporting problems

[Open an issue](https://github.com/mstan/FireEmblemRecomp/issues) with the commit you built, operating system, active mods and steps to reproduce the problem. Include where you were in the game, what you expected and what happened. Please leave game images and firmware out of attachments.

<details>
<summary>Build details and references</summary>

The pinned engine describes the [shared build process](https://github.com/mstan/gbarecomp/blob/14eec36d7a32592a546dc8f24e1a681c8642f9be/docs/SHARED_BUILD.md). A raw `.gba` works without archive support.

For ZIP input, follow [the engine's libarchive recipe](https://github.com/mstan/gbarecomp/blob/14eec36d7a32592a546dc8f24e1a681c8642f9be/docs/ROM_IMPORT.md)
and add `--cmake-arg=-DGBARECOMP_ROM_ARCHIVES=ON` and the dependency paths
to the build command.

Function names and the code/data split come from the
[fe7_us decompilation](https://github.com/Eebit/fe7_us), pinned under
`third_party/fe7_us`. `tools/decomp/import-symbols.sh` rebuilds it under WSL,
checks the result against the cartridge SHA-1 and regenerates `symbols/`.
Reviewed seeds from actual play live in `config/AE7E_reviewed_seeds.toml`.

</details>

## License

The [GBA engine](https://github.com/mstan/gbarecomp) is licensed separately under PolyForm Noncommercial 1.0.0. Third-party components retain their own licenses. Game images and game data belong to their respective rights holders and are excluded from the source distribution.

---

<p align="center">
  <sub><b>R.A.I.D. — Retro AI Development</b> · a Discord for AI-assisted retro reverse-engineering, decomp &amp; recomp</sub>
</p>

<p align="center">
  <a href="https://discord.gg/Ad9BwSzctP"><img src=".github/raid-discord.png" alt="Join the Retro AI Development (R.A.I.D.) Discord" width="200"></a>
</p>
