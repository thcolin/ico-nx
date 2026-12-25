# The game's stages

Each stage was opened on a PC with `ICORECOMP_STAGE=<number>`, in 16:9 and at 60 Hz, then left running for about 1,200 fields without touching the controller. A field is one refresh of the PS2's video output: 59.94 a second at 60 Hz. The game draws one picture every two fields.

**What this proves:** the stage loads, runs, and draws the same picture as paraLLEl-GS from its entrance, to the differences in the table. **What it does not prove:** that the puzzles can be solved, that the doors open, or that the rest of the stage draws well. The progress flags are those of a new game.

`ICORECOMP_STAGE` acts when "New game" asks for stage 41. It asks for the chosen stage instead, and places Ico and Yorda with the function the game uses to resume a save (`src/runtime/guest/stage_jump.cpp`). It works on the Switch too, from `env.txt`.

## Summary

- 63 `STG*.DF` files, 65 numbers: `STGMEMORY` has three, one for each movie format.
- 64 of the 65 numbers run without a crash. `STGBOSS_TEST` (88) stops.
- 60 give a picture that was compared, 88 included, captured before it stops. The other five, 50, 51, 57, 58 and 59, stay black this way in both renderers.

## Table

- **Stage**: the name in the game's own table, at `0x005F5DD0`. It does not always describe what is on screen.
- **CPU**: time of the game itself (EE, VU1, DMA, sound) without any drawing, median and worst per field, in ms, on an i5-8500T that also runs other services. It ranks the stages; it says nothing about the console.
- **gs/hw**: CPU time of `src/runtime/gs/hw/`, GPU excluded, in ms per field. It adds to the previous one.
- **Draws**, **vertices**: per field.
- **Difference**: mean error out of 255 against paraLLEl-GS, and share of the pixels off by more than 16.

