# Pocketlux

**3D video on small laptops, in seconds instead of hours.** Pocketlux renders scenes, including models made in Blender, on
the graphics chip you already have. It is built for people without a graphics card, and for AI agents such as Claude Code.

![A camera moving around a glowing lantern on a mossy tree stump in a forest](docs/forest.webp)

*Rendered by Pocketlux on a laptop with Intel Iris Xe graphics and 8 GB of memory. The whole 5-second video took 21.5 seconds.*

## Why it exists

Blender is superb, but it is built for powerful PCs. On a laptop without a graphics card, a video a few minutes long could
take a whole day to render, with the processor doing all the work.

Yet the same laptop runs 3D games. Its built-in graphics chip can draw detailed scenes many times a second, so Pocketlux
makes videos the way games draw: quickly, on that chip, and straight into a video file.

It is also made for AI agents. A scene is one readable text file, every mistake is explained, and a test picture takes
seconds. An agent can write a scene, look at it, fix it and render it without opening a window.

## Results on a low-end laptop

The same 5-second forest scene in both programs: 1280 x 720, 150 frames, 1.4 million triangles.

**The laptop:** Intel Core i5-1235U, Intel Iris Xe graphics (no graphics card), 8 GB of memory, Windows 11.

| | Pocketlux | Blender EEVEE | Blender Cycles |
|---|---|---|---|
| Runs on | Iris Xe | Iris Xe | Processor |
| **Whole video** | **21.5 seconds** | **31 minutes** | **about 3 h 50 min** (estimate) |
| Time per frame | 0.14 s | 12.4 s | 92 s |
| Most memory used | 817 MB | 1,740 MB | 1,116 MB |
| Compared with Pocketlux | | 87 times slower | about 640 times slower |

At 1920 x 1080, Pocketlux took 22.6 seconds.

![The same moment drawn by Pocketlux, Blender EEVEE and Blender Cycles](docs/comparison.jpg)

**Blender's pictures are still better.** Look at the shadows on the ground and the light around the lantern. Pocketlux draws
each frame once, while EEVEE blended 32 passes and Cycles followed 48 light paths per pixel.

<details>
<summary>How this was measured</summary>

- Blender 5.3.1 and Pocketlux 0.1, on 1 January 2027, with the laptop plugged in.
- Whole-video times include starting up, loading the scene and writing the MP4.
- Cycles was timed for 3 frames and multiplied by 150. It used 48 samples with denoising.
- EEVEE used 32 samples with ray tracing on. The laptop was in light use during part of its run. At EEVEE's fastest pace,
  about 9 seconds per frame, Pocketlux would still be about 60 times faster.
- Pocketlux ran twice at 720p, in 21.5 and 18.9 seconds. The table shows the slower time, and the higher memory use.

</details>

## What it can do

| Works now | Not yet |
|---|---|
| Blender models (GLB) with their textures and movement | Characters with bones |
| Sunlight with shadows, and up to 16 lamps | Shadows from lamps |
| Real-world skies (`.hdr`) for light and reflections | Light that bounces between objects |
| Metal, glass, glowing surfaces, fog and cut-out leaves | Reflections of other objects, and motion blur |
| Animated cameras, objects and lights | A window for editing scenes by hand |
| Intel, NVIDIA and AMD video encoding | Sound |

This is an early version. So far its speed has been measured only on the laptop above.

## Use it

You need [FFmpeg](https://ffmpeg.org) to make videos (`winget install Gyan.FFmpeg` on Windows). For Pocketlux
itself, sign in to GitHub, open the newest green run under [Actions](https://github.com/Stacklor/pocketlux/actions) and download
`pocketlux-windows`. Or [build it](#build-it).

```
pocketlux gpu                                  which graphics chip will be used
pocketlux check examples/hello.json            list the mistakes in a scene
pocketlux still examples/hello.json --at 2     draw one moment as a PNG
pocketlux render examples/hello.json           make the video
```

A whole scene can be this short:

```json
{
  "seconds": 4,
  "camera": { "position": [2, 1.6, 3], "target": [0, 0.7, 0] },
  "materials": [
    { "name": "stone", "color": [0.12, 0.13, 0.16], "roughness": 0.7 },
    { "name": "gold", "color": [1, 0.72, 0.28], "metallic": 1, "roughness": 0.2 }
  ],
  "objects": [
    { "name": "ground", "shape": "plane", "material": "stone", "scale": [60, 1, 60] },
    { "name": "ring", "shape": "torus", "material": "gold", "position": [0, 0.8, 0] }
  ],
  "animate": [{ "target": "ring", "property": "rotation", "keys": [
    { "at": 0, "value": [90, 0, 0], "ease": "linear" }, { "at": 4, "value": [90, 360, 0] }] }]
}
```

**With an AI agent:** point it at [`AGENTS.md`](AGENTS.md), which explains the scene format, how to check the result and how to
export from Blender. Then ask for the video you want.

## Build it

Install [Blood](https://blood-lang.org) 0.0.30 and Clang 18 or newer. On Windows you also need the Visual Studio C++ Build Tools.

```
scripts/setup.sh                                 on Windows: scripts\setup.ps1
blood test
blood build pocketlux.main -o pocketlux          on Windows: -o pocketlux.exe
```

On Windows, keep `vendor\bin\wgpu_native.dll` beside `pocketlux.exe`.

| Path | Purpose |
|---|---|
| `src/scene.blood` | The scene format, its checks, and animation |
| `src/glb.blood`, `src/hdr.blood` | Read Blender exports and sky pictures |
| `src/stage.blood` | Turns one moment into work for the graphics chip |
| `src/shaders.blood` | What the graphics chip runs (WGSL) |
| `native/` | A thin C layer: `wgpu` and FFmpeg |

## Licence

[MIT](LICENSE). [Other people's work in Pocketlux](THIRD-PARTY.md), including the free [Poly Haven](https://polyhaven.com) models
in the forest scene.
