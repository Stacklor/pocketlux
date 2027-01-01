# Pocketlux

Renders 3D video on small laptops, for people and for AI agents. It uses the graphics chip you already have,
including Intel integrated graphics.

![A red ball above a gold ring, with a stone block, a glass pillar and a glowing lamp](docs/hello.png)

> **Early version.** It renders from the command line. There is no window yet, and no bounced light, reflections of
> other objects, motion blur, or characters with bones.

## How fast

The same Blender scene, at 1280 x 720, on two processor cores without any graphics chip:

| | Time per frame |
|---|---|
| Blender 5.3 Cycles, 64 samples with denoising | about 60 s |
| Pocketlux | 0.32 s |

This is not a like-for-like race. Cycles follows light as it bounces and looks more natural; Pocketlux draws the way
games do. Measurements on integrated graphics are still to come.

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