| No. | File | Stage | State | CPU | gs/hw | Draws | Vertices | Difference | Remark |
|---|---|---|---|---|---|---|---|---|---|
| 1 | STGLOG | logo | loads | 2.6 / 3.1 | 0.99 | 110 | 27197 | 0.84 / 0.00 % | moves on to the title screen by itself |
| 2 | STGTTL | title | loads | 2.5 / 5.2 | 0.80 | 99 | 19222 | 1.11 / 0.00 % |  |
| 3 | STGST13B | st13b (SACRIFICE) | loads | 2.8 / 3.2 | 0.84 | 146 | 20470 | 1.05 / 0.01 % |  |
| 4 | STGST13C | st13c (CAGE) | loads | 4.1 / 7.4 | 0.61 | 81 | 12588 | 0.89 / 0.00 % |  |
| 5 | STGST13D | st13d (WAREHOUSE) | loads | 3.1 / 4.0 | 0.86 | 109 | 11505 | 0.71 / 0.00 % |  |
| 6 | STGST17A | st17a (BRIDGE) | loads | 4.7 / 9.5 | 1.08 | 151 | 19872 | 1.27 / 0.00 % |  |
| 7 | STGST00A | st00a (PROTO) | loads | 5.2 / 6.0 | 1.19 | 192 | 33647 | 0.91 / 0.00 % | the developers' test set |
| 8 | STGST08D | st08a (TRUCK) | loads | 5.7 / 11.6 | 0.94 | 168 | 25083 | 0.87 / 0.00 % |  |
| 9 | STGST07A | st07a (CHANDELIER) | loads | 4.8 / 8.0 | 1.76 | 124 | 17285 | 0.94 / 0.00 % |  |
| 10 | STGST47A | st47a (DRAWBRIDGE) | loads | 7.0 / 10.2 | 1.18 | 184 | 30465 | 1.31 / 0.32 % | a shadow creature attacks |
| 11 | STGST04A | st04a (GATE_1ST) | loads | 4.5 / 7.9 | 0.82 | 79 | 30195 | 0.63 / 0.00 % |  |
| 12 | STG4A2ND | st04a (GATE_2ND) | loads | 3.9 / 9.2 | 1.21 | 124 | 22106 | 0.97 / 0.00 % |  |
| 13 | STGST18A | st18a (GRAVE) | loads | 3.2 / 4.4 | 0.83 | 100 | 13505 | 1.14 / 0.00 % |  |
| 14 | STGST01B | st01b (SHADOWS) | loads | 4.4 / 8.0 | 1.25 | 144 | 25646 | 0.98 / 0.00 % |  |
| 15 | STGST09A | st09a (WINDMILL) | loads | 4.8 / 6.2 | 1.25 | 125 | 22187 | 1.34 / 0.55 % |  |
| 16 | STGST03T | st03t (PLAZA) | loads | 5.1 / 7.8 | 0.75 | 104 | 19299 | 0.92 / 0.00 % |  |
| 17 | STGST10L | st10l (STONE) | loads | 5.0 / 6.5 | 0.91 | 130 | 22929 | 1.14 / 0.00 % |  |
| 18 | STGST04B2 | st04b (SYMMETRY_L) | loads | 4.8 / 7.8 | 0.85 | 102 | 24540 | 0.98 / 0.00 % |  |
| 19 | STGST04L1 | st04c (CREST_L1) | loads | 4.1 / 6.0 | 0.64 | 114 | 15190 | 0.71 / 0.00 % |  |
| 20 | STGST04L2 | st04d (CREST_L2) | loads | 4.5 / 5.7 | 0.63 | 178 | 22820 | 0.53 / 0.00 % |  |
| 21 | STGST04L3 | st04e (CREST_L3) | loads | 4.4 / 5.8 | 0.78 | 144 | 23926 | 0.80 / 0.00 % |  |
| 22 | STGST02A | st02a (WATERFALL) | loads | 4.6 / 9.9 | 0.48 | 100 | 13098 | 0.78 / 0.00 % |  |
| 23 | STGST06A | st06a (SLUICE) | loads | 6.2 / 7.7 | 1.20 | 132 | 29113 | 1.12 / 0.01 % |  |
| 24 | STGST19A | st19a (UNDERGROUND) | loads | 5.1 / 6.1 | 1.84 | 156 | 31398 | 0.98 / 0.00 % |  |
| 25 | STGST20A | st20a (GONDOLA) | loads | 3.6 / 4.2 | 0.79 | 108 | 14825 | 0.88 / 0.00 % |  |
| 26 | STGST10R | st10r (WATERTOWER) | loads | 4.2 / 5.2 | 0.79 | 122 | 22809 | 1.09 / 0.00 % |  |
| 27 | STGST04B1 | st05b (SYMMETRY_R) | loads | 3.8 / 4.4 | 0.71 | 99 | 21633 | 1.08 / 0.00 % |  |
| 28 | STGST05C | st05c (CREST_R1) | loads | 3.7 / 4.4 | 1.12 | 120 | 15769 | 0.83 / 0.00 % |  |
| 29 | STGST05D | st05d (CREST_R2) | loads | 3.6 / 4.3 | 0.49 | 142 | 14402 | 0.71 / 0.01 % |  |
| 30 | STGST05E | st05e (CREST_R3) | loads | 4.3 / 5.3 | 0.86 | 113 | 32434 | 0.76 / 0.00 % |  |
| 31 | STGST22A | st22a (CLIFF) | loads | 4.2 / 8.0 | 1.25 | 70 | 24135 | 0.65 / 0.01 % |  |
| 32 | STGST19B | st19b (UNDERGROUND2) | loads | 2.8 / 3.2 | 0.66 | 74 | 9381 | 0.64 / 0.00 % |  |
| 33 | STGST17B | st17b (PIPE) | loads | 3.1 / 4.0 | 0.64 | 62 | 17134 | 0.77 / 0.00 % |  |
| 34 | STGST13A | st13a (ELEVATOR) | loads | 2.4 / 3.1 | 1.08 | 75 | 11910 | 1.07 / 0.00 % |  |
| 35 | STGST24A | st24a (JETTY) | loads | 3.5 / 5.0 | 0.82 | 106 | 28849 | 0.77 / 0.00 % |  |
| 36 | STGST24B | st24b (JETTY2) | loads | 4.7 / 6.5 | 1.17 | 180 | 36951 | 0.87 / 0.00 % |  |
| 37 | STGST25A | st25a (QUEEN) | loads | 2.2 / 2.9 | 0.44 | 60 | 16169 | 1.05 / 0.00 % |  |
| 38 | STGST26A | st26a (SEA) | loads | 5.2 / 5.9 | 2.40 | 309 | 61042 | 1.43 / 0.76 % | glow of the sky slightly different |
| 39 | STGST27A | st27a (BEACH) | loads | 4.5 / 6.8 | 1.47 | 109 | 34343 | 1.23 / 0.00 % |  |
| 40 | STGDEJA | deja | loads | 3.2 / 4.2 | 1.13 | 274 | 28296 | 0.60 / 0.00 % |  |
| 41 | STGOP2 | op2 | loads | 3.1 / 3.8 | 0.99 | 63 | 24276 | 0.72 / 0.00 % |  |
| 42 | STG24A4D | 24a4demo | loads | 5.8 / 9.9 | 1.36 | 166 | 37019 | 0.43 / 0.00 % |  |
| 43 | STG13A4D | 13a4demo | loads | 4.2 / 7.9 | 1.48 | 170 | 31892 | 0.23 / 0.00 % |  |
| 44 | STG13A2 | 13a4demo2 | loads | 5.0 / 21.4 | 1.35 | 116 | 28338 | 0.78 / 0.00 % |  |
| 45 | STG13B4D | 13b4demo | loads | 3.0 / 5.6 | 0.78 | 80 | 12125 | 0.71 / 0.00 % |  |
| 46 | STG13B2 | 13b4demo2 | loads | 4.5 / 5.4 | 1.19 | 192 | 31558 | 0.72 / 0.00 % |  |
| 47 | STG13B3 | 13b4demo3 | loads | 6.5 / 9.3 | 1.05 | 42 | 14867 | 1.25 / 0.00 % |  |
| 48 | STG13C4D | 13c4demo | loads | 3.8 / 7.2 | 1.43 | 88 | 47716 | 0.79 / 0.00 % |  |
| 49 | STG3T4D | 03t4demo | loads | 5.5 / 17.2 | 0.86 | 91 | 27602 | 1.00 / 0.00 % |  |
| 50 | STG4B4D | 04b4demo | loads, black | 2.6 / 9.7 | 1.28 | 140 | 33534 | 0.00 / 0.00 % | black in both renderers: the game draws a full black veil over the scene |
| 51 | STG5B4D | 05b4demo | loads, black | 2.7 / 10.0 | 0.94 | 141 | 36424 | 0.00 / 0.00 % | black in both renderers: the game draws a full black veil over the scene |
| 52 | STG7A4D | 07a4demo | loads | 7.3 / 20.6 | 1.83 | 190 | 45135 | 0.64 / 0.00 % |  |
| 53 | STG17A4D | 17a4demo | loads | 5.5 / 6.3 | 1.32 | 111 | 45637 | 0.78 / 0.01 % |  |
| 54 | STG25A4D | 25a4demo | loads | 3.6 / 4.4 | 0.65 | 129 | 21070 | 0.92 / 0.00 % |  |
| 55 | STG26B | 26b4demo | loads | 8.5 / 13.9 | 0.95 | 139 | 27575 | 0.70 / 0.00 % |  |
| 56 | STG26B2 | 26b4demo2 | loads | 3.2 / 8.4 | 0.31 | 33 | 8266 | 0.66 / 0.00 % |  |
| 57 | STGMEMORY | memory | loads, black | 1.1 / 1.6 | 0.00 | 2 | 10 | 0.00 / 0.00 % | black this way; the 60 Hz movie plays when the title screen is left waiting |
| 58 | STGMEMORY | memoryPAL | loads, black | 1.1 / 2.5 | 0.01 | 2 | 10 | 0.00 / 0.00 % | black this way; the 50 Hz movie plays when the title screen is left waiting |
| 59 | STGMEMORY | memoryPAL576 | loads, black | 1.1 / 1.6 | 0.02 | 2 | 10 | 0.00 / 0.00 % | black this way, never seen otherwise |
| 60 | STGSTAFF1 | STAFF1 (st13b) | loads | 3.0 / 4.3 | 1.02 | 114 | 14832 | 0.97 / 0.00 % |  |
| 61 | STGSTAFF2 | STAFF2 (st04a) | loads | 3.5 / 5.6 | 0.68 | 67 | 22208 | 0.67 / 0.02 % |  |
| 62 | STGSTAFF3 | STAFF3 (st13c) | loads | 5.3 / 7.9 | 1.22 | 206 | 29794 | 0.90 / 0.02 % |  |
| 63 | STGEND | END | loads | 0.7 / 1.5 | 0.18 | 11 | 1806 | 1.71 / 0.00 % |  |
| 88 | STGBOSS_TEST | boss_test | fails | 6.3 / 9.8 | 0.96 | 221 | 27533 | 0.98 / 0.01 % | test leftover: the game overruns one of its own lists, see below |
| 91 | STG8TEST | 8a_TEST | loads | 4.2 / 7.2 | 0.78 | 94 | 18713 | 1.75 / 0.00 % | test leftover |

