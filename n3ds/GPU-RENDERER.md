Crispy Doom for the New Nintendo 3DS with its 3D view drawn by the console's GPU: smooth textures and stereoscopic 3D. A branch of [AlexanderV387's 3DS port](https://github.com/AlexanderV387/crispy-doom) of [Crispy Doom](https://github.com/fabiangreffrath/crispy-doom), on top of the stereo 3D of pull requests [1](https://github.com/AlexanderV387/crispy-doom/pull/1) and [2](https://github.com/AlexanderV387/crispy-doom/pull/2).

## What is new

- **The GPU draws the 3D view** (citro3d), once for each eye with the 3D slider up. Doom's own light levels are kept: a small texture holds them, read for each pixel. Menus, messages, the status bar and the automap are still drawn by the game.
- **Smooth textures**, enlarged to twice the size first with rounded edges (xBR), with smaller copies for the distance (mipmaps).
- **Anti-aliasing**: 2x, or 4x in 2D. When the GPU has no time left for it, there is less of it until it fits again.
- **Music in a thread of its own**, on the New 3DS's third core.

Options → Crispness, first page:

| Option | Choices |
|---|---|
| Graphics | GPU Smooth (default), GPU Sharp, Software, Software Smooth |
| Anti-Aliasing | Off, 2x (default), 4x (in 3D 2x) |
| Smooth Textures | Enlarged (default), Original |

High resolution rendering is for the software renderer only: the GPU draws at the screen's own resolution.

## Downloads

| File | Use |
|---|---|
| `crispy-doom.cia`, `crispy-strife.cia` | Install with FBI; they appear on the HOME Menu |
| `crispy-doom.3dsx`, `crispy-strife.3dsx` | Copy to `/3ds/` and open them from the Homebrew Launcher |

The `.cia` files have the same title IDs as AlexanderV387's, so they replace those. Settings and saved games stay in `/3ds/crispy-doom/`. Game data is not included: see [RELEASE_NOTES.md](https://github.com/KClough/crispy-doom/blob/gpu-renderer/n3ds/RELEASE_NOTES.md) for the files and their folders.

## Limits

- Doom only. Strife is still drawn in software, with stereo 3D.
- New 3DS only. An Old 3DS keeps the software renderer (untested there).
- Textures take memory that mods used before: a large WAD is more often read from the SD card than kept in memory, which is slower.
- Tested on a New 3DS with `doom.wad`. Mods and the other games are not tested with the GPU.

## Building

`tools/3ds/build-deps.sh`, then `tools/3ds/build.sh`, in the `devkitpro/devkitarm` image. Add `-DN3DS_TIMING=ON` to the first `cmake` line for a build that writes timings to `/3ds/crispy-doom/perf.txt`; holding L at its start opens a menu with an automatic comparison of settings.

`src/doom/r_gpu_shbin.h` is `r_gpu.v.pica` put through `picasso`; make it again after changing the shader.

Code written with Claude (AI); direction and hardware testing by Kevin Clough. GPL-2.0, like Crispy Doom.
