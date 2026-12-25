<div align="center">

# ico-nx

**Ico (PlayStation 2, 2002) running natively on the Nintendo Switch.**

The game's own code, translated from the PS2's MIPS to C ahead of time and compiled for the Switch.
No CPU is emulated; the PS2's system, sound and graphics are rebuilt around that code.

![Switch](https://img.shields.io/badge/Nintendo%20Switch-homebrew-E60012?logo=nintendoswitch&logoColor=white)
![deko3d](https://img.shields.io/badge/graphics-deko3d-5586A4)
![Status](https://img.shields.io/badge/status-early%2C%20playable-yellow)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue)](LICENSE)

<img src="docs/images/castle.webp" alt="Ico and Yorda on a terrace of the castle, in 16:9" width="640">

[Status](#status) · [Performance](#performance) · [Build it](#build-it) · [Install](#install-on-the-switch) · [Controls](#controls) · [Settings](#settings) · [Credits](#credits)

</div>

> [!IMPORTANT]
> **No game data is included, and no ready-made `.nro` either.** An `.nro` holds code made from the game, so you
> build it from your own PS2 disc. Please don't ask for game files or built files in the issues.

| Title | The ride through the forest | The forest |
|:---:|:---:|:---:|
| ![Title screen, in French](docs/images/title.webp) | ![The horsemen taking Ico to the castle](docs/images/ride.webp) | ![Sun through the trees](docs/images/forest.webp) |

All pictures are captures from the console.

## Status

| | |
|---|---|
| Title, menus, opening forest, first steps in the castle | ✅ played on the console, in French |
| 58 of the game's stages, all but the movies, the logo, the title and a test leftover | ✅ each opened and run on the console without a crash, nobody at the controls |
| The whole game, from start to end | ❔ nobody has played it through yet. Not all puzzles and fights have been tried |
| Saves: create, load after a restart | ✅ |
| Sound, 16:9 picture, 60 Hz mode | ✅ |
| Demonstration movie of the title screen | 🟡 correct on Linux, not measured on the console |
| Second controller for Yorda, vibration | ❔ written, not tried |
| Docked mode | ❔ not tried. The picture is always 720p |

Known problems:

- **On the first start, in 16:9, the highlight of the 50/60 Hz screen is off its line.** The choice still works.
- The sound can miss 10 ms here and there while a stage loads.
- One of the developers' test stages, `STGBOSS_TEST`, stops the port. The game never goes there;
  [the page about the stages](docs/stages.md) explains why.

## Performance

The game draws 30 pictures per second in its 60 Hz mode, and the port holds them in all the
stages measured but one, the last line below.

Measured on a Switch on 25 December 2026, at 720p in 16:9. [sys-clk](https://github.com/retronx-team/sys-clk), a tool
that sets the console's clocks, was at CPU 1785 MHz and GPU 768 MHz. **At the console's stock clocks the game has not
been measured**, and is probably too slow.

| Scene | Pictures per second |
|---|---|
| Opening forest | 30.0, and 33 to 41 without the speed limit |
| 57 of the 58 stages, standing at the entrance | faster than 30 without the speed limit |
| Stage 38 (`STGST26A`), the heaviest | 26 at full resolution, 29.7 with the drawing at 80 % |

When the GPU is over its time, the port draws at a lower resolution, down to 60 %, and goes back up when it can.
[The table of the stages](docs/stages.md) has every figure.

## Build it

You need:

- your **European (PAL)** PS2 disc of Ico, `SCES-50760`, as a disc image (`.iso`). Its program, `SCES_507.60`, has the
  SHA-1 `da3644c54c26fe760f3b6a591a5fc2eab396ed2b`. The translator refuses any other: the American and Japanese discs,
  and the PS3 version, do not work;
- Docker, on Linux or macOS, with 6 GB of free space besides the disc image. The build has only been tested on
  x86-64 Linux.

```sh
git clone https://github.com/thcolin/ico-nx.git && cd ico-nx
mkdir -p baserom && cp /path/to/your/disc.iso baserom/ico.iso

# 1. The tools: the Switch's compiler and libraries, and Rust for the translator
docker build -t ico-nx tools/docker
run() { docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp -v "$PWD:$PWD" -w "$PWD" ico-nx "$@"; }

# 2. Translate the game to C, into generated/
run tools/switch/translate.sh baserom/ico.iso

# 3. Compile it for the Switch, into switch_sd/
run tools/switch/build.sh
```

`run` lasts as long as the terminal: define it again in a new one. If the compiler is killed for lack of memory, write
`run env JOBS=2 tools/switch/build.sh` for step 3; the default is one job per core. The submodules in `third_party/`
are only for the desktop build, so the Switch build needs none of them.

## Install on the Switch

You need custom firmware ([Atmosphère](https://github.com/Atmosphere-NX/Atmosphere)).

1. Copy `switch_sd/switch/ico/` to the SD card, then your disc image beside `ico.nro`, under the name `ico.iso`:

   ```
   sdmc:/switch/ico/
   ├── ico.nro
   ├── ico.iso            your disc
   ├── settings.json      optional, see below
   ├── env.txt            optional, see below
   ├── saves/             the memory cards
   ├── icorecomp.log      the log of the last run
   └── crash.txt          written by a crash
   ```

2. Add the game to the HOME menu with a **forwarder**: a small program that starts a homebrew as if it were a game, with
   all the console's memory. [Sphaira](https://github.com/NaGaa95/sphaira) can install one for `ico.nro` from its list of
   homebrew. The port was tested with a forwarder built on a computer, not with Sphaira's.
3. Start the game from the HOME menu. The first start asks for the language, with French selected until you move the cursor, and
   for 50 or 60 Hz: take **60 Hz**, the one the port was tested in.

## Controls

A confirms and B cancels, as in other Switch games. The game's own prompts still show the PS2's buttons.

| PlayStation 2 | Switch |
|---|---|
| ✕ | A |
| ○ | B, in play |
| △ | X, and B in the menus, where it cancels |
| □ | Y |
| L1, R1, L2, R2 | L, R, ZL, ZR |
| L3, R3 | press the sticks |
| Start, Select | +, − |

## Settings

There is no settings menu on the Switch. `settings.json`, beside `ico.nro`, is read at the start. For the original 4:3:

```json
{"version": 1, "display": {"widescreen": "off"}}
```

[docs/SETTINGS.md](docs/SETTINGS.md) lists every key. It was written for the desktop version: those about windows,
keyboard, mouse and the menu do nothing here, and `widescreen` is `16_9` by default on the Switch.

`env.txt` holds one `NAME=VALUE` a line, for tests. `ICORECOMP_FPS_LIMIT=0` removes the speed limit,
`ICORECOMP_LOG_LEVEL=info` writes a fuller log, and `ICORECOMP_STAGE=23` starts a new game in
[another stage](docs/stages.md).

If something breaks, open an [issue](../../issues) with `icorecomp.log`, and `crash.txt` if there is one. Copy them
before starting the game again: the port keeps the last two logs only, as `icorecomp.log` and `icorecomp.prev.log`.

## How it works

1. The translator in `tools/recomp/` reads the game's program and writes its functions as C (`generated/`, never
   committed), along with the programs of VU1, the PS2's vector unit.
2. The runtime in `src/runtime/` stands in for the PS2: kernel, disc, memory card, sound, controllers, DMA, movie
   decoder.
3. `src/runtime/gs/hw/` uses the Switch's GPU, through deko3d, to draw what the game asks of the GS, the PS2's
   graphics chip.
   The same code runs over OpenGL on Linux, to compare its pictures with those of a reference renderer.
4. `src/runtime/switch/` is what is specific to Horizon, the Switch's system: start-up, sound, controllers, crash
   report.

Steps 1 and 2 come from [ico-recomp](https://github.com/nathanialf/ico-recomp), a desktop port of the same disc. This
repository adds steps 3 and 4 and makes the first two fast enough: vector code for the PS2's main
processor (EE) and its two vector units (VU0, VU1), a faster movie decoder, fewer thread switches. [The technical notes](docs/technical-notes.md) explain how, and
[docs/BASE.md](docs/BASE.md) is ico-recomp's own README, desktop build included.

| Path | What |
|---|---|
| `tools/switch/gsdiff.py` | compares two pictures pixel by pixel |
| `tools/switch/gsindex.py`, `gscut.py` | cut a capture of the GS's commands down to a few fields |
| `tools/switch/pcsample.c`, `.py` | show where a Linux run spends its time |

## Credits

- [ico-recomp](https://github.com/nathanialf/ico-recomp) by nathanialf: the translator and the PS2 runtime this port
  starts from.
- [devkitPro](https://devkitpro.org) for the compiler and libnx, and fincs for [deko3d](https://github.com/devkitPro/deko3d),
  the graphics library, and its shader compiler.
- [minicoro](https://github.com/edubart/minicoro) by Eduardo Bart, which runs the game's threads.
- [paraLLEl-GS](https://github.com/Arntzen-Software/parallel-gs) by Arntzen Software, the renderer whose pictures this
  one was compared with.

## Legal

This is an unofficial fan project, not affiliated with Sony Interactive Entertainment or Nintendo. Ico and its
characters belong to their owners. The repository holds no game file and no code generated from the game;
`tools/check_no_rom.sh` checks it.

The code is under the [MIT License](LICENSE), as is ico-recomp, whose notice is in
[`LICENSE.ico-recomp`](LICENSE.ico-recomp). [THIRD_PARTY.md](THIRD_PARTY.md) lists everything that goes into the `.nro`.
