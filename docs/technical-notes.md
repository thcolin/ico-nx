# Technical notes

What this port adds to [ico-recomp](https://github.com/nathanialf/ico-recomp), and what was measured on the way. The stages are in [stages.md](stages.md).

A **field** is one refresh of the PS2's video output, 59.94 a second at 60 Hz. The game draws one **picture** every two fields.

## The renderer (`src/runtime/gs/hw/`)

ico-recomp draws with paraLLEl-GS, which needs Vulkan compute, and the Switch's homebrew libraries have no Vulkan. This renderer uses the GPU's own rasteriser instead. `hw_backend.cpp` turns the GS's commands into draws; `hw_gpu_deko3d.cpp` sends them to the Switch's GPU, `hw_gpu_gl.cpp` to OpenGL 4.5 on Linux.

The names below are those of the PS2's GS manual: registers (FRAME, ZBUF, TEST), pixel formats (PSMCT32, PSMT8) and the terms of its blending formula (Cs and As for the source's colour and alpha, Cd for the destination's colour, FIX for a constant).

### What the game uses

Counted by `icorecomp-gs-survey` on a capture of 2,300 fields: 0 to 1499 are menus, 1500 to 2299 the opening forest.

| | Menus | Forest |
|---|---|---|
| Primitives per picture | 18,900 | 21,200 |
| Alpha test GREATER with AFAIL FB_ONLY | 81 % | 93 % |
| Blending on | 56 % | 74 % |
| Uploads to video memory | 319 KiB per field | 550 KiB per field |

- FRAME: PSMCT32 only. 512x512 targets for the picture, the shadows and the glow, 512x256 for the display, and blurs from 256x256 down to 64x64.
- ZBUF: PSMZ32 only. ZTST ALWAYS or GEQUAL.
- Textures: PSMT8 and PSMT4 with a CT32 palette. The other formats only read a target back.
- No GS fog, no dithering, no SCANMSK, no line, no transfer from the GS to the host.

### Decisions

1. **One owner per block of 256 bytes** of video memory: the CPU's copy, an upload kept as it came, or a render target. An upload is only reordered if something reads it in another shape.
2. **A texture is named by the hash of its content and palette**, and unpacked to RGBA8 by the CPU. The game sends its textures again for every picture, through the same 1 MiB window: almost none reaches the GPU twice.
3. **Each target has its own scale.** Those 512 pixels wide go to the output's size. The blurs keep theirs: their reach is counted in texels.
4. **Blending**: the shader gives `Cs * factor` and the factor of Cd, as a second colour when it depends on As.
5. **AFAIL FB_ONLY** takes two passes, the second without Z, unless the alphas of the texture and the vertices are all on the same side of the test.
6. **Z** is a 32-bit float, `z / 2^32`, exact below 2^24.
7. **Mist**: the game copies Z as colour, moves its bits with 64 PSMT4 copies, then reads it as PSMT8H. The shader reads Z directly.
8. **Shadow volumes** add +4 and -4 modulo 256. The +4 go to red and the -4 to green, and the reading takes the difference. Limit: 63 layers each way.
9. **DATE** and a FIX factor over 0x80: the shader reads the target being drawn, behind a barrier.
10. **Sprites** cover the GS's own pixels, texture coordinates included. The GS samples at the corner of a pixel, not at its centre.
11. **A target can grow**: at 60 Hz the game draws 448 lines and its depth-of-field blur reads 512.
12. **Texel positions are rounded to a sixteenth** in the blurs, as on the GS: after twenty passes in a row the difference shows.
13. **Resolution** follows the GPU's load, from 100 % down to 60 % by steps of 10 % (`adapt`).

A case the renderer does not handle writes one `gshw` warning in the log.

### Checking it

On Linux, with CMake, Ninja, the EGL and OpenGL development files, and Python with numpy and Pillow:

```sh
cmake -G Ninja -S . -B build/linux -DCMAKE_BUILD_TYPE=Release -DICORECOMP_WINDOW=OFF -DICORECOMP_PARALLEL_GS=OFF \
  -DICORECOMP_NATIVE_GS=OFF -DICORECOMP_UI=OFF -DICORECOMP_HW_GS=ON
ninja -C build/linux
build/linux/icorecomp-gs-hw-replay <capture> --native --out picture.ppm
python3 tools/switch/gsdiff.py reference.ppm picture.ppm difference.png
```

A capture is what the game writes with `ICORECOMP_GS_DUMP=<file>`; it holds game data, so it stays on your machine. The reference is the same capture drawn by ico-recomp's `icorecomp-gs-replay`, which uses paraLLEl-GS and is only built with ico-recomp's desktop version (`-DICORECOMP_PARALLEL_GS=ON`, submodules needed). `--null` measures the renderer's CPU time without a GPU. On the Switch the same program is `icorecomp-gs-hw-replay.nro`, built by `ninja -C build/switch icorecomp-gs-hw-replay_nro` after `build.sh`: it draws `sdmc:/switch/ico/gs/test.gs` and writes its times in `log.txt` beside it.

### A bug in deko3d

`dkCmdBufBindBlendStates` gives the destination **alpha** the factor meant for the destination **colour**. The castle came out black on the console and right on Linux. The workaround, in `hw_gpu_deko3d.cpp`, is to use colour factors whose own alpha is 0: `ConstColor` with a constant of alpha 0, and `Src1Color` with a second colour of alpha 0.

## Speed

Each change was checked by comparing the hash of everything the game sends to the GS, over 2,300 to 5,600 fields, with ico-recomp's own. On an i5-8500T, 5,600 fields without drawing went from 95 s to 15 s.

- **VU1** (`tools/recomp/crates/vu-emit/src/fast.rs`, `include/recomp_vu1.h`): registers in local NEON or SSE4.1 values, flags only where something reads them, and the PS2's clamping only on lanes that may need it. The C that ico-recomp generates stays as the reference the tests compare with.
- **VU0 and the EE's floating point** (`include/recomp_vu0.h`), then the EE's byte and halfword vector operations, the same way.
- **The game's idle thread**, the one that runs when all others wait, counts in a loop. The runtime moves the count forward at once (`rt_idle_backedge`).
- **The thread that draws** wakes once per batch of packets and no longer once per packet.
- **Movies** (`src/runtime/hw/ipu.cpp`, `ipu_kernels.h`): 16.6 to 3.8 ms per field.
- **The kernel's table of alarms**, its timers, is no longer read on every register access.

On the console, the game runs on core 0, the drawing on core 1 and the sound on core 2.

## The Switch layer (`src/runtime/switch/nx.cpp`)

- `env.txt` gives the program the environment variables of the desktop version.
- `tour.txt` holds stage numbers, one a line. Each start takes the first one and opens it, logs to `tour/<stage>.log`, and asks to be started again while some are left.
- `crash.txt` gives addresses from the start of the `.nro`, for `aarch64-none-elf-addr2line -e build/switch/ico.elf`.
- `B` is △ on the game's menus and ○ in play. It keeps the meaning it had when it was pressed until it is released.

## Two doubts about `gs/render/`

Seen while reusing ico-recomp's own renderer, which this port does not draw with:

- `gs_swizzle.h`: in the PSMT8 and PSMT4 columns, lines and halves of columns look swapped. It does not matter while a texture is read back in its own format.
- `gif_decode.h`: for a packed UV, V is taken at bit 32 and stays there instead of going to bit 16 of the register.
