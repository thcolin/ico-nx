# Third-party software

This repository holds sources only. The `.nro` is built by each player from their own copy of the game, with the
components below in it. An `.nro` also holds the game's code, so it must not be shared.

## Code this port starts from

| Project | What comes from it | License text |
|---|---|---|
| [ico-recomp](https://github.com/nathanialf/ico-recomp) by nathanialf, commit `8129056` | Everything but what is listed below: the translator (`tools/recomp/`), the runtime (`src/runtime/`), the desktop interface (`ui/`), the documents about them. It was imported in one commit; its own history is in its repository | MIT, [`LICENSE.ico-recomp`](LICENSE.ico-recomp) |

This port's own code, under the MIT License too ([`LICENSE`](LICENSE)): `src/runtime/gs/hw/`, `src/runtime/switch/`,
`src/runtime/guest/stage_jump.*`, `src/runtime/hw/ipu_kernels.h`, `include/recomp_vu0.h`, `include/recomp_vu1.h`,
`tools/switch/`, `tools/docker/`, the fast emitters of `tools/recomp/`, `README.md`,
this file, `docs/technical-notes.md`, `docs/stages.md`, `docs/images/`, and its changes to ico-recomp's files, which
the history shows.

## Linked into the `.nro`

| Component | Used for | License | Source / license text |
|---|---|---|---|
| [libnx](https://github.com/switchbrew/libnx) | Nintendo Switch homebrew library | ISC | [libnx's LICENSE.md](https://github.com/switchbrew/libnx/blob/master/LICENSE.md) |
| [deko3d](https://github.com/devkitPro/deko3d) by fincs | Graphics | zlib | [deko3d's LICENSE](https://github.com/devkitPro/deko3d/blob/master/LICENSE) |
| [minicoro](https://github.com/edubart/minicoro) by Eduardo Bart | The game's threads | Public domain or MIT No Attribution | the end of [`minicoro.h`](third_party/minicoro/minicoro.h) |
| [newlib](https://sourceware.org/newlib/) (devkitA64) | C library | BSD-style, several authors | [newlib's COPYING.NEWLIB](https://sourceware.org/git/?p=newlib-cygwin.git;a=blob;f=COPYING.NEWLIB) |
| GCC runtime (libstdc++, libgcc; devkitA64) | C++ runtime | GPL-3.0 with the GCC Runtime Library Exception | [the exception](https://www.gnu.org/licenses/gcc-exception-3.1.html) |

Only minicoro is in the repository. The others come with [devkitPro](https://devkitpro.org)'s Docker image.

## Desktop build only

The submodules of `third_party/` (paraLLEl-GS, RmlUi, FreeType, volk, Vulkan-Headers, SDL) and the fonts of `ui/fonts/`
belong to ico-recomp's desktop version. The Switch build uses none of them.
[`third_party/README.md`](third_party/README.md) has their licenses.