## On the console

Tour of 25 December 2026, driven by `tour.txt` (`src/runtime/switch/nx.cpp`): 1785 MHz for the CPU and 768 for the GPU, 720p, no speed limit, nobody at the controls. 58 stages opened, 58 finished, no crash. A picture was looked at for 56 of them; 3 and 4 are missing. 50, 51 and 56 were black when it was taken: 50 and 51 as on the PC, 56 for a reason not looked into; it draws on the PC.

Fields per second, median over the stage; 59.94 are needed. In brackets, the GPU's worst picture in ms, out of 33.4 available.

| Stage | Fields/s | Stage | Fields/s | Stage | Fields/s | Stage | Fields/s |
|---|---|---|---|---|---|---|---|
| 3 | 111 (18) | 18 | 97 (21) | 33 | 120 (14) | 48 | 79 (26) |
| 4 | 103 (20) | 19 | 92 (24) | 34 | 108 (19) | 49 | 111 (29) |
| 5 | 99 (21) | 20 | 100 (19) | 35 | 102 (15) | 50 | 80 (26) |
| 6 | 95 (27) | 21 | 97 (16) | 36 | 98 (19) | 51 | 80 (25) |
| 7 | 77 (22) | 22 | 108 (20) | 37 | 115 (18) | 52 | 102 (20) |
| 8 | 86 (16) | 23 | 80 (21) | 38 | 52 (39) | 53 | 74 (28) |
| 9 | 103 (16) | 24 | 74 (22) | 39 | 84 (20) | 54 | 104 (21) |
| 10 | 72 (21) | 25 | 102 (20) | 40 | 99 (22) | 55 | 88 (23) |
| 11 | 69 (20) | 26 | 95 (22) | 41 | 99 (22) | 56 | 83 (24) |
| 12 | 100 (21) | 27 | 96 (21) | 42 | 65 (29) | 60 | 91 (26) |
| 13 | 109 (20) | 28 | 100 (20) | 43 | 101 (21) | 61 | 94 (26) |
| 14 | 92 (17) | 29 | 110 (18) | 44 | 92 (29) | 62 | 68 (24) |
| 15 | 88 (16) | 30 | 86 (18) | 45 | 82 (19) | 63 | 120 (13) |
| 16 | 104 (19) | 31 | 83 (21) | 46 | 83 (17) |  |  |
| 17 | 99 (19) | 32 | 105 (19) | 47 | 88 (20) |  |  |

