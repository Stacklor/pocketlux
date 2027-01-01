# Pocketlux

Renders 3D video on small laptops, for people and for AI agents. It uses the graphics chip you already have,
including Intel integrated graphics.

![A glowing lantern on a mossy tree stump in a forest, drawn by Pocketlux](docs/forest.jpg)

> **Early version.** It renders from the command line. There is no window yet, and no bounced light, shadows from
> lamps, reflections of other objects, motion blur, or characters with bones.

## How fast

The forest above, 5 seconds at 1280 x 720 and 30 frames per second, with 1.4 million triangles. Measured on a laptop with an
Intel Core i5-1235U, Iris Xe graphics and 8 GB of memory:

| | Whole video | Peak memory |
|---|---|---|
| Blender 5.3.1 Cycles, 48 samples, on the processor | about 3 h 50 min (estimated from 3 frames) | 1,116 MB |
| Blender 5.3.1 EEVEE, 32 samples, on Iris Xe | 31 min 2 s | 1,740 MB |
| Pocketlux, on Iris Xe | 21.5 s | 521 to 817 MB |
| Pocketlux at 1920 x 1080 | 22.6 s | 975 MB |

This is not a like-for-like race. Cycles follows light as it bounces, and EEVEE blends 32 passes per frame. Pocketlux draws
each frame once, the way games do, so its shadows are simpler and light does not bounce.

## Use it

You need [FFmpeg](https://ffmpeg.org) (`winget install Gyan.FFmpeg` on Windows).

```
pocketlux gpu                                  which graphics chip will be used
pocketlux check examples/hello.json            list every mistake in a scene
pocketlux still examples/hello.json --at 2     draw one moment as a PNG
pocketlux render examples/hello.json           make the video
```

Scenes are JSON files and can include GLB models from Blender. [`AGENTS.md`](AGENTS.md) describes the format, and is
written so that Claude Code and other agents can use Pocketlux straight away.

`render` uses Intel, NVIDIA or AMD video hardware when it works, and the processor otherwise.

## Build it

Install [Blood](https://blood-lang.org) 0.0.30 and Clang 18 or newer. On Windows you also need the Visual Studio C++ Build Tools.

```
scripts/setup.sh                                 on Windows: scripts\setup.ps1
blood test
blood build pocketlux.main -o pocketlux          on Windows: -o pocketlux.exe
```

| Path | Purpose |
|---|---|
| `src/scene.blood` | The scene format, its checks, and animation |
| `src/glb.blood` | Reads Blender exports |
| `src/stage.blood` | Turns one moment into work for the graphics chip |
| `src/shaders.blood` | What the graphics chip runs (WGSL) |
| `native/` | A thin C layer: `wgpu` and FFmpeg |

## Licence

[MIT](LICENSE)