Stage 38 was the only one under the game's speed. With the drawing resolution that follows the GPU's load, added after this tour, it draws at 80 % and holds 59.4 fields/s, with the GPU at 27 ms.

Also checked on the console: saving, starting again, loading the save. Not measured yet: a movie.

## Why `STGBOSS_TEST` (88) stops

This part is for people who know the PS2: VIF1 is the unit that feeds VU1, and the DMA feeds it by following chained lists.

The log says `ch1 (VIF1) source chain exceeded 1048576 tags`. **The cause is in the game**: it writes past the end of one of its display lists. ico-recomp, before any change made here, stops the same way.

- `dl_Init` (`0x0020B458`) allocates thirteen DMA lists per picture, one per priority. List 10 is 0x1000 bytes, and list 11 starts 0x1040 bytes after it. Nothing checks those sizes.
- `dispEnemyObject` (`0x001D8D30`) puts the bodies of the shadow creatures in list 10, about 16 quadwords each. Stage 88 has sixteen creatures from the start: the list reaches 0x1100 bytes.
- `dl_Swap` (`0x0020B5E8`) ends each list with a `NEXT` to the following one. When list 10 ends in the middle of list 11, that `NEXT` sends the DMA back to the start of the list it is reading.

A real PS2 gets out of it: `gsb_SyncGSSystem` (`0x00116348`) polls the DMA on every field and, after eleven "busy" answers in a row, resets the GS, VIF1 and the DMA. This port runs the whole chain inside the write to `CHCR`, and stops when it does not end.

**The real stages did not overrun** in anything that was run. It takes fifteen creatures in sight at once, and a real stage holds twelve at most (stage 9). The fight in the coffin room (46, `13b4demo2`) was not played: its margin is worked out from the game's code, not measured.

## Movies

Leaving the title screen alone starts the demonstration movie, in stage 57 at 60 Hz (720x480 interlaced) and 58 at 50 Hz. Both draw correctly, in 4:3 with black bars at the sides. Decoding costs 3.8 ms per field on the i5-8500T, against 16.6 before the work on `src/runtime/hw/ipu.cpp`. The time on the console is not measured.
